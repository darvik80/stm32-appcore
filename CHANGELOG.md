# Changelog

## 2026-12-20

### Added

- `site/fireplace.mp4` is the original source video, 30708261 bytes, kept in git next to the other site assets.
- The site serves `.mp4` files from the microSD card at `/fs`, with HTTP Range requests and `206 Partial Content`.
- HTTP streams a file in 4096-byte chunks.
- STM32H743 console output and input use USB CDC on the USB-C connector, pins PA11 and PA12.
- The H743 copies console output into the SWD log ring `g_swd_log_bridge`. `tools/log_view.py`, `tools/log_swd.ps1`, and `tools/log_uart.ps1` read the logs.

### Changed

- The main page identifies the board as `stm32h7 · esp32-c3`. Its video element plays `/fireplace.mp4` with `autoplay`, `loop`, and `playsinline`, without player controls.
- `tools/publish_site.py` leaves `.mp4` files out of the upload to on-board flash. The video is uploaded to the card.
- Thread stacks are 8192 bytes for `net-driver` and 16384 bytes for `app-loop`.
- The DMA receive ring is 16384 bytes.
- lwIP uses `TCP_MSS` 1460, and `TCP_WND` and `TCP_SND_BUF` of 8 × MSS. `MEM_SIZE` is 32 KiB, and `PBUF_POOL_SIZE` is 24.
- The microSD bus runs at 12 MHz in 4-bit mode.
- The H743 and ESP32-C3 bench builds use SPI netlink at `NETLINK_SPI_CLOCK_HZ=4000000`.
- HTTP/1.1 keeps the connection open unless the client sends `Connection: close`. The response carries `Connection: keep-alive` in that case.
- The H743 bench is now built for UART netlink. After the handshake the link runs at 4666667 baud.

### Why

The page needs the original fireplace video, including its audio, served from the card because the file is about 30 MB and the on-board flash holds the HTML and pictures. Range requests let a browser seek inside the MP4, whose `moov` atom is at the end of the file. Streaming in chunks keeps the file out of RAM.

Larger stacks, rings, and TCP buffers give a long download room for the netlink credit window, now 11680 bytes. USB-C is the physical console connector on the DevEBox H743, and the SWD log keeps a copy available through ST-Link.

SPI was tried at 8 MHz. Downloads then paused for several seconds and finished more slowly than at 4 MHz, while the CRC error count stayed at zero. The bench was returned to 4 MHz, where `/fireplace.mp4` downloaded steadily at about 220 KB/s. After the UART timing changes, a keep-alive download of `/cat.jpg` took about 0.11 s. A client that closes every request still spends most of the time on TCP setup.

HTTP previously answered every response with `Connection: close`, so a 20 s download soak opened a new TCP connection for every file. Keep-alive lets the same connection carry the next request.

## 2026-12-19

### Added

- STM32H743VIT6 support for the DevEBox STM32H7XX_M board: startup, board support, linker script `STM32H743VI.ld`, and presets `h743-debug` and `h743-release`, producing `appcore_h743.elf`.
- W25Q64 external flash over QUADSPI, 8 MiB, mounted as LittleFS `/flash`.

### Changed

- The STM32F407 board and startup files were renamed to `board_f407.cpp` and `startup_f407.c`, and the F407 image remains available through `stm32-debug` and `stm32-release`.
- The H743 heartbeat is on PE1, because PD12 is QUADSPI IO1.

### Why

The H743 board needed the same application core as the F407, with its own clock tree, memory map, flash, and pins. Separate file names keep both board implementations in the tree.

## 2026-12-17

### Changed

- ANSI log colors are enabled by default.
- `NETBRIDGE_SOURCE_DIR` defaults to the sibling `../netbridge` checkout inside embed-dev.

## 2026-12-16

### Added

- IoT telemetry includes the bridge heap.
- The netlink stack is consumed from the netbridge repository.
- SPI is available as the transport between the ESP32-C3 and the STM32.
