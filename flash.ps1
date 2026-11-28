# Build + flash the ESP-Mosaico in one go.
#
# Windows gives the board a different COM port in each mode:
#   running game (TinyUSB CDC)  VID 303A PID 1001
#   ROM download mode           VID 303A PID 0020
# esptool can reset the game into download mode, but can't follow it to the new
# port, so this script does: build -> poke the game port -> wait for the ROM
# port -> flash there.
#
# Usage:  .\flash.ps1            build + flash
#         .\flash.ps1 -NoBuild   flash only

param([switch]$NoBuild)
$ErrorActionPreference = 'Stop'

. C:\Espressif\tools\Microsoft.v6.1.1.PowerShell_profile.ps1 *> $null
Set-Location $PSScriptRoot

function Get-BoardPort([string]$pid_) {
    $dev = Get-CimInstance Win32_PnPEntity |
        Where-Object { $_.DeviceID -match "VID_303A&PID_$pid_" -and $_.Name -match '\((COM\d+)\)' -and $_.Status -eq 'OK' } |
        Select-Object -First 1
    if ($dev) { return [regex]::Match($dev.Name, 'COM\d+').Value }
    return $null
}

if (-not $NoBuild) {
    idf.py build
    if ($LASTEXITCODE -ne 0) { throw "build failed" }
}

$rom = Get-BoardPort '0020'
if (-not $rom) {
    $app = Get-BoardPort '1001'
    if (-not $app) { throw "Board not found. Plug it in (or hold BOOT and tap POWER for download mode)." }
    Write-Host "Game running on $app - resetting into download mode..."
    # default-reset picks the USB-Serial/JTAG sequence for PID 1001; it errors once the port disappears, which is expected.
    python -m esptool --chip esp32s31 -p $app --before default-reset --after no-reset chip-id *> $null
    for ($i = 0; $i -lt 40 -and -not $rom; $i++) {
        Start-Sleep -Milliseconds 250
        $rom = Get-BoardPort '0020'
    }
    if (-not $rom) { throw "Board did not come back in download mode. Hold BOOT and tap POWER, then rerun." }
}

Write-Host "Flashing on $rom"
idf.py -p $rom flash 2>&1 | Tee-Object -Variable lines
$text = $lines -join "`n"
if ($LASTEXITCODE -ne 0) {
    # The final watchdog reset makes the USB port vanish mid-call, which esptool can
    # report as an error even though everything was written and verified.
    $stdout = Get-ChildItem build\log -Filter 'idf_py_stdout*' | Sort-Object LastWriteTime -Descending | Select-Object -First 1
    $log = if ($stdout) { Get-Content $stdout.FullName -Raw } else { $text }
    if ($log -match 'Hard resetting' -and $log -match 'verified') {
        Write-Host "Flash written and verified (port dropped during the final reset - that's normal)." -ForegroundColor Green
    } else {
        throw "flash failed"
    }
} else {
    Write-Host "Flash done." -ForegroundColor Green
}
exit 0
