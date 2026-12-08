import os

import pyqtgraph as pg
from oasis_api import OasisBoard
from PyQt6.QtCore import Qt
from PyQt6.QtGui import QAction
from PyQt6.QtWidgets import (
    QComboBox,
    QFileDialog,
    QHBoxLayout,
    QLabel,
    QMainWindow,
    QMessageBox,
    QPushButton,
    QSpinBox,
    QTabWidget,
    QVBoxLayout,
    QWidget,
)

from .utils import apply_windows_app_id, build_app_icon
from .utils.i18n import BUS, current_language, is_chinese, toggle_language, tr
from .utils.theme import LANG_BUTTON_QSS, STATUS_BAR_QSS
from .widgets import BoardTab

DEFAULT_SERIAL_BAUDRATE = 1_000_000


class DashboardApp(QMainWindow):
    """Top-level window that coordinates the various OASIS widgets."""

    def __init__(self):
        super().__init__()
        self.setWindowTitle(tr("app.title"))
        self.resize(1080, 700)
        self.setWindowIcon(build_app_icon())

        pg.setConfigOption("background", "#1e1e1e")
        pg.setConfigOption("foreground", "#d4d4d4")
        apply_windows_app_id()

        self._create_menu_bar()
        self._create_main_layout()
        self._create_status_bar()
        self.refresh_ports()
        self.mode_combo.currentIndexChanged.connect(self.update_mode_widgets)
        self.update_mode_widgets()
        BUS.language_changed.connect(self.retranslate)

    def _create_menu_bar(self) -> None:
        menubar = self.menuBar()
        self.about_menu = menubar.addMenu(tr("menu.about"))
        self.about_action = QAction(tr("action.about"), self)
        self.about_action.triggered.connect(self.show_about_dialog)
        self.about_menu.addAction(self.about_action)

    def _create_status_bar(self) -> None:
        status = self.statusBar()
        status.setStyleSheet(STATUS_BAR_QSS)
        status.showMessage(tr("app.ready"))

        # 一键切换界面语言：选中态表示当前为中文
        self.lang_btn = QPushButton(tr("lang.button"))
        self.lang_btn.setCheckable(True)
        self.lang_btn.setChecked(is_chinese())
        self.lang_btn.setCursor(Qt.CursorShape.PointingHandCursor)
        self.lang_btn.setStyleSheet(LANG_BUTTON_QSS)
        self.lang_btn.setToolTip(tr("lang.tooltip.zh" if is_chinese() else "lang.tooltip.en"))
        self.lang_btn.clicked.connect(self._on_language_clicked)
        status.addPermanentWidget(self.lang_btn)

    def _on_language_clicked(self) -> None:
        toggle_language()

    def _create_main_layout(self) -> None:
        top_widget = QWidget()
        top_layout = QHBoxLayout()
        top_widget.setLayout(top_layout)

        self.mode_combo = QComboBox()
        self.mode_combo.addItem(tr("mode.serial"), "serial")
        self.mode_combo.addItem(tr("mode.tcp"), "tcp")

        self.refresh_btn = QPushButton(tr("btn.refresh"))
        self.refresh_btn.clicked.connect(self.refresh_ports)

        self.com_label = QLabel(tr("label.serial_port"))
        self.com_combo = QComboBox()
        self.com_combo.setMinimumWidth(100)

        self.tcp_label = QLabel(tr("label.tcp_ip"))
        self.ip_edit = QComboBox()
        self.ip_edit.setEditable(True)
        self.ip_edit.addItem("192.168.4.1")

        self.tcp_port_label = QLabel(tr("label.tcp_port"))
        self.tcp_port_spin = QSpinBox()
        self.tcp_port_spin.setRange(1, 65535)
        self.tcp_port_spin.setValue(5025)

        self.connect_btn = QPushButton(tr("btn.connect"))
        self.connect_btn.clicked.connect(self.connect_device)

        self.import_btn = QPushButton(tr("btn.import_file"))
        self.import_btn.clicked.connect(self.import_data_file)
        self.merge_btn = QPushButton(tr("btn.merge_h5"))
        self.merge_btn.clicked.connect(self.merge_h5_files)

        top_layout.addWidget(self.mode_combo)
        top_layout.addWidget(self.refresh_btn)
        top_layout.addWidget(self.com_label)
        top_layout.addWidget(self.com_combo)
        top_layout.addWidget(self.tcp_label)
        top_layout.addWidget(self.ip_edit)
        top_layout.addWidget(self.tcp_port_label)
        top_layout.addWidget(self.tcp_port_spin)
        top_layout.addStretch()
        top_layout.addWidget(self.connect_btn)
        top_layout.addWidget(self.import_btn)
        top_layout.addWidget(self.merge_btn)

        central = QWidget()
        main_layout = QVBoxLayout(central)
        main_layout.addWidget(top_widget)

        self.tabs = QTabWidget()
        self.tabs.setTabsClosable(True)
        self.tabs.tabCloseRequested.connect(self.close_tab)
        main_layout.addWidget(self.tabs)

        self.setCentralWidget(central)

    # ------------------------------------------------------------------
    # 语言切换
    # ------------------------------------------------------------------
    def retranslate(self, *_args) -> None:
        """语言变更后就地刷新全部界面文本（无需重启）。"""
        self.setWindowTitle(tr("app.title"))
        self.statusBar().showMessage(tr("app.ready"))
        self.about_menu.setTitle(tr("menu.about"))
        self.about_action.setText(tr("action.about"))

        self.mode_combo.setItemText(0, tr("mode.serial"))
        self.mode_combo.setItemText(1, tr("mode.tcp"))
        self.refresh_btn.setText(tr("btn.refresh"))
        self.com_label.setText(tr("label.serial_port"))
        self.tcp_label.setText(tr("label.tcp_ip"))
        self.tcp_port_label.setText(tr("label.tcp_port"))
        self.connect_btn.setText(tr("btn.connect"))
        self.import_btn.setText(tr("btn.import_file"))
        self.merge_btn.setText(tr("btn.merge_h5"))

        for index in range(self.com_combo.count()):
            if self.com_combo.itemData(index) == "":
                self.com_combo.setItemText(index, tr("app.no_ports"))

        self.lang_btn.setChecked(is_chinese())
        self.lang_btn.setToolTip(tr("lang.tooltip.zh" if is_chinese() else "lang.tooltip.en"))

        for index in range(self.tabs.count()):
            widget = self.tabs.widget(index)
            if isinstance(widget, BoardTab):
                widget.retranslate()
                self.tabs.setTabText(index, widget.tab_title())

    def update_mode_widgets(self) -> None:
        is_serial = self.mode_combo.currentData() == "serial"
        self.com_label.setVisible(is_serial)
        self.com_combo.setVisible(is_serial)
        self.refresh_btn.setVisible(is_serial)
        self.tcp_label.setVisible(not is_serial)
        self.ip_edit.setVisible(not is_serial)
        self.tcp_port_label.setVisible(not is_serial)
        self.tcp_port_spin.setVisible(not is_serial)

    def _connected_serial_ports(self) -> set:
        return {tab.port for tab in self.board_tabs() if tab.mode == "serial" and tab.port}

    def refresh_ports(self) -> None:
        try:
            import serial.tools.list_ports

            self.com_combo.clear()
            connected = self._connected_serial_ports()
            ports = [
                port.device
                for port in serial.tools.list_ports.comports()
                if port.device not in connected
            ]
            for port in ports:
                self.com_combo.addItem(port, port)
            if not ports:
                self.com_combo.addItem(tr("app.no_ports"), "")
        except Exception as exc:
            QMessageBox.warning(
                self,
                tr("msg.serial_ports_title"),
                tr("msg.serial_ports_error", exc=exc),
            )

    def connect_device(self) -> None:
        mode = self.mode_combo.currentData()
        if mode == "serial":
            port = self.com_combo.currentData()
            if not port:
                QMessageBox.warning(
                    self, tr("msg.no_port_title"), tr("msg.no_port_text")
                )
                return
            tab = BoardTab(mode="serial", port=port, baudrate=DEFAULT_SERIAL_BAUDRATE)
        else:
            ip_address = self.ip_edit.currentText().strip()
            tcp_port = self.tcp_port_spin.value()
            if not ip_address:
                QMessageBox.warning(self, tr("msg.no_ip_title"), tr("msg.no_ip_text"))
                return
            tab = BoardTab(mode="tcp", ip=ip_address, tcp_port=tcp_port)
        tab.connect_and_fetch_info()
        self.tabs.addTab(tab, tab.tab_title())
        self.tabs.setCurrentWidget(tab)
        self.refresh_ports()

    def board_tabs(self) -> list:
        """All open BoardTab widgets, in tab order."""
        return [
            widget
            for widget in (self.tabs.widget(index) for index in range(self.tabs.count()))
            if isinstance(widget, BoardTab)
        ]

    def close_tab(self, index: int) -> None:
        widget = self.tabs.widget(index)
        self.tabs.removeTab(index)
        if isinstance(widget, BoardTab):
            widget.close_board()
            widget.deleteLater()
        self.refresh_ports()

    def closeEvent(self, event) -> None:
        for index in range(self.tabs.count()):
            widget = self.tabs.widget(index)
            if isinstance(widget, BoardTab):
                widget.close_board()
        super().closeEvent(event)

    def import_data_file(self) -> None:
        filename, _ = QFileDialog.getOpenFileName(
            self, tr("dlg.import_title"), "", tr("filter.oasis_data")
        )
        if not filename:
            return
        board = OasisBoard(mode="offline")
        tab = BoardTab(mode="offline", board=board, is_passive=True)
        tab.import_data_file(filename)
        tab.set_source("imported", os.path.basename(filename))
        self.tabs.addTab(tab, tab.tab_title())
        self.tabs.setCurrentWidget(tab)

    def merge_h5_files(self) -> None:
        file_list, _ = QFileDialog.getOpenFileNames(
            self,
            tr("dlg.merge_open"),
            "",
            tr("filter.h5"),
        )
        if not file_list:
            return
        if len(file_list) < 2:
            QMessageBox.warning(self, tr("msg.merge_title"), tr("msg.merge_need_two"))
            return

        output_file, _ = QFileDialog.getSaveFileName(
            self,
            tr("dlg.merge_save"),
            "merged_oasis.h5",
            tr("filter.h5"),
        )
        if not output_file:
            return

        try:
            result = OasisBoard.merge_h5_files(
                input_files=file_list,
                output_file=output_file,
                overwrite=True,
            )
            board = OasisBoard(mode="offline")
            tab = BoardTab(mode="offline", board=board, is_passive=True)
            tab.import_data_file(output_file)
            tab.set_source("merged", os.path.basename(output_file))
            self.tabs.addTab(tab, tab.tab_title())
            self.tabs.setCurrentWidget(tab)
            QMessageBox.information(
                self,
                tr("msg.merge_title"),
                tr(
                    "msg.merge_done",
                    files=result["board_count"],
                    channels=result["total_channels"],
                ),
            )
        except Exception as exc:
            QMessageBox.critical(self, tr("msg.merge_error_title"), str(exc))

    def show_about_dialog(self) -> None:
        QMessageBox.about(self, tr("dlg.about_title"), tr("about.body"))
