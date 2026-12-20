# Read STM32H743 logs from the USB-C serial port. Retries until Ctrl+C.
param([string]$Port = "")

if ($Port) {
    python "$PSScriptRoot\log_view.py" uart $Port
} else {
    python "$PSScriptRoot\log_view.py" uart
}
