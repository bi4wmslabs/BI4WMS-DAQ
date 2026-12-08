# Build BI4WMS-DAQ firmware (ESP-IDF 6.0.1, target esp32s3, variant ERIS) - portable version
#
# Usage: configure the three paths below for your machine, then run:
#   powershell -ExecutionPolicy Bypass -File .\build.ps1
#
# Or set environment variables IDF_PATH / IDF_PYTHON_ENV_PATH before running.
# Needs ESP-IDF v6.0.1 with the xtensa-esp-elf toolchain installed.

$ErrorActionPreference = "Continue"

# ---- configure for your machine (or set the env vars above) ----
$IdfPath   = $env:IDF_PATH
$VenvPath  = $env:IDF_PYTHON_ENV_PATH
$Xgcc      = $env:XGCC_PATH   # optional; IDF usually resolves the toolchain itself
if (-not $IdfPath)  { $IdfPath  = "D:\esp\esp-idf-v6.0.1" }
if (-not $VenvPath) { $VenvPath = "C:\Users\tangw\.espressif\python_env\idf6_py313_env" }
# ---------------------------------------------------------------

if (-not (Test-Path $IdfPath))  { throw "ESP-IDF not found: $IdfPath (set IDF_PATH)" }
if (-not (Test-Path $VenvPath)) { throw "Python env not found: $VenvPath (set IDF_PYTHON_ENV_PATH)" }

$env:IDF_PATH = $IdfPath
$env:IDF_PYTHON_ENV_PATH = $VenvPath
$env:IDF_TARGET = "esp32s3"
$env:ESP_IDF_VERSION = "6.0.1"
if ($Xgcc -and (Test-Path $Xgcc)) { $env:PATH = "$Xgcc;$env:PATH" }
$env:PATH = "$VenvPath\Scripts;$IdfPath\tools;$env:PATH"

$PYTHON = "$VenvPath\Scripts\python.exe"
$IDF = "$IdfPath\tools\idf.py"

Set-Location $PSScriptRoot

# Full clean build: set-target then build (variant must be set at set-target time)
& $PYTHON $IDF -DOASIS_HARDWARE_VARIANT=ERIS set-target esp32s3
& $PYTHON $IDF -DOASIS_HARDWARE_VARIANT=ERIS build

if (Test-Path "build\firmware.bin") {
    $md5 = (Get-FileHash "build\firmware.bin" -Algorithm MD5).Hash.ToLower()
    Write-Host "Firmware built: build\firmware.bin  MD5=$md5"
} else {
    throw "Build did not produce firmware.bin"
}
