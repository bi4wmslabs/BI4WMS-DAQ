from .acquisition import AcquisitionThread
from .i18n import (
    BUS,
    EN,
    ZH,
    current_language,
    init_language,
    is_chinese,
    set_language,
    toggle_language,
    tr,
    translate_api_log,
)
from .resources import (
    apply_windows_app_id,
    board_image_path,
    build_app_icon,
    logo_path,
    resource_root,
)
from .theme import apply_dark_theme

__all__ = [
    "AcquisitionThread",
    "BUS",
    "EN",
    "ZH",
    "apply_dark_theme",
    "apply_windows_app_id",
    "board_image_path",
    "build_app_icon",
    "current_language",
    "init_language",
    "is_chinese",
    "logo_path",
    "resource_root",
    "set_language",
    "toggle_language",
    "tr",
    "translate_api_log",
]
