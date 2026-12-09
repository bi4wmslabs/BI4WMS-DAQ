"""界面语言支持：简体中文 / English。

设计要点
--------
* 全部界面文案集中在 ``_T`` 词典里，键名按模块分组（app./tab./cfg./msg./log.）。
* :func:`tr` 按当前语言取词，支持 ``str.format`` 占位符。
* :data:`BUS` 发出 ``language_changed`` 信号，各窗口的 ``retranslate`` 槽负责
  就地刷新文本，因此切换语言**不需要重启程序**。
* :func:`translate_api_log` 把 oasis_api / 固件回传的英文日志译成中文，避免
  日志面板中英混杂（切换回英文时原样透传）。
"""

from __future__ import annotations

import re

from PyQt6.QtCore import QLibraryInfo, QObject, QSettings, QTranslator, pyqtSignal
from PyQt6.QtGui import QFont, QFontDatabase

ZH = "zh"
EN = "en"
DEFAULT_LANG = ZH

# --------------------------------------------------------------------------
# 文案词典：key -> (中文, English)
# --------------------------------------------------------------------------
_T = {
    # ---------------- 主窗口 ----------------
    "app.title": ("OASIS 采集控制台 - BI4WMS工作室", "OASIS Control Panel - BI4WMS LABS"),
    "app.ready": ("就绪", "Ready"),
    "app.no_ports": ("未找到串口", "No ports found"),
    "menu.about": ("关于(&A)", "&About"),
    "action.about": ("关于 OASIS…", "About OASIS…"),
    "mode.serial": ("串口", "Serial"),
    "mode.tcp": ("TCP", "TCP"),
    "label.serial_port": ("串口:", "Serial Port:"),
    "label.tcp_ip": ("或 TCP 地址:", "or TCP IP:"),
    "label.tcp_port": ("端口:", "Port:"),
    "btn.refresh": ("刷新", "Refresh"),
    "btn.connect": ("连接", "Connect"),
    "btn.import_file": ("导入数据文件", "Import Data File"),
    "btn.merge_h5": ("合并 H5 文件", "Merge H5 Files"),
    "dlg.import_title": ("导入数据文件", "Import Data File"),
    "filter.oasis_data": (
        "OASIS 数据 (*.h5 *.mat *.OASISmeta)",
        "OASIS Data (*.h5 *.mat *.OASISmeta)",
    ),
    "dlg.merge_open": ("选择要合并的 H5 文件", "Select H5 Files to Merge"),
    "dlg.merge_save": ("保存合并后的 H5 文件", "Save Merged H5 File"),
    "filter.h5": ("HDF5 文件 (*.h5)", "HDF5 Files (*.h5)"),
    "filter.matlab": ("MATLAB 文件 (*.mat)", "MATLAB File (*.mat)"),
    "tab.imported": ("导入: {name}", "Imported: {name}"),
    "tab.merged": ("已合并: {name}", "Merged: {name}"),

    # ---------------- 语言切换 ----------------
    "lang.button": ("中文 / EN", "中文 / EN"),
    "lang.tooltip.zh": ("当前：中文（点击切换到 English）", "Current: 中文 (click for English)"),
    "lang.tooltip.en": ("当前：English（点击切换到中文）", "Current: English (click for 中文)"),

    # ---------------- 提示框 ----------------
    "msg.serial_ports_title": ("串口", "Serial ports"),
    "msg.serial_ports_error": ("读取串口列表失败: {exc}", "Error retrieving serial ports: {exc}"),
    "msg.no_port_title": ("未选择串口", "No port"),
    "msg.no_port_text": ("请选择一个有效的串口。", "Please select a valid COM port."),
    "msg.no_ip_title": ("未填写地址", "No IP"),
    "msg.no_ip_text": ("请输入有效的 IP 地址。", "Please enter a valid IP address."),
    "msg.merge_title": ("合并 H5", "Merge H5"),
    "msg.merge_need_two": ("请至少选择两个 H5 文件。", "Please select at least two H5 files."),
    "msg.merge_done": (
        "已将 {files} 个文件合并为 {channels} 个通道。",
        "Merged {files} files into {channels} channels.",
    ),
    "msg.merge_error_title": ("H5 合并失败", "Merge H5 Error"),
    "dlg.about_title": ("关于 OASIS", "About OASIS"),
    "about.body": (
        "<b>OASIS 采集控制台</b><br>"
        "<b>&BI4WMS工作室</b><br>"
        "面向 IEPE 传感器的开放式采集系统<br><br>"
        "https://gitlab.com/oasis-acquisition",
        "<b>OASIS Control Panel</b><br>"
        "<b>Modified by BI4WMS LABS</b><br>"
        "Open Acquisition System for IEPE Sensors<br><br>"
        "https://gitlab.com/oasis-acquisition",
    ),

    # ---------------- 设备信息区 ----------------
    "info.selected_device": ("已连接设备信息", "Selected Device Information"),
    "info.imported_data": ("导入的数据信息", "Imported Data Info"),
    "info.arch": ("板卡架构:", "Board Architecture:"),
    "info.name": ("设备名称:", "Board Name:"),
    "info.hw": ("硬件版本:", "Hardware Version:"),
    "info.fw": ("固件版本:", "Firmware Version:"),
    "info.adc": ("已装 ADC:", "Installed ADC:"),
    "info.features": ("硬件特性:", "Hardware Features:"),
    "feat.teds": ("TEDS 读取", "TEDS Readout"),
    "feat.wss": ("无线采样同步", "Wireless Sample Synchronization"),
    "adc.text": ("AD7606C-{bits}（{bits} 位分辨率）", "AD7606C-{bits} ({bits} Bit resolution)"),
    "info.not_connected": ("未连接。", "Not connected."),
    "info.no_device_file": ("无设备。数据来自导入文件。", "No device. Data imported from file."),
    "label.device_control": ("设备控制:", "Device Control:"),
    "btn.set_device_info": ("设置设备信息", "Set Device Info"),
    "btn.mute": ("静音蜂鸣器", "Mute Buzzer"),
    "btn.unmute": ("取消静音", "Unmute Buzzer"),
    "btn.disable_wifi": ("关闭 WiFi", "Disable WiFi"),
    "btn.enable_wifi": ("开启 WiFi", "Enable WiFi"),
    "btn.identify": ("闪烁定位", "Identify Board"),

    # ---------------- 采集配置区 ----------------
    "cfg.group": ("采集配置", "Acquisition Configuration"),
    "cfg.set_all": ("批量设置:", "Set for all:"),
    "cfg.set_all_btn": ("应用到全部", "Set for all"),
    "cfg.voltage_range": ("量程 (V)", "Voltage Range in Volts"),
    "cfg.sample_time": ("采样时长 (s):", "Sample Time (s):"),
    "cfg.sample_freq": ("采样率 (Hz):", "Sample Frequency (Hz):"),
    "cfg.oversampling": ("过采样:", "Oversampling:"),
    "cfg.level_trigger": ("启用电平触发", "Enable Level Trigger"),
    "btn.save_defaults": ("保存为设备默认参数", "Save as Device Defaults"),

    # ---------------- 数据操作区 ----------------
    "chk.show_plot": ("显示波形", "Show Data Plot"),
    "chk.save_h5": ("保存为 .h5", "Save as .h5"),
    "chk.save_mat": ("保存为 .mat", "Save as .mat"),
    "btn.show_data": ("查看数据", "Show Data"),
    "btn.save_data": ("保存数据", "Save Data"),
    "btn.start": ("开始采集", "Start Data Acquisition"),
    "btn.abort": ("中止", "Abort"),

    # ---------------- TCP 实时波形 ----------------
    "live.group": ("实时波形 (TCP)", "Live Waveform (TCP)"),

    # ---------------- 忙等提示 ----------------
    "busy.connecting": ("正在连接设备…", "Connecting to device..."),
    "busy.reading_info": ("正在读取设备信息…", "Reading device info..."),
    "busy.reading_defaults": ("正在读取设备默认参数…", "Reading device default parameters..."),
    "busy.reading_current": ("正在读取当前设备信息…", "Reading current device info..."),
    "busy.reading_updated": ("正在读取更新后的设备信息…", "Reading updated device info..."),
    "busy.writing_info": ("正在写入设备信息…", "Writing device info to board..."),
    "busy.muting": ("正在静音蜂鸣器…", "Muting buzzer..."),
    "busy.unmuting": ("正在取消静音…", "Unmuting buzzer..."),
    "busy.disabling_wifi": ("正在关闭 WiFi…", "Disabling WiFi..."),
    "busy.enabling_wifi": ("正在开启 WiFi…", "Enabling WiFi..."),
    "busy.identifying": ("正在闪烁定位板卡…", "Identifying board..."),

    # ---------------- 设备信息对话框 ----------------
    "dlg.set_device_info": ("设置设备信息", "Set Device Info"),
    "field.arch": ("架构:", "Architecture:"),
    "field.hw_major": ("硬件主版本:", "Hardware major:"),
    "field.hw_minor": ("硬件次版本:", "Hardware minor:"),
    "field.adc_bits": ("ADC 位数:", "ADC bits:"),
    "field.teds": ("已装 TEDS:", "TEDS installed:"),
    "field.wss": ("已装 WSS:", "WSS installed:"),
    "field.device_name": ("设备名称:", "Device name:"),

    # ---------------- 各对话框标题 ----------------
    "msg.device_saved_title": ("设备信息已保存", "Device Info Saved"),
    "msg.device_saved_text": ("设备信息已更新。", "Device information updated."),
    "msg.device_error_title": ("设备信息写入失败", "Device Info Error"),
    "msg.save_defaults_title": ("默认参数已保存", "Defaults Saved"),
    "msg.save_defaults_text": ("参数已保存为设备默认值。", "Parameters stored as device defaults."),
    "msg.save_defaults_error": ("保存默认参数失败", "Save Defaults Error"),
    "msg.identify_error": ("闪烁定位失败", "Identify Error"),
    "msg.mute_error": ("静音蜂鸣器失败", "Mute Error"),
    "msg.unmute_error": ("取消静音失败", "Unmute Error"),
    "msg.disable_wifi_error": ("关闭 WiFi 失败", "Disable WiFi Error"),
    "msg.enable_wifi_error": ("开启 WiFi 失败", "Enable WiFi Error"),
    "msg.save_error": ("保存失败", "Save Error"),
    "msg.save_title": ("保存 {ext} 文件", "Save {ext} File"),
    "msg.import_error": ("导入失败", "Import Error"),
    "msg.unsupported_title": ("不支持的文件", "Unsupported"),
    "msg.unsupported_text": ("不支持的文件格式。", "Unsupported file format."),

    # ---------------- 日志文本 ----------------
    "tag.gui": ("界面", "GUI"),
    "tag.warn": ("警告", "WARN"),
    "tag.error": ("错误", "ERROR"),
    "tag.progress": ("进度", "PROGRESS"),
    "log.connecting": ("正在连接设备并读取信息…", "Connecting to device and reading info..."),
    "log.connected": ("已连接并读取到设备信息。", "Connected and fetched device info."),
    "log.connected_failed": ("连接设备失败: {exc}", "Failed to connect: {exc}"),
    "log.reading_current": ("正在读取当前设备信息…", "Reading current device info..."),
    "log.defaults_read_failed": (
        "无法读取设备默认参数: {exc}", "Could not read device default parameters: {exc}"
    ),
    "log.defaults_loaded": ("已载入设备中保存的默认参数。", "Loaded default parameters stored on device."),
    "log.freq_not_selectable": (
        "采样率 {value} Hz 不在可选项内，已改用 {nearest} Hz。",
        "Sample frequency {value} Hz is not selectable; using {nearest} Hz.",
    ),
    "log.prefill_failed": ("无法预填设备信息: {exc}", "Could not prefill device info: {exc}"),
    "log.writing_info": ("正在把设备信息写入板卡…", "Writing device info to board..."),
    "log.device_updated": ("设备信息已更新。", "Device information updated."),
    "log.device_write_failed": ("设置设备信息失败: {exc}", "Failed to set device info: {exc}"),
    "log.buzzer_muted": ("蜂鸣器已静音。", "Buzzer muted."),
    "log.buzzer_unmuted": ("蜂鸣器已取消静音。", "Buzzer unmuted."),
    "log.mute_failed": ("静音蜂鸣器失败: {exc}", "Failed to mute buzzer: {exc}"),
    "log.unmute_failed": ("取消静音失败: {exc}", "Failed to unmute buzzer: {exc}"),
    "log.wifi_disabled": ("WiFi 已关闭。", "WiFi disabled."),
    "log.wifi_enabled": ("WiFi 已开启。", "WiFi enabled."),
    "log.disable_wifi_failed": ("关闭 WiFi 失败: {exc}", "Failed to disable WiFi: {exc}"),
    "log.enable_wifi_failed": ("开启 WiFi 失败: {exc}", "Failed to enable WiFi: {exc}"),
    "log.identify_sent": ("已发送板卡闪烁定位指令。", "Board identification triggered."),
    "log.identify_failed": ("闪烁定位失败: {exc}", "Failed to identify board: {exc}"),
    "log.multi_skip_tcp": (
        "跳过板卡 {ip}:{port}：多板文件回传需要 USB (MSC) 连接。",
        "Skipping board tab {ip}:{port}: multi-board file retrieval requires a USB (MSC) connection.",
    ),
    "log.multi_primary": (
        "多板采集：本板为主板，同时回传 {count} 块副板的数据：{ports}。",
        "Multi-board acquisition: this board is the primary; also retrieving {count} "
        "additional board(s): {ports}.",
    ),
    "log.sample_filename": ("采样文件名: {name}", "Sample filename: {name}"),
    "log.progress": ("{value}%", "{value}%"),
    "log.defaults_saved": ("参数已写入设备默认值。", "Saved parameters to device defaults."),
    "log.defaults_save_failed": ("保存默认参数失败: {exc}", "Failed to save defaults: {exc}"),
    "log.acq_starting": ("开始采集…", "Starting acquisition..."),
    "log.acq_failed": ("采集失败。", "Acquisition failed."),
    "log.acq_done": ("采集完成。", "Acquisition done."),
    "log.no_data_plot": ("没有可绘制的数据。", "No data to plot."),
    "log.no_data_save": ("没有可保存的数据。", "No data to save."),
    "log.saved_as": ("数据已保存为 {name}", "Saved data as {name}"),
    "log.imported_channels": ("已导入 {name}（{count} 个通道）", "Imported {name} ({count} channels)"),
    "log.imported": ("已导入 {name}", "Imported {name}"),
    "log.import_failed": ("导入失败: {exc}", "Import failed: {exc}"),
    "log.close_failed": ("关闭板卡时出错: {exc}", "Error closing board: {exc}"),
    "log.pulling": (
        "正在通过 MSC 从 {count} 块副板取回采样文件…",
        "Pulling sample files from {count} additional board(s) via MSC...",
    ),
    "log.merged": (
        "{boards} 块板卡已合并为 {channels} 个通道（{samples} 个样本）。",
        "Merged {boards} boards into {channels} channels ({samples} samples).",
    ),
    "log.merge_failed": ("多板回传/合并失败: {exc}", "Multi-board pull/merge failed: {exc}"),
    "log.primary_only": ("仅使用主板数据继续。", "Continuing with primary board data only."),
    "log.no_mat_channels": ("MAT 文件中未找到 OASISChannel 数据。", "No OASISChannel entries found in MAT file."),
    "meta.file": ("文件:", "File:"),
    "meta.mat_note": (
        "MATLAB .mat 文件不含详细元数据，只有时间轴和通道数据。",
        "MATLAB .mat files do not contain rich meta info. Only time and channels.",
    ),
    "meta.unknown": ("未知文件类型。", "Unknown file type."),
    "meta.read_error": ("读取元数据出错: {exc}", "Error reading meta: {exc}"),

    # ---------------- 标签页 / 绘图 ----------------
    "tab.offline": ("离线", "offline"),
    "tab.oasis_mode": ("OASIS（{mode}）", "OASIS ({mode})"),
    "plot.title": ("OASIS 数据波形", "OASIS Data Plot"),
    "plot.axis_y": ("{label} U/V", "{label} U/V"),
    "plot.axis_x": ("时间 t/s", "Time t/s"),

    # ---------------- 异常信息 ----------------
    "err.no_file_collected": ("未取回任何文件。", "No file collected."),
    "err.parallel_pull": ("并行回传失败: {detail}", "Parallel pull failed: {detail}"),
    "err.no_merge_data": (
        "主板没有可合并的采集数据。",
        "Primary board has no acquisition data to merge.",
    ),
}


# --------------------------------------------------------------------------
# 语言状态与信号总线
# --------------------------------------------------------------------------
class _LanguageBus(QObject):
    """语言切换广播：各窗口连接 ``language_changed`` 后自行刷新文本。"""

    language_changed = pyqtSignal(str)


BUS = _LanguageBus()

_lang = DEFAULT_LANG
_qt_translator = None
_default_font = None


def current_language() -> str:
    return _lang


def is_chinese() -> bool:
    return _lang == ZH


def tr(key: str, **kwargs) -> str:
    """按当前语言返回 ``key`` 对应的文案；缺失的键原样返回，便于排查。"""
    pair = _T.get(key)
    if pair is None:
        return key
    text = pair[0] if _lang == ZH else pair[1]
    if kwargs:
        try:
            return text.format(**kwargs)
        except (KeyError, IndexError):
            return text
    return text


# --------------------------------------------------------------------------
# oasis_api / 固件回传日志的中文映射
# --------------------------------------------------------------------------
_LOG_RULES = [
    (re.compile(r"^\[OASIS\] Sample stored on SD as (.+)$"), r"[OASIS] 样本已存至 SD：\1"),
    (re.compile(r"^\[OASIS\] Sampling finished\.$"), "[OASIS] 采样完成。"),
    (re.compile(r"^\[OASIS\] Sampling\.\.\.$"), "[OASIS] 正在采样…"),
    (re.compile(r"^OASIS: Sampling\.\.\.$"), "OASIS：正在采样…"),
    (re.compile(r"^\[OASIS\] TRIGGERED$"), "[OASIS] 已触发"),
    (re.compile(r"^\[OASIS\] OK$"), "[OASIS] 正常"),
    (re.compile(r"^\[OASIS\] (.+)$"), r"[OASIS] \1"),
    (re.compile(r"^\[VERBOSE\] RECV: (.+)$"), r"[详细] 接收: \1"),
    (re.compile(r"^Sent: (.+)$"), r"发送: \1"),
    (re.compile(r"^Recv: (.+)$"), r"接收: \1"),
    (re.compile(r"^DEVICE ERROR: (.+)$"), r"设备错误: \1"),
    (re.compile(r"^Collected (.+) from (.+) via MSC$"), r"已通过 MSC 从 \2 取回 \1"),
    (re.compile(r"^Meta parsed: (.+)$"), r"已解析元数据: \1"),
    (
        re.compile(r"^\[OASIS-TUI\]: Decoded (\d+) samples from SD card raw data\.$"),
        r"[OASIS-TUI]: 已从 SD 原始数据解码 \1 个样本。",
    ),
    (re.compile(r"^Data Acquisition finished\.$"), "数据采集完成。"),
    (re.compile(r"^Sampling finished\.$"), "采样完成。"),
    (re.compile(r"^Sampling aborted$"), "采样已中止"),
    (re.compile(r"^Aborted by device\.$"), "设备已中止采集。"),
    (re.compile(r"^Aborted$"), "已中止"),
    (re.compile(r"^Timed out waiting for acquisition completion\.$"), "等待采集完成超时。"),
    (re.compile(r"^Live stream aborted\.$"), "实时流已中止。"),
    (re.compile(r"^Live stream finished\.$"), "实时流已结束。"),
    (re.compile(r"^FATAL ERROR$"), "致命错误"),
]


def translate_api_log(text: str) -> str:
    """把底层库/固件产生的英文日志译成中文；已是中文或无法匹配时原样返回。"""
    if _lang != ZH or not text:
        return text
    for pattern, repl in _LOG_RULES:
        if pattern.match(text):
            return pattern.sub(repl, text)
    return text


# --------------------------------------------------------------------------
# Qt 自带控件文本（确定/取消等）与字体
# --------------------------------------------------------------------------
def _pick_cjk_font() -> str:
    available = set(QFontDatabase.families())
    for name in ("Microsoft YaHei UI", "Microsoft YaHei", "SimHei", "Noto Sans CJK SC"):
        if name in available:
            return name
    return ""


def _apply_translator(app) -> None:
    """装载/卸载 Qt 官方中文翻译（标准按钮、文件对话框等）。"""
    global _qt_translator
    if app is None:
        return
    if _qt_translator is not None:
        app.removeTranslator(_qt_translator)
        _qt_translator = None
    if _lang != ZH:
        return
    translator = QTranslator()
    path = QLibraryInfo.path(QLibraryInfo.LibraryPath.TranslationsPath)
    if translator.load("qtbase_zh_CN", path):
        app.installTranslator(translator)
        _qt_translator = translator


def _apply_font(app) -> None:
    global _default_font
    if app is None:
        return
    if _default_font is None:
        _default_font = app.font()
    if _lang != ZH:
        app.setFont(_default_font)
        return
    family = _pick_cjk_font()
    if not family:
        return
    font = QFont(family)
    if _default_font.pointSize() > 0:
        font.setPointSize(_default_font.pointSize())
    app.setFont(font)


def _persist(lang: str) -> None:
    try:
        QSettings("OASIS", "OASIS-Control-Panel").setValue("ui/language", lang)
    except Exception:
        pass


def init_language(app=None) -> str:
    """启动时调用：读取上次选择并应用翻译器与字体。"""
    global _lang
    try:
        saved = QSettings("OASIS", "OASIS-Control-Panel").value("ui/language", DEFAULT_LANG)
        _lang = ZH if str(saved).lower().startswith("z") else EN
    except Exception:
        _lang = DEFAULT_LANG
    _apply_translator(app)
    _apply_font(app)
    return _lang


def set_language(lang: str, app=None, persist: bool = True) -> None:
    """切换语言：刷新 Qt 翻译/字体 → 持久化 → 广播信号。"""
    global _lang
    lang = ZH if str(lang).lower().startswith("z") else EN
    if lang == _lang:
        return
    _lang = lang
    if app is None:
        try:
            from PyQt6.QtWidgets import QApplication

            app = QApplication.instance()
        except Exception:
            app = None
    _apply_translator(app)
    _apply_font(app)
    if persist:
        _persist(lang)
    BUS.language_changed.emit(lang)


def toggle_language(app=None) -> None:
    set_language(EN if _lang == ZH else ZH, app=app)


__all__ = [
    "EN",
    "ZH",
    "BUS",
    "current_language",
    "init_language",
    "is_chinese",
    "set_language",
    "toggle_language",
    "tr",
    "translate_api_log",
]
