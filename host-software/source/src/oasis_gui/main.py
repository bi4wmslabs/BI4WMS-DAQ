from PyQt6.QtWidgets import QApplication

from .app import DashboardApp
from .utils import apply_dark_theme
from .utils.i18n import init_language


def main() -> None:
    import sys

    app = QApplication(sys.argv)
    apply_dark_theme(app)
    init_language(app)
    window = DashboardApp()
    window.show()
    sys.exit(app.exec())


if __name__ == "__main__":
    main()
