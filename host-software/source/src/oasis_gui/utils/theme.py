from PyQt6.QtGui import QColor, QPalette
from PyQt6.QtWidgets import QApplication

BG = "#1e1e1e"
BG_PANEL = "#2b2b2b"
BG_INPUT = "#3c3f41"
FG = "#d4d4d4"
FG_DIM = "#888888"
ACCENT = "#4a9eff"
BORDER = "#555555"

# 状态栏上的“中文 / EN”切换按钮：选中（中文）时高亮
LANG_BUTTON_QSS = (
    "QPushButton {"
    f"  color: {FG}; background: {BG_PANEL}; border: 1px solid {BORDER};"
    "  border-radius: 3px; padding: 1px 10px; margin: 2px 6px 2px 2px;"
    "}"
    "QPushButton:hover {"
    f"  border-color: {ACCENT};"
    "}"
    "QPushButton:checked {"
    f"  background: {ACCENT}; color: #ffffff; border-color: {ACCENT};"
    "  font-weight: bold;"
    "}"
)

# 状态栏文字与常规控件一致，避免 Fusion 默认浅色底
STATUS_BAR_QSS = (
    f"QStatusBar {{ background: {BG}; color: {FG_DIM}; }}"
    f"QStatusBar::item {{ border: none; }}"
)


def apply_dark_theme(app: QApplication) -> None:
    app.setStyle("Fusion")

    palette = QPalette()
    palette.setColor(QPalette.ColorRole.Window, QColor(BG))
    palette.setColor(QPalette.ColorRole.WindowText, QColor(FG))
    palette.setColor(QPalette.ColorRole.Base, QColor(BG_INPUT))
    palette.setColor(QPalette.ColorRole.AlternateBase, QColor(BG_PANEL))
    palette.setColor(QPalette.ColorRole.ToolTipBase, QColor(BG_PANEL))
    palette.setColor(QPalette.ColorRole.ToolTipText, QColor(FG))
    palette.setColor(QPalette.ColorRole.Text, QColor(FG))
    palette.setColor(QPalette.ColorRole.PlaceholderText, QColor(FG_DIM))
    palette.setColor(QPalette.ColorRole.Button, QColor(BG_PANEL))
    palette.setColor(QPalette.ColorRole.ButtonText, QColor(FG))
    palette.setColor(QPalette.ColorRole.BrightText, QColor("#ffffff"))
    palette.setColor(QPalette.ColorRole.Link, QColor(ACCENT))
    palette.setColor(QPalette.ColorRole.Highlight, QColor(ACCENT))
    palette.setColor(QPalette.ColorRole.HighlightedText, QColor("#ffffff"))
    palette.setColor(QPalette.ColorRole.Mid, QColor(BORDER))
    palette.setColor(QPalette.ColorRole.Dark, QColor(BG))

    disabled = QPalette.ColorGroup.Disabled
    palette.setColor(disabled, QPalette.ColorRole.Text, QColor(FG_DIM))
    palette.setColor(disabled, QPalette.ColorRole.ButtonText, QColor(FG_DIM))
    palette.setColor(disabled, QPalette.ColorRole.WindowText, QColor(FG_DIM))
    palette.setColor(disabled, QPalette.ColorRole.HighlightedText, QColor(FG_DIM))

    app.setPalette(palette)
