#!/usr/bin/env python3
"""Show STM32 console logs from a serial port or from the SWD log ring.

The firmware copies every uart_write() byte into g_swd_log_bridge. OpenOCD reads
that ring over SWDIO/SWCLK. The serial path is the board console port: USART on
STM32F407, USB-C CDC on STM32H743.

The viewer reconnects after a drop and stays up until Ctrl+C.

Examples:
    python tools/log_view.py uart COM14
    python tools/log_view.py uart COM3 --baud 115200
    python tools/log_view.py uart
    python tools/log_view.py openocd --mcu h743
    python tools/log_view.py openocd --mcu f407 --elf firmware/build/debug/appcore.elf
"""

from __future__ import annotations

import argparse
import os
import pathlib
import shutil
import socket
import subprocess
import sys
import time

SLOG_MAGIC = 0x474F4C53
USB_CDC_VID = 0xCAFE
USB_CDC_PID = 0x4011
RETRY_S = 1.0
REPO = pathlib.Path(__file__).resolve().parents[1]
TOOLS = REPO.parent / "tools"


def note(text: str) -> None:
    print(f"log_view: {text}", file=sys.stderr, flush=True)


def default_elf(mcu: str) -> pathlib.Path:
    if mcu == "h743":
        return REPO / "firmware" / "build" / "h743-debug" / "appcore_h743.elf"
    return REPO / "firmware" / "build" / "debug" / "appcore.elf"


def find_openocd(explicit: str | None) -> str:
    if explicit:
        return explicit
    env = os.environ.get("OPENOCD_PATH")
    if env and pathlib.Path(env).exists():
        return env
    for cand in (
        TOOLS / "xpack-openocd-0.12.0-7" / "bin" / "openocd.exe",
        pathlib.Path(r"D:\tools\xpack-openocd-0.12.0-7\bin\openocd.exe"),
    ):
        if cand.exists():
            return str(cand)
    found = shutil.which("openocd")
    if not found:
        raise RuntimeError("openocd not found; pass --openocd")
    return found


def find_nm() -> str:
    for cand in (
        TOOLS / "arm-gnu-toolchain" / "xpack-arm-none-eabi-gcc-15.2.1-1.1" / "bin" / "arm-none-eabi-nm.exe",
        pathlib.Path(r"D:\tools\arm-gnu-toolchain\xpack-arm-none-eabi-gcc-15.2.1-1.1\bin\arm-none-eabi-nm.exe"),
    ):
        if cand.exists():
            return str(cand)
    found = shutil.which("arm-none-eabi-nm")
    if not found:
        raise RuntimeError("arm-none-eabi-nm not found")
    return found


def find_symbol(elf: pathlib.Path, name: str) -> int:
    if not elf.exists():
        raise RuntimeError(f"ELF not found: {elf}")
    out = subprocess.check_output([find_nm(), str(elf)], text=True)
    for line in out.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[2] == name:
            return int(parts[0], 16)
    raise RuntimeError(f"{name} not found in {elf}")


def find_usb_cdc_port() -> str:
    from serial.tools import list_ports

    for info in list_ports.comports():
        if info.vid == USB_CDC_VID and info.pid == USB_CDC_PID and info.device:
            return info.device
    raise RuntimeError("USB-C COM port not found")


class Tcl:
    def __init__(self, sock: socket.socket) -> None:
        self._sock = sock

    def cmd(self, text: str) -> str:
        self._sock.sendall(text.encode("ascii") + b"\x1a")
        buf = bytearray()
        while True:
            chunk = self._sock.recv(4096)
            if not chunk:
                raise RuntimeError("OpenOCD TCL connection closed")
            idx = chunk.find(0x1A)
            if idx != -1:
                buf.extend(chunk[:idx])
                return buf.decode("utf-8", errors="replace")
            buf.extend(chunk)

    def u32(self, addr: int) -> int:
        text = self.cmd(f"read_memory 0x{addr:08x} 32 1").strip()
        try:
            return int(text, 0)
        except ValueError as exc:
            raise RuntimeError(f"OpenOCD read failed: {text}") from exc

    def write_u32(self, addr: int, value: int) -> None:
        self.cmd(f"write_memory 0x{addr:08x} 32 {{0x{value:08x}}}")

    def bytes(self, addr: int, count: int) -> bytes:
        if count <= 0:
            return b""
        out = self.cmd(f"read_memory 0x{addr:08x} 8 {count}").strip()
        if not out:
            return b""
        try:
            return bytes(int(tok, 0) for tok in out.split())
        except ValueError as exc:
            raise RuntimeError(f"OpenOCD read failed: {out}") from exc


def openocd_args(mcu: str, openocd: str) -> list[str]:
    args = [
        openocd,
        "-f", "interface/stlink.cfg",
        "-c", "transport select swd",
        "-c", "gdb_port disabled",
        "-c", "telnet_port disabled",
        "-c", "tcl_port 6666",
    ]
    if mcu == "h743":
        args += [
            "-f", "target/stm32h7x.cfg",
            "-c", "adapter speed 240",
            "-c", "stm32h7x.cpu0 configure -defer-examine",
            "-c", "init",
            "-c", "stm32h7x.ap2 mww 0x5C001004 0x0060003F",
            "-c", "stm32h7x.cpu0 arp_examine",
        ]
    else:
        args += [
            "-f", "target/stm32f4x.cfg",
            "-c", "init",
        ]
    return args


def stop_openocd(proc: subprocess.Popen[bytes] | None, sock: socket.socket | None) -> None:
    if sock is not None:
        try:
            Tcl(sock).cmd("shutdown")
        except OSError:
            pass
        try:
            sock.close()
        except OSError:
            pass
    if proc is not None and proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=3.0)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=3.0)


def follow_uart_once(port: str | None, baud: int) -> None:
    import serial

    chosen = port or find_usb_cdc_port()
    with serial.Serial(chosen, baud, timeout=0.2) as ser:
        note(f"UART connected {chosen}")
        while True:
            chunk = ser.read(256)
            if chunk:
                sys.stdout.buffer.write(chunk)
                sys.stdout.buffer.flush()


def follow_uart(port: str | None, baud: int) -> None:
    while True:
        try:
            follow_uart_once(port, baud)
        except KeyboardInterrupt:
            raise
        except Exception as exc:
            note(f"UART lost: {exc}; retry")
            time.sleep(RETRY_S)


def follow_openocd_once(mcu: str, elf: pathlib.Path, openocd: str | None) -> None:
    addr = find_symbol(elf, "g_swd_log_bridge")
    openocd_path = find_openocd(openocd)
    proc = subprocess.Popen(
        openocd_args(mcu, openocd_path),
        cwd=str(pathlib.Path(openocd_path).resolve().parent),
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    sock = None
    try:
        deadline = time.monotonic() + 8.0
        while time.monotonic() < deadline:
            if proc.poll() is not None:
                raise RuntimeError("OpenOCD exited before the TCL port opened")
            try:
                sock = socket.create_connection(("127.0.0.1", 6666), timeout=1.0)
                sock.settimeout(15.0)
                break
            except OSError:
                time.sleep(0.1)
        if sock is None:
            raise RuntimeError("could not connect to OpenOCD TCL port 6666")

        tcl = Tcl(sock)
        magic = tcl.u32(addr)
        if magic != SLOG_MAGIC:
            raise RuntimeError(f"bad SWD log magic 0x{magic:08x} at 0x{addr:08x}")
        cap = tcl.u32(addr + 4)
        if cap == 0 or (cap & (cap - 1)) != 0:
            raise RuntimeError(f"bad SWD log capacity {cap}")

        note(f"SWD connected, ring 0x{addr:08x}")
        data_addr = addr + 24
        mask = cap - 1
        # OpenOCD returns one decimal token per byte. A full 8 KiB read can
        # outlive the TCL socket timeout, so drain the ring in short slices.
        slice_max = 256
        while True:
            if proc.poll() is not None:
                raise RuntimeError("OpenOCD exited")
            head = tcl.u32(addr + 8)
            tail = tcl.u32(addr + 12)
            avail = (head - tail) & 0xFFFFFFFF
            if avail == 0:
                time.sleep(0.05)
                continue
            if avail > cap:
                tail = head
                tcl.write_u32(addr + 12, tail)
                continue
            take = min(avail, slice_max)
            idx = tail & mask
            first = min(take, cap - idx)
            chunk = tcl.bytes(data_addr + idx, first)
            if take > first:
                chunk += tcl.bytes(data_addr, take - first)
            if len(chunk) != take:
                raise RuntimeError(f"short SWD log read {len(chunk)} of {take}")
            tcl.write_u32(addr + 12, (tail + take) & 0xFFFFFFFF)
            sys.stdout.buffer.write(chunk)
            sys.stdout.buffer.flush()
    finally:
        stop_openocd(proc, sock)


def follow_openocd(mcu: str, elf: pathlib.Path, openocd: str | None) -> None:
    while True:
        try:
            follow_openocd_once(mcu, elf, openocd)
        except KeyboardInterrupt:
            raise
        except Exception as exc:
            note(f"SWD lost: {exc}; retry")
            time.sleep(RETRY_S)


def main() -> int:
    parser = argparse.ArgumentParser(description="View STM32 logs over UART/USB serial or OpenOCD SWD")
    sub = parser.add_subparsers(dest="mode", required=True)

    uart = sub.add_parser("uart", help="read the console serial port")
    uart.add_argument("port", nargs="?", help="COM port, for example COM14; omit to find USB-C CDC")
    uart.add_argument("--baud", type=int, default=115200)

    swd = sub.add_parser("openocd", help="read g_swd_log_bridge over SWD")
    swd.add_argument("--mcu", choices=("h743", "f407"), default="h743")
    swd.add_argument("--elf", type=pathlib.Path)
    swd.add_argument("--openocd")

    args = parser.parse_args()
    try:
        if args.mode == "uart":
            follow_uart(args.port, args.baud)
        else:
            elf = args.elf or default_elf(args.mcu)
            follow_openocd(args.mcu, elf, args.openocd)
    except KeyboardInterrupt:
        note("stopped")
        return 0
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
