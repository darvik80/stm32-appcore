# Read STM32H743 logs through ST-Link SWD.
$root = Split-Path -Parent $PSScriptRoot
python "$PSScriptRoot\log_view.py" openocd --mcu h743 --elf "$root\firmware\build\h743-debug\appcore_h743.elf"
