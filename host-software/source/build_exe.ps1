# Build OASIS Control Panel standalone exe (PyInstaller) - portable version
#
# Usage (run from this folder):
#   powershell -ExecutionPolicy Bypass -File .\build_exe.ps1
#   powershell -ExecutionPolicy Bypass -File .\build_exe.ps1 -Python "C:\path\to\python.exe"
#
# Requirements: Python 3.13+ with deps: pyqt6 pyqtgraph numpy h5py pyserial
#               oasis-api, plus pyinstaller and pillow.
#   pip install pyqt6 pyqtgraph numpy h5py pyserial oasis-api pyinstaller pillow

param([string]$Python = "")

$ErrorActionPreference = "Continue"   # PyInstaller writes INFO to stderr; do not treat as fatal
$HERE = Split-Path -Parent $MyInvocation.MyCommand.Path
$SRC  = Join-Path $HERE "src"
$OUT  = Join-Path $HERE "gui_build"

# Locate Python: explicit arg > python on PATH
if (-not $Python) {
    $cmd = Get-Command python -ErrorAction SilentlyContinue
    if ($cmd) { $Python = $cmd.Source }
}
if (-not $Python -or -not (Test-Path $Python)) {
    throw "Python not found. Pass -Python `"C:\path\to\python.exe`"."
}
if (-not (Test-Path (Join-Path $SRC "oasis_gui\main.py"))) {
    throw "GUI source not found under $SRC"
}

New-Item -ItemType Directory -Force -Path $OUT | Out-Null
Set-Location $OUT

# Entry script (self-contained)
$launcher = Join-Path $OUT "launch_oasis_gui.py"
if (-not (Test-Path $launcher)) {
    @'
"""PyInstaller entry point for oasis-gui."""
import sys
from oasis_gui.main import main
if __name__ == "__main__":
    sys.exit(main())
'@ | Set-Content -Path $launcher -Encoding UTF8
}

# Icon from GUI's own 256x256 asset
& $Python -c "from PIL import Image; im=Image.open(r'$SRC\oasis_gui\ui\resources\icons\256x256.png').convert('RGBA'); im.save('oasis.ico', sizes=[(16,16),(24,24),(32,32),(48,48),(64,64),(128,128),(256,256)])"

# Single-file build
& $Python -m PyInstaller --noconfirm --clean --onefile --windowed `
    --name "OASIS-Control-Panel" --icon oasis.ico `
    --paths "$SRC" --add-data "$SRC\oasis_gui\ui;ui" `
    --distpath dist_onefile --workpath work --specpath . launch_oasis_gui.py
if ($LASTEXITCODE -ne 0) { throw "onefile build failed (exit $LASTEXITCODE)" }

# Folder build (faster start)
& $Python -m PyInstaller --noconfirm --clean --windowed `
    --name "OASIS-Control-Panel" --icon oasis.ico `
    --paths "$SRC" --add-data "$SRC\oasis_gui\ui;ui" `
    --distpath dist --workpath work --specpath . launch_oasis_gui.py
if ($LASTEXITCODE -ne 0) { throw "onedir build failed (exit $LASTEXITCODE)" }

Compress-Archive -Path "dist\OASIS-Control-Panel" -DestinationPath "OASIS-Control-Panel-win64.zip" -Force
Write-Host "Done. See $OUT\dist_onefile\OASIS-Control-Panel.exe"
