# Build OASIS-ERIS firmware with TFTP support.
# ESP-IDF v6.0.1, native Windows PowerShell (NOT MSYS/Git Bash).
# Environment is assembled manually to skip the riscv32 toolchain
# (not needed for ESP32-S3 and currently unreachable on this network).
$ErrorActionPreference = "Stop"

$IdfPath      = "D:\esp\esp-idf-v6.0.1"
$WorkDir      = "D:\bi4wms\projects\amateur\oasis\oasis-firmware-tftp"
$VenvPath     = "C:\Users\tangw\.espressif\python_env\idf6_py313_env"
$Xgcc         = "C:\Users\tangw\.espressif\tools\xtensa-esp-elf\esp-15.2.0_20251204\xtensa-esp-elf\bin"

$env:IDF_PATH = $IdfPath
$env:IDF_PYTHON_ENV_PATH = $VenvPath
$env:IDF_TARGET = "esp32s3"
$env:ESP_IDF_VERSION = "6.0.1"
$env:SSL_CERT_FILE = "C:\Program Files\Inkscape\lib\python3.12\site-packages\certifi\cacert.pem"
$env:REQUESTS_CA_BUNDLE = $env:SSL_CERT_FILE

# Suppress the MSYS check by ensuring we are in a native shell (PowerShell is).
$env:PATH = "$VenvPath\Scripts;$Xgcc;$IdfPath\tools;$env:PATH"

Write-Host "=== Toolchain check ===" -ForegroundColor Cyan
& "$VenvPath\Scripts\python.exe" --version
& "$VenvPath\Scripts\cmake.exe" --version | Select-Object -First 1
& "$VenvPath\Scripts\ninja.exe" --version
& "$Xgcc\xtensa-esp-elf-gcc.exe" --version | Select-Object -First 1

Set-Location $WorkDir

Write-Host "=== set-target esp32s3 ===" -ForegroundColor Cyan
& "$VenvPath\Scripts\python.exe" "$IdfPath\tools\idf.py" -DOASIS_HARDWARE_VARIANT=ERIS set-target esp32s3
if ($LASTEXITCODE -ne 0) { Write-Error "set-target failed" }

Write-Host "=== build ===" -ForegroundColor Cyan
& "$VenvPath\Scripts\python.exe" "$IdfPath\tools\idf.py" -DOASIS_HARDWARE_VARIANT=ERIS build
if ($LASTEXITCODE -ne 0) { Write-Error "build failed" }

$Bin = Join-Path $WorkDir "build\firmware.bin"
if (Test-Path $Bin) {
    $size = (Get-Item $Bin).Length
    Write-Host "=== BUILD OK ===" -ForegroundColor Green
    Write-Host "firmware.bin: $Bin ($size bytes)"
} else {
    Write-Error "build/firmware.bin not produced"
}
