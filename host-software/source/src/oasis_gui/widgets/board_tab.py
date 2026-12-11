import os
from typing import Optional

import numpy as np
from oasis_api import OasisBoard
from PyQt6.QtCore import QEventLoop, QLocale, Qt, pyqtSignal
from PyQt6.QtGui import QPixmap
from PyQt6.QtWidgets import (
    QApplication,
    QCheckBox,
    QComboBox,
    QDialog,
    QDialogButtonBox,
    QDoubleSpinBox,
    QFileDialog,
    QFormLayout,
    QGridLayout,
    QGroupBox,
    QHBoxLayout,
    QLabel,
    QLineEdit,
    QMessageBox,
    QProgressDialog,
    QPushButton,
    QScrollArea,
    QSpinBox,
    QSizePolicy,
    QTextEdit,
    QVBoxLayout,
    QWidget,
)

from ..utils.acquisition import AcquisitionThread, BoardCommandThread
from ..utils.i18n import tr, translate_api_log
from ..utils.multiboard import default_filename
from ..utils.resources import board_image_path, logo_path
from ..utils.tcp_live import TcpLiveStreamThread
from .data_plot_dialog import DataPlotDialog
from .live_plot import LivePlotWidget

# Sample rates the firmware's CONVST clock can generate exactly (2^a * 5^b Hz);
# other rates are silently quantized by the LEDC divider, so the GUI only
# offers these. The API itself accepts arbitrary rates.
SAMPLE_FREQUENCIES_HZ = [250, 500, 1000, 2000, 4000, 8000, 16000, 32000, 64000, 100000]


class _BoardImageLabel(QLabel):
    """QLabel that rescales its pixmap to fit the label's current height."""

    widthChanged = pyqtSignal(int)

    def __init__(self, parent: Optional[QWidget] = None) -> None:
        super().__init__(parent)
        self._source: Optional[QPixmap] = None
        self.setAlignment(Qt.AlignmentFlag.AlignCenter)
        self.setMinimumSize(60, 60)
        self.setSizePolicy(QSizePolicy.Policy.Preferred, QSizePolicy.Policy.Expanding)

    def setSourcePixmap(self, pixmap: Optional[QPixmap]) -> None:
        self._source = pixmap if pixmap and not pixmap.isNull() else None
        self._rescale()

    def clear(self) -> None:
        self._source = None
        super().clear()

    def resizeEvent(self, event) -> None:
        super().resizeEvent(event)
        self._rescale()
        self.widthChanged.emit(self.width())

    def _rescale(self) -> None:
        if self._source is None:
            super().clear()
            return
        target_height = max(1, self.height())
        scaled = self._source.scaledToHeight(
            target_height, Qt.TransformationMode.SmoothTransformation
        )
        super().setPixmap(scaled)


class BoardTab(QWidget):
    """Widget that encapsulates device connection, acquisition, and data handling."""

    def __init__(
        self,
        mode: str = "serial",
        port: Optional[str] = None,
        baudrate: int = 1_000_000,
        ip: Optional[str] = None,
        tcp_port: int = 5025,
        board: Optional[OasisBoard] = None,
        is_passive: bool = False,
    ):
        super().__init__()
        self.mode = mode
        self.port = port
        self.baudrate = baudrate
        self.ip = ip
        self.tcp_port = tcp_port
        self.is_passive = is_passive
        self.data_loaded = False
        self._device_fields: Optional[dict] = None
        # (控件, 设值方法名, 文案键)：语言切换时统一刷新
        self._tr_items: list = []
        self._info_placeholder_key: Optional[str] = None
        self._adc_bits: Optional[int] = None
        self.source_kind: Optional[str] = None
        self.source_name: Optional[str] = None
        self.board = board or self._create_board()
        self._init_ui()
        self.retranslate()

    # ------------------------------------------------------------------
    # 文案注册与刷新
    # ------------------------------------------------------------------
    def _reg(self, widget, key: str, setter: str = "setText"):
        """登记一个需要随语言切换刷新的控件文本。"""
        self._tr_items.append((widget, setter, key))
        return widget

    def _label(self, key: str) -> QLabel:
        return self._reg(QLabel(), key)

    def retranslate(self, *_args) -> None:
        """按当前语言刷新本页所有文本（不重建控件，不丢状态）。"""
        for widget, setter, key in self._tr_items:
            getattr(widget, setter)(tr(key))

        self.info_group.setTitle(
            tr("info.imported_data") if self.is_passive else tr("info.selected_device")
        )

        if self._info_placeholder_key:
            self.info_text.setText(tr(self._info_placeholder_key))
        if self._adc_bits is not None:
            self.dev_adc_value.setText(tr("adc.text", bits=self._adc_bits))

        if not self.is_passive:
            self.mute_btn.setText(
                tr("btn.unmute") if self.mute_btn.isChecked() else tr("btn.mute")
            )
            self.wifi_btn.setText(
                tr("btn.enable_wifi") if self.wifi_btn.isChecked() else tr("btn.disable_wifi")
            )

    def set_source(self, kind: str, name: str) -> None:
        """记录离线标签页的数据来源，供标签标题跟随语言切换。"""
        self.source_kind = kind
        self.source_name = name

    def _create_board(self) -> OasisBoard:
        if self.mode == "serial":
            return OasisBoard(mode="serial", port=self.port, baudrate=self.baudrate)
        if self.mode == "tcp":
            return OasisBoard(mode="tcp", ip=self.ip, tcp_port=self.tcp_port)
        return OasisBoard(mode="offline")

    def _build_device_info_view(self) -> QWidget:
        container = QWidget()
        layout = QHBoxLayout(container)
        layout.setContentsMargins(10, 0, 0, 0)
        layout.setSpacing(24)

        self.board_image_label = _BoardImageLabel()
        self.board_image_label.setMaximumWidth(220)
        layout.addWidget(self.board_image_label)

        grid = QGridLayout()
        grid.setHorizontalSpacing(12)
        grid.setVerticalSpacing(4)

        self.dev_arch_value = QLabel()
        self.dev_name_value = QLabel()
        self.dev_hw_value = QLabel()
        self.dev_fw_value = QLabel()
        self.dev_adc_value = QLabel()

        rows = (
            ("info.arch", self.dev_arch_value),
            ("info.name", self.dev_name_value),
            ("info.hw", self.dev_hw_value),
            ("info.fw", self.dev_fw_value),
            ("info.adc", self.dev_adc_value),
        )
        for row, (label_key, value_widget) in enumerate(rows):
            grid.addWidget(self._label(label_key), row, 0)
            grid.addWidget(value_widget, row, 1, 1, 2)

        feature_row = len(rows)
        grid.addWidget(self._label("info.features"), feature_row, 0)
        self.dev_teds_cb = self._reg(QCheckBox(), "feat.teds")
        self.dev_teds_cb.setEnabled(False)
        self.dev_wss_cb = self._reg(QCheckBox(), "feat.wss")
        self.dev_wss_cb.setEnabled(False)
        grid.addWidget(self.dev_teds_cb, feature_row, 1)
        grid.addWidget(self.dev_wss_cb, feature_row, 2)
        grid.setColumnStretch(2, 1)

        layout.addLayout(grid, 1)

        self.logo_label = _BoardImageLabel()
        self.logo_label.setMaximumWidth(140)
        logo_pixmap = QPixmap(str(logo_path()))
        if not logo_pixmap.isNull():
            self.logo_label.setSourcePixmap(logo_pixmap)
        layout.addWidget(self.logo_label)
        layout.setContentsMargins(10, 0, 10, 0)

        return container

    @staticmethod
    def _parse_device_info_fields(raw: str) -> Optional[dict]:
        cleaned = raw.replace("\r", "").replace("\n", "")
        fields = [entry.strip() for entry in cleaned.split(";") if entry.strip()]
        if not fields:
            return None
        if ")" in fields[0]:
            fields[0] = fields[0].rsplit(")", 1)[-1].strip()
        if len(fields) < 7:
            return None
        try:
            return {
                "hw_version": fields[0],
                "fw_version": fields[1],
                "adc_bits": int(fields[2]),
                "teds": int(fields[3]),
                "wss": int(fields[4]),
                "device_name": fields[5],
                "architecture": fields[6],
            }
        except ValueError:
            return None

    def _apply_device_info(self, fields: dict) -> None:
        self.dev_arch_value.setText(fields["architecture"])
        self.dev_name_value.setText(fields["device_name"])
        self.dev_hw_value.setText(fields["hw_version"])
        self.dev_fw_value.setText(fields["fw_version"])
        bits = fields["adc_bits"]
        self._adc_bits = bits
        self.dev_adc_value.setText(tr("adc.text", bits=bits))
        self.dev_teds_cb.setChecked(bool(fields["teds"]))
        self.dev_wss_cb.setChecked(bool(fields["wss"]))

        pixmap = QPixmap(str(board_image_path(fields["architecture"])))
        self.board_image_label.setSourcePixmap(pixmap if not pixmap.isNull() else None)

        self.device_info_view.setVisible(True)
        self.info_scroll.setVisible(False)

    def _apply_info_text(self, text: str) -> None:
        self._info_placeholder_key = None
        self.info_text.setText(text)
        self.info_scroll.setVisible(True)
        self.device_info_view.setVisible(False)

    def _ensure_connected(self) -> None:
        if not self.board.connected:
            self.board.connect()

    def _refresh_device_info_view(self, busy_message: Optional[str] = None) -> None:
        message = busy_message or tr("busy.reading_info")
        raw = self._run_on_worker(message, self.board.device_raw_info)
        fields = self._parse_device_info_fields(raw)
        self._device_fields = fields
        if fields is None:
            info = self._run_on_worker(message, self.board.device_info)
            self._apply_info_text(info.replace("\n", "<br>"))
        else:
            self._apply_device_info(fields)

    def tab_title(self) -> str:
        if self.source_kind == "imported":
            return tr("tab.imported", name=self.source_name or "")
        if self.source_kind == "merged":
            return tr("tab.merged", name=self.source_name or "")
        if self.mode == "serial":
            connection = self.port or "?"
        elif self.mode == "tcp":
            connection = f"{self.ip}:{self.tcp_port}" if self.ip else "?"
        else:
            connection = tr("tab.offline")
        if self._device_fields:
            return (
                f"{self._device_fields['architecture']} - "
                f"{self._device_fields['device_name']} ({connection})"
            )
        return tr("tab.oasis_mode", mode=self.mode.upper())

    def _init_ui(self) -> None:
        main_layout = QVBoxLayout(self)
        self.info_group = QGroupBox()

        info_box = QVBoxLayout()
        self.device_info_view = self._build_device_info_view()
        info_box.addWidget(self.device_info_view)

        self.info_text = QLabel()
        self.info_text.setWordWrap(True)
        self.info_scroll = QScrollArea()
        self.info_scroll.setWidgetResizable(True)
        info_container = QWidget()
        info_container_layout = QVBoxLayout(info_container)
        info_container_layout.addWidget(self.info_text)
        info_container_layout.addStretch()
        self.info_scroll.setWidget(info_container)
        info_box.addWidget(self.info_scroll)

        self.device_info_view.setVisible(False)
        self._info_placeholder_key = (
            "info.no_device_file" if self.is_passive else "info.not_connected"
        )
        self.info_text.setText(tr(self._info_placeholder_key))

        if not self.is_passive:
            self.set_device_info_btn = self._reg(QPushButton(), "btn.set_device_info")
            self.set_device_info_btn.clicked.connect(self.set_device_info_dialog)

            self.mute_btn = QPushButton()
            self.mute_btn.setCheckable(True)
            self.mute_btn.toggled.connect(self._on_mute_toggled)

            self.wifi_btn = QPushButton()
            self.wifi_btn.setCheckable(True)
            self.wifi_btn.toggled.connect(self._on_wifi_toggled)

            self.identify_btn = self._reg(QPushButton(), "btn.identify")
            self.identify_btn.clicked.connect(self._on_identify_clicked)

            device_buttons_row = QHBoxLayout()
            device_buttons_row.setContentsMargins(10, 0, 10, 0)
            device_buttons_row.setSpacing(24)

            buttons_indent = QWidget()
            buttons_indent.setFixedWidth(self.board_image_label.width())
            self.board_image_label.widthChanged.connect(buttons_indent.setFixedWidth)
            device_buttons_row.addWidget(buttons_indent)

            buttons_inner = QHBoxLayout()
            buttons_inner.setSpacing(6)
            buttons_inner.addWidget(self._label("label.device_control"))
            buttons_inner.addWidget(self.set_device_info_btn)
            buttons_inner.addWidget(self.mute_btn)
            buttons_inner.addWidget(self.wifi_btn)
            buttons_inner.addWidget(self.identify_btn)
            buttons_inner.addStretch(1)
            device_buttons_row.addLayout(buttons_inner)

            info_box.addSpacing(12)
            info_box.addLayout(device_buttons_row)
        self.info_group.setLayout(info_box)
        self.info_group.setFixedHeight(240)
        main_layout.addWidget(self.info_group)

        config_group = self._build_config_group() if not self.is_passive else None
        if config_group:
            config_group.setFixedHeight(160)
            main_layout.addWidget(config_group)

        actions_layout = QHBoxLayout()
        self.show_plot_cb = self._reg(QCheckBox(), "chk.show_plot")
        self.show_plot_cb.setChecked(True)
        self.save_h5_cb = self._reg(QCheckBox(), "chk.save_h5")
        self.save_mat_cb = self._reg(QCheckBox(), "chk.save_mat")
        self.show_data_btn = self._reg(QPushButton(), "btn.show_data")
        self.save_data_btn = self._reg(QPushButton(), "btn.save_data")
        self.show_data_btn.clicked.connect(self.plot_data_dialog)
        self.save_data_btn.clicked.connect(self.save_data_dialog)

        for widget in (
            self.show_plot_cb,
            self.save_h5_cb,
            self.save_mat_cb,
            self.show_data_btn,
            self.save_data_btn,
        ):
            actions_layout.addWidget(widget)

        control_panel = QWidget()
        control_layout = QVBoxLayout(control_panel)
        control_layout.setContentsMargins(0, 0, 0, 0)
        control_layout.addLayout(actions_layout)

        if not self.is_passive:
            ctrl_layout = QHBoxLayout()
            self.start_btn = self._reg(QPushButton(), "btn.start")
            self.start_btn.clicked.connect(self.start_acquisition)
            self.abort_btn = self._reg(QPushButton(), "btn.abort")
            self.abort_btn.setEnabled(False)
            self.save_h5_cb.setChecked(True)
            ctrl_layout.addWidget(self.start_btn)
            ctrl_layout.addWidget(self.abort_btn)
            control_layout.addLayout(ctrl_layout)

        # Live waveform panel (TCP only): populated during ACQ:STREAM? samples.
        self.live_group = self._reg(QGroupBox(), "live.group", "setTitle")
        live_box = QVBoxLayout()
        live_box.setContentsMargins(2, 2, 2, 2)
        self.live_plot = LivePlotWidget()
        self._live_plot_ref = self.live_plot
        live_box.addWidget(self.live_plot)
        self.live_group.setLayout(live_box)
        self.live_group.setVisible(False)
        # 8 stacked channel plots need real height to be readable. Give the
        # waveform area 3x the log area's stretch and a sensible minimum.
        self.live_group.setMinimumHeight(360)
        main_layout.addWidget(self.live_group, 3)

        self.log = QTextEdit()
        self.log.setReadOnly(True)
        self.log.setMinimumHeight(100)
        self.log.setLineWrapMode(QTextEdit.LineWrapMode.NoWrap)
        self.log.setVerticalScrollBarPolicy(Qt.ScrollBarPolicy.ScrollBarAlwaysOn)

        control_panel.setSizePolicy(QSizePolicy.Policy.Preferred, QSizePolicy.Policy.Maximum)
        main_layout.addWidget(control_panel)
        main_layout.addWidget(self.log, 1)
        if self.mode != "tcp":
            self.live_group.hide()

        self.setLayout(main_layout)

    def _build_config_group(self) -> QGroupBox:
        config_group = QGroupBox()
        self._reg(config_group, "cfg.group", "setTitle")
        form = QFormLayout()
        form.setVerticalSpacing(4)
        form.setHorizontalSpacing(8)
        form.setContentsMargins(8, 6, 8, 6)

        voltage_combo_width = 70

        self.set_all_voltage = QComboBox()
        self.set_all_voltage.addItems(["2.5", "5", "6.25", "10", "12.5"])
        self.set_all_voltage.setFixedWidth(voltage_combo_width)
        set_all_btn = self._reg(QPushButton(), "cfg.set_all_btn")
        set_all_btn.clicked.connect(self.set_all_voltage_ranges)

        grid = QGridLayout()
        grid.setVerticalSpacing(2)
        grid.setHorizontalSpacing(6)
        grid.addWidget(self._label("cfg.set_all"), 0, 0)
        grid.addWidget(self.set_all_voltage, 0, 1)
        grid.addWidget(set_all_btn, 0, 2)
        grid.addWidget(self._label("cfg.voltage_range"), 1, 0)

        # Create per-channel controls
        self.voltage_ranges = [QComboBox() for _ in range(8)]
        for idx, combo in enumerate(self.voltage_ranges):
            combo.addItems(["2.5", "5", "6.25", "10", "12.5"])
            combo.setCurrentText("2.5")
            combo.setFixedWidth(voltage_combo_width)

            label = QLabel(f"{idx + 1}:")
            label.setAlignment(Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter)

            # Each channel uses two columns (label + combo)
            col = 1 + idx * 2
            grid.addWidget(label, 1, col)
            grid.addWidget(combo, 1, col + 1)

        self.sample_time = QDoubleSpinBox()
        self.sample_time.setLocale(QLocale.c())
        self.sample_time.setValue(2)
        self.sample_time.setRange(0.01, 6000)
        self.sample_freq = QComboBox()
        self.sample_freq.addItems([str(freq) for freq in SAMPLE_FREQUENCIES_HZ])
        self.sample_freq.setCurrentText("8000")
        self.oversampling = QComboBox()
        self.oversampling.addItems(
            ["x1", "x2", "x4", "x8", "x16", "x32", "x64", "x128", "x256"]
        )

        timing_row = QGridLayout()
        timing_row.setVerticalSpacing(2)
        timing_row.setHorizontalSpacing(6)
        timing_row.setContentsMargins(0, 0, 0, 0)
        timing_row.addWidget(self._label("cfg.sample_time"), 0, 0)
        timing_row.addWidget(self.sample_time, 0, 1)
        timing_row.addWidget(self._label("cfg.sample_freq"), 0, 2)
        timing_row.addWidget(self.sample_freq, 0, 3)
        timing_row.addWidget(self._label("cfg.oversampling"), 0, 4)
        timing_row.addWidget(self.oversampling, 0, 5)
        timing_row.setColumnStretch(6, 1)
        timing_container = QWidget()
        timing_container.setLayout(timing_row)

        form.addRow(timing_container)
        form.addRow(grid)

        self.level_trigger = self._reg(QCheckBox(), "cfg.level_trigger")
        self.trigger_level = QDoubleSpinBox()
        self.trigger_level.setLocale(QLocale.c())
        self.trigger_level.setRange(0, 100)
        self.trigger_level.setValue(0.2)
        self.trigger_level.setEnabled(False)
        self.level_trigger.toggled.connect(self.trigger_level.setEnabled)
        form.addRow(self.level_trigger, self.trigger_level)

        self.save_defaults_btn = self._reg(QPushButton(), "btn.save_defaults")
        self.save_defaults_btn.clicked.connect(self.save_default_parameters)
        form.addRow(self.save_defaults_btn)
        config_group.setLayout(form)
        return config_group

    def set_all_voltage_ranges(self) -> None:
        value = self.set_all_voltage.currentText()
        for combo in self.voltage_ranges:
            combo.setCurrentText(value)

    # ------------------------------------------------------------------
    # 日志
    # ------------------------------------------------------------------
    def _log(self, tag: str, key: str, **kwargs) -> None:
        """按语言写出带标签的日志行，tag ∈ gui / warn / error / progress。"""
        self._append_log(f"[{tr('tag.' + tag)}] {tr(key, **kwargs)}")

    def connect_and_fetch_info(self) -> None:
        self._log("gui", "log.connecting")
        try:
            self._run_on_worker(tr("busy.connecting"), self._ensure_connected)
            self._refresh_device_info_view(tr("busy.reading_info"))
            self._log("gui", "log.connected")
        except Exception as exc:
            self._apply_info_text(f"[{tr('tag.error')}] {exc}")
            self._log("error", "log.connected_failed", exc=exc)
            return
        self._load_device_default_parameters()

    def _load_device_default_parameters(self) -> None:
        if self.is_passive:
            return
        try:
            params = self._run_on_worker(
                tr("busy.reading_defaults"),
                self.board.read_parameters_from_device,
            )
        except Exception as exc:
            self._log("warn", "log.defaults_read_failed", exc=exc)
            return
        self.sample_time.setValue(float(params["t_sample"]))
        self._set_sample_freq(int(params["f_sample"]))
        self.oversampling.setCurrentText(f"x{2 ** int(params['oversampling'])}")
        for combo, voltage in zip(self.voltage_ranges, params["voltage_range"]):
            combo.setCurrentText(f"{float(voltage):g}")
        self.level_trigger.setChecked(bool(params["trigger_mode"]))
        if float(params["trigger_level"]) > 0:
            self.trigger_level.setValue(float(params["trigger_level"]))
        self._log("gui", "log.defaults_loaded")

    def _set_sample_freq(self, value: int) -> None:
        """Select the nearest supported sample frequency in the dropdown."""
        nearest = min(SAMPLE_FREQUENCIES_HZ, key=lambda freq: abs(freq - value))
        if nearest != value:
            self._log("warn", "log.freq_not_selectable", value=value, nearest=nearest)
        self.sample_freq.setCurrentText(str(nearest))

    def _device_info_defaults(self) -> dict:
        defaults = {
            "architecture_id": 2,
            "hw_major": 1,
            "hw_minor": 0,
            "adc_bits": 18,
            "teds": 0,
            "wss": 0,
            "device_name": "UNSET",
        }
        try:
            current = tr("busy.reading_current")
            self._run_on_worker(current, self._ensure_connected)
            raw = self._run_on_worker(current, self.board.device_raw_info)
            parsed = self._parse_device_info_fields(raw)
            if parsed is not None:
                hw_major, hw_minor = parsed["hw_version"].split(".", 1)
                defaults["hw_major"] = int(hw_major)
                defaults["hw_minor"] = int(hw_minor)
                defaults["adc_bits"] = parsed["adc_bits"]
                defaults["teds"] = parsed["teds"]
                defaults["wss"] = parsed["wss"]
                defaults["device_name"] = parsed["device_name"]
                arch_map = {"Original OASIS": 0, "OASIS-UROS": 1, "OASIS-ERIS": 2}
                defaults["architecture_id"] = arch_map.get(
                    parsed["architecture"], defaults["architecture_id"]
                )
        except Exception as exc:
            self._log("warn", "log.prefill_failed", exc=exc)
        return defaults

    def set_device_info_dialog(self) -> None:
        self._log("gui", "log.reading_current")
        defaults = self._device_info_defaults()
        dialog = QDialog(self)
        dialog.setWindowTitle(tr("dlg.set_device_info"))
        form = QFormLayout(dialog)

        architecture = QComboBox()
        architecture.addItem("OASIS-ERIS", 2)
        architecture.addItem("OASIS-UROS", 1)
        architecture.addItem("Original OASIS", 0)
        architecture.setCurrentIndex(max(0, architecture.findData(defaults["architecture_id"])))

        hw_major = QSpinBox()
        hw_major.setRange(0, 255)
        hw_major.setValue(defaults["hw_major"])
        hw_minor = QSpinBox()
        hw_minor.setRange(0, 255)
        hw_minor.setValue(defaults["hw_minor"])
        adc_bits = QSpinBox()
        adc_bits.setRange(0, 255)
        adc_bits.setValue(defaults["adc_bits"])

        teds = QComboBox()
        teds.addItems(["0", "1"])
        teds.setCurrentText(str(defaults["teds"]))
        wss = QComboBox()
        wss.addItems(["0", "1"])
        wss.setCurrentText(str(defaults["wss"]))
        device_name = QLineEdit(defaults["device_name"])
        device_name.setMaxLength(24)

        form.addRow(tr("field.arch"), architecture)
        form.addRow(tr("field.hw_major"), hw_major)
        form.addRow(tr("field.hw_minor"), hw_minor)
        form.addRow(tr("field.adc_bits"), adc_bits)
        form.addRow(tr("field.teds"), teds)
        form.addRow(tr("field.wss"), wss)
        form.addRow(tr("field.device_name"), device_name)

        buttons = QDialogButtonBox(
            QDialogButtonBox.StandardButton.Ok | QDialogButtonBox.StandardButton.Cancel
        )
        buttons.accepted.connect(dialog.accept)
        buttons.rejected.connect(dialog.reject)
        form.addRow(buttons)

        if dialog.exec() != QDialog.DialogCode.Accepted:
            return

        self._log("gui", "log.writing_info")
        try:
            self._run_on_worker(
                tr("busy.writing_info"),
                self.board.set_device_info,
                architecture.currentData(),
                hw_major.value(),
                hw_minor.value(),
                adc_bits.value(),
                int(teds.currentText()),
                int(wss.currentText()),
                device_name.text(),
            )
            self._refresh_device_info_view(tr("busy.reading_updated"))
            self._log("gui", "log.device_updated")
            QMessageBox.information(
                self, tr("msg.device_saved_title"), tr("msg.device_saved_text")
            )
        except Exception as exc:
            QMessageBox.critical(self, tr("msg.device_error_title"), str(exc))
            self._log("error", "log.device_write_failed", exc=exc)

    def _on_mute_toggled(self, checked: bool) -> None:
        action = self.board.mute_buzzer if checked else self.board.unmute_buzzer
        if checked:
            busy_key, error_key, fail_key = "busy.muting", "msg.mute_error", "log.mute_failed"
        else:
            busy_key, error_key, fail_key = (
                "busy.unmuting",
                "msg.unmute_error",
                "log.unmute_failed",
            )
        try:
            self._run_on_worker(tr(busy_key), action)
            self.mute_btn.setText(tr("btn.unmute") if checked else tr("btn.mute"))
            self._log("gui", "log.buzzer_muted" if checked else "log.buzzer_unmuted")
        except Exception as exc:
            self.mute_btn.blockSignals(True)
            self.mute_btn.setChecked(not checked)
            self.mute_btn.blockSignals(False)
            QMessageBox.critical(self, tr(error_key), str(exc))
            self._log("error", fail_key, exc=exc)

    def _on_wifi_toggled(self, checked: bool) -> None:
        action = self.board.disable_wifi if checked else self.board.enable_wifi
        if checked:
            busy_key = "busy.disabling_wifi"
            error_key = "msg.disable_wifi_error"
            fail_key = "log.disable_wifi_failed"
        else:
            busy_key = "busy.enabling_wifi"
            error_key = "msg.enable_wifi_error"
            fail_key = "log.enable_wifi_failed"
        try:
            self._run_on_worker(tr(busy_key), action)
            self.wifi_btn.setText(tr("btn.enable_wifi") if checked else tr("btn.disable_wifi"))
            self._log("gui", "log.wifi_disabled" if checked else "log.wifi_enabled")
        except Exception as exc:
            self.wifi_btn.blockSignals(True)
            self.wifi_btn.setChecked(not checked)
            self.wifi_btn.blockSignals(False)
            QMessageBox.critical(self, tr(error_key), str(exc))
            self._log("error", fail_key, exc=exc)

    def _on_identify_clicked(self) -> None:
        try:
            self._run_on_worker(tr("busy.identifying"), self.board.identify)
            self._log("gui", "log.identify_sent")
        except Exception as exc:
            QMessageBox.critical(self, tr("msg.identify_error"), str(exc))
            self._log("error", "log.identify_failed", exc=exc)

    def _additional_board_ports(self) -> list:
        """Serial ports of all other open board tabs; they sample in sync via CONVST."""
        window = self.window()
        tabs_getter = getattr(window, "board_tabs", None)
        if not callable(tabs_getter):
            return []
        ports = []
        for tab in tabs_getter():
            if tab is self or tab.is_passive:
                continue
            if tab.mode == "serial" and tab.port and tab.port != self.port:
                if tab.port not in ports:
                    ports.append(tab.port)
            elif tab.mode == "tcp":
                self._log("warn", "log.multi_skip_tcp", ip=tab.ip, port=tab.tcp_port)
        return ports

    def _build_tcp_stream_params(self) -> str:
        """Compose the 13-token SCPI parameter string for ACQ:STREAM?."""
        board = self.board
        t_sample = float(board.t_sample)
        f_sample = int(board.f_sample)
        trigger_level = float(board.trigger_level) if board.trigger_mode else 0.0
        sync_mode = int(board.sync_mode)
        voltage_ids = [
            int(OasisBoard.VOLTAGE_RANGE_ID[float(v)]) for v in board.voltage_range
        ]
        oversampling = int(board.oversampling)
        parts = [str(t_sample), str(f_sample), str(trigger_level), str(sync_mode)]
        parts.extend(str(v) for v in voltage_ids)
        parts.append(str(oversampling))
        return ",".join(parts)

    def _start_tcp_live_acquisition(self) -> None:
        if not self.ip:
            QMessageBox.warning(self, tr("msg.no_port_title"), tr("msg.no_port_text"))
            return
        # The firmware TCP server is single-client: it only serves the socket
        # the GUI already opened (board.sock). A fresh connection would never
        # be accepted, so reuse the existing one instead of creating another.
        if not getattr(self.board, "connected", False) or getattr(self.board, "sock", None) is None:
            QMessageBox.warning(self, tr("msg.no_port_title"), tr("msg.no_port_text"))
            return
        params = self._build_tcp_stream_params()
        plot = getattr(self, "_live_plot_ref", None)
        if plot is not None:
            plot.reset()

        show_live = self.show_plot_cb.isChecked()
        self.live_group.setVisible(show_live)

        self.tcp_live_thread = TcpLiveStreamThread(
            self.board.sock,
            params,
            self.board.voltage_range,
            self.board.bits_per_sample,
        )
        self.tcp_live_thread.frame.connect(self._on_live_frame)
        self.tcp_live_thread.log.connect(self._append_log)
        self.tcp_live_thread.progress.connect(
            lambda value: self._log("progress", "log.progress", value=value)
        )
        self.tcp_live_thread.failed.connect(self._on_tcp_live_failed)
        self.tcp_live_thread.finished_ok.connect(self._on_tcp_live_done)
        self.start_btn.setEnabled(False)
        self.abort_btn.setEnabled(True)
        self.tcp_live_thread.start()

    def _on_live_frame(self, frame: dict) -> None:
        plot = getattr(self, "_live_plot_ref", None)
        if plot is not None:
            plot.append_frame(frame)

    def _on_tcp_live_failed(self, message: str) -> None:
        self.start_btn.setEnabled(True)
        self.abort_btn.setEnabled(False)
        self._log("error", "log.acq_failed")
        self._append_log(f"[LIVE] {message}")
        QMessageBox.critical(self, tr("msg.save_error"), message)

    def _on_tcp_live_done(self, worker) -> None:
        self.start_btn.setEnabled(True)
        self.abort_btn.setEnabled(False)
        if worker.full_data is None:
            self._log("gui", "log.acq_failed")
            return
        self.board.OASISData = worker.full_data
        self.board.t = np.arange(
            0, worker.full_data.shape[1], 1 / float(self.board.f_sample)
        )
        self.data_loaded = True
        self._log("gui", "log.acq_done")
        if self.save_h5_cb.isChecked():
            self.save_data_dialog(fmt="h5")
        if self.save_mat_cb.isChecked():
            self.save_data_dialog(fmt="mat")

    def start_acquisition(self) -> None:
        self._log("gui", "log.acq_starting")
        self.update_board_parameters()

        if self.mode == "tcp":
            self._start_tcp_live_acquisition()
            return

        additional_ports = self._additional_board_ports()
        custom_filename = None
        primary_label = "primary"
        if additional_ports:
            custom_filename = default_filename()
            if self._device_fields and self._device_fields.get("device_name"):
                primary_label = self._device_fields["device_name"]
            self._log(
                "gui",
                "log.multi_primary",
                count=len(additional_ports),
                ports=", ".join(additional_ports),
            )
            self._log("gui", "log.sample_filename", name=custom_filename)

        self.thread = AcquisitionThread(
            self.board,
            custom_filename=custom_filename,
            additional_ports=additional_ports,
            primary_label=primary_label,
        )
        self.thread.log.connect(self._append_log)
        self.thread.progress.connect(
            lambda value: self._log("progress", "log.progress", value=value)
        )
        self.thread.finished.connect(self.handle_acquisition_done)
        self.start_btn.setEnabled(False)
        self.abort_btn.setEnabled(False)
        self.thread.start()

    def save_default_parameters(self) -> None:
        try:
            self.update_board_parameters()
            self.board.write_parameters_to_device()
            QMessageBox.information(
                self, tr("msg.save_defaults_title"), tr("msg.save_defaults_text")
            )
            self._log("gui", "log.defaults_saved")
        except Exception as exc:
            QMessageBox.critical(self, tr("msg.save_defaults_error"), str(exc))
            self._log("error", "log.defaults_save_failed", exc=exc)

    def update_board_parameters(self) -> None:
        oversampling_map = {
            "x1": 0,
            "x2": 1,
            "x4": 2,
            "x8": 3,
            "x16": 4,
            "x32": 5,
            "x64": 6,
            "x128": 7,
            "x256": 8,
        }
        sample_time = self.sample_time.value()
        sample_freq = int(self.sample_freq.currentText())
        oversampling = oversampling_map[self.oversampling.currentText()]
        voltages = [float(combo.currentText()) for combo in self.voltage_ranges]
        trigger_enabled = self.level_trigger.isChecked()
        trigger_level = self.trigger_level.value() if trigger_enabled else 0
        self.board.set_parameters(
            sample_time,
            sample_freq,
            voltages,
            trigger_enabled,
            trigger_level,
            oversampling,
            0,
        )

    def handle_acquisition_done(self, board: Optional[OasisBoard]) -> None:
        self.start_btn.setEnabled(True)
        self.abort_btn.setEnabled(False)
        if board is None:
            self._log("gui", "log.acq_failed")
            return

        self._log("gui", "log.acq_done")
        self.data_loaded = True
        if self.save_h5_cb.isChecked():
            self.save_data_dialog(fmt="h5")
        if self.save_mat_cb.isChecked():
            self.save_data_dialog(fmt="mat")
        if self.show_plot_cb.isChecked():
            self.plot_data_dialog()

    def plot_data_dialog(self) -> None:
        if self.board.OASISData is None or self.board.t is None:
            self._log("gui", "log.no_data_plot")
            return
        dialog = DataPlotDialog(self.board, self)
        dialog.exec()

    def save_data_dialog(self, fmt: Optional[str] = None) -> None:
        if self.board.OASISData is None or self.board.t is None:
            self._log("gui", "log.no_data_save")
            return

        formats = []
        if fmt == "h5" or (fmt is None and self.save_h5_cb.isChecked()):
            formats.append((tr("filter.h5"), "h5"))
        if fmt == "mat" or (fmt is None and self.save_mat_cb.isChecked()):
            formats.append((tr("filter.matlab"), "mat"))
        if not formats:
            formats = [(tr("filter.h5"), "h5"), (tr("filter.matlab"), "mat")]

        for text, ext in formats:
            fname, _ = QFileDialog.getSaveFileName(
                self, tr("msg.save_title", ext=ext.upper()), "", text
            )
            if not fname:
                continue
            try:
                if ext == "h5":
                    self.board.save_data_h5(fname)
                elif ext == "mat":
                    self.board.save_data_mat(fname)
                self._log("gui", "log.saved_as", name=fname)
            except Exception as exc:
                QMessageBox.critical(self, tr("msg.save_error"), str(exc))

    def show_imported_metadata(self, filename: str) -> None:
        extension = os.path.splitext(filename)[1].lower()
        meta_lines = []
        try:
            if extension == ".h5":
                import h5py

                with h5py.File(filename, "r") as handle:
                    meta_lines.append(
                        f"<b>{tr('meta.file')}</b> {os.path.basename(filename)}"
                    )
                    for key, value in handle.attrs.items():
                        meta_lines.append(f"<b>{key}:</b> {value}")
            elif extension == ".mat":
                meta_lines.append(f"<b>{tr('meta.file')}</b> {os.path.basename(filename)}")
                meta_lines.append(tr("meta.mat_note"))
            elif extension == ".oasismeta":
                meta = self.board._parse_oasismeta(filename)
                meta_lines.append(f"<b>{tr('meta.file')}</b> {os.path.basename(filename)}")
                for key, value in meta.items():
                    meta_lines.append(f"<b>{key}:</b> {value}")
            else:
                meta_lines.append(tr("meta.unknown"))
        except Exception as exc:
            meta_lines.append(tr("meta.read_error", exc=exc))

        self._apply_info_text("<br>".join(meta_lines))

    def import_data_file(self, filename: str) -> None:
        try:
            extension = os.path.splitext(filename)[1].lower()
            if extension == ".h5":
                self.board.load_h5(filename)
                self._log(
                    "gui",
                    "log.imported_channels",
                    name=filename,
                    count=self.board.OASISData.shape[0],
                )
            elif extension == ".mat":
                import scipy.io

                mat = scipy.io.loadmat(filename)
                channel_keys = sorted(
                    [key for key in mat.keys() if key.startswith("OASISChannel")],
                    key=lambda item: int(item.replace("OASISChannel", "") or 0),
                )
                if not channel_keys:
                    raise ValueError(tr("log.no_mat_channels"))
                data = np.array([np.asarray(mat[key]).flatten() for key in channel_keys])
                time_values = mat.get("OASISTime", np.arange(data.shape[1]))
                self.board.OASISData = data
                self.board.t = time_values.flatten()
                self.board.reset_channel_labels()
                self._log("gui", "log.imported", name=filename)
            elif extension == ".oasismeta":
                self.board.load_from_files(filename)
                self._log("gui", "log.imported", name=filename)
            else:
                QMessageBox.warning(
                    self, tr("msg.unsupported_title"), tr("msg.unsupported_text")
                )
            self.data_loaded = True
            self.show_imported_metadata(filename)
        except Exception as exc:
            QMessageBox.critical(self, tr("msg.import_error"), str(exc))
            self._log("error", "log.import_failed", exc=exc)

    def _append_log(self, message: str) -> None:
        self.log.append(translate_api_log(message))
        self.log.ensureCursorVisible()
        QApplication.processEvents()

    def _show_busy_dialog(self, message: str) -> QProgressDialog:
        dialog = QProgressDialog(message, None, 0, 0, self)
        dialog.setWindowTitle("OASIS")
        dialog.setWindowModality(Qt.WindowModality.WindowModal)
        dialog.setCancelButton(None)
        dialog.setAutoClose(False)
        dialog.setAutoReset(False)
        dialog.setMinimumDuration(0)
        dialog.show()
        QApplication.processEvents()
        return dialog

    def _run_on_worker(self, message: str, fn, *args, **kwargs):
        busy = self._show_busy_dialog(message)
        worker = BoardCommandThread(fn, args=args, kwargs=kwargs)
        loop = QEventLoop()
        state = {"value": None, "error": None}

        def _on_result(value):
            state["value"] = value
            loop.quit()

        def _on_failed(exc):
            state["error"] = exc
            loop.quit()

        worker.result.connect(_on_result)
        worker.failed.connect(_on_failed)
        worker.start()
        try:
            loop.exec()
        finally:
            worker.wait()
            busy.close()
        if state["error"] is not None:
            raise state["error"]
        return state["value"]

    def close_board(self) -> None:
        try:
            self.board.close()
        except Exception as exc:
            self._log("warn", "log.close_failed", exc=exc)
