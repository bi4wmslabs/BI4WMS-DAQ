import sys
from pathlib import Path

from PyQt6.QtCore import QSize
from PyQt6.QtGui import QIcon, QPixmap


def resource_root() -> Path:
    """Return the root directory that contains bundled UI resources."""
    if getattr(sys, "_MEIPASS", None):
        return Path(sys._MEIPASS)
    return Path(__file__).resolve().parent.parent


def build_app_icon() -> QIcon:
    """Create a QIcon composed of the available raster icon sizes."""
    icon = QIcon()
    root = resource_root()
    icon_dir = root / "ui" / "resources" / "icons"
    sizes = [16, 24, 32, 48, 64, 96, 128, 256]
    added_any = False

    for size in sizes:
        file_path = icon_dir / f"{size}x{size}.png"
        if file_path.exists():
            icon.addFile(str(file_path), QSize(size, size))
            added_any = True

    if not added_any:
        fallback = icon_dir / "256x256.png"
        if fallback.exists():
            icon.addPixmap(QPixmap(str(fallback)))
    return icon


_BOARD_IMAGE_FILES = {
    "OASIS-ERIS": "OASIS-ERIS.png",
    "OASIS-UROS": "OASIS-UROS.png",
    "Original OASIS": "OASISV1.png",
}


def board_image_path(architecture: str) -> Path:
    """Return the board image path for the given architecture name."""
    boards_dir = resource_root() / "ui" / "resources" / "boards"
    filename = _BOARD_IMAGE_FILES.get(architecture, "Unknown.png")
    candidate = boards_dir / filename
    if not candidate.exists():
        candidate = boards_dir / "Unknown.png"
    return candidate


def logo_path() -> Path:
    """Return the OASIS logo path (with a fallback to the app icon)."""
    resources = resource_root() / "ui" / "resources"
    for candidate in (resources / "logo.png", resources / "icons" / "256x256.png"):
        if candidate.exists():
            return candidate
    return resources / "icons" / "256x256.png"


def apply_windows_app_id(app_id: str = "OASIS-GUI") -> None:
    """Set the Windows application ID so the taskbar icon renders correctly."""
    if not sys.platform.startswith("win"):
        return
    import ctypes

    ctypes.windll.shell32.SetCurrentProcessExplicitAppUserModelID(app_id)
