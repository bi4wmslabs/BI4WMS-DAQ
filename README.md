# BI4WMS-DAQ

![BI4WMS-DAQ 8Ch-IEPE-DAQ-revB](assets/BI4WMS-DAQ.png)

**8-channel IEPE data acquisition board · ESP32-S3 · custom firmware with Wi-Fi / HTTP / TCP**

[中文](#中文说明) · [English](#english)

---

## 中文说明

BI4WMS-DAQ 是一款基于 ESP32-S3（S3FN8，内置 8 MB Flash）的八通道 IEPE 数据采集器，兼容 OASIS-ERIS 生态。本仓库发布定制固件 `v4.3.2-http`、中英文双语上位机源码、工厂烧录镜像与完整使用文档。

### 相比于官方 4.3.2 的改动

| 功能 | 说明 |
|---|---|
| Wi-Fi 默认开启 | 上电自动广播热点，新 NVS 键 `wifi2` 绕开历史关闭状态 |
| SSID 按设备名区分 | `BI4WMS-DAQ-<设备名>`，密码 `Vibration`，15 dBm |
| Wi-Fi 初始化重写 | 参照 WLED 稳定实践：netif/driver 常驻、关省电、显式 DHCP、启动回读验证 |
| HTTP 文件服务器 | 浏览器访问 `http://192.168.4.1/` 浏览/下载 TF 卡根目录文件，只读 |
| 完整 TCP 命令集 | TCP 复用串口命令处理器，上位机在 Wi-Fi 下与串口功能等价 |
| EVERY 参数精确解析 | `ACQ:SAMPLE:EVERY:` 10 参数格式精确解析，界面设置的时长/量程真正生效 |
| 稳定性加固 | HTTP 任务栈 8 KB→20 KB，修复浏览器访问触发重启 |

### 目录结构

- `firmware/firmware.bin` —— OTA 升级用的编译固件（1,115,248 字节）
- `firmware/source/` —— 固件源码（工程本体，`managed_components` 等 IDF 依赖见源码 zip）
- `firmware/firmware-source.zip` —— 完整固件源码压缩包（含 IDF 托管依赖，可直接编译）
- `host-software/source/` —— 上位机源码（PyQt6，中英文双语，含实物板图）
- `host-software/host-source.zip` —— 上位机源码压缩包
- `factory/` —— 官方工厂烧录工具可直接烧录的镜像包（4 个 bin + 参数）
- `docs/` —— 使用手册（Markdown + Word）、固件功能说明、发布说明、MD5 校验表
- `assets/` —— 板卡实物图

### 快速开始

**已有 OASIS 固件的板子（OTA 升级）**：把 `firmware/firmware.bin` 复制到 exFAT TF 卡根目录，安全弹出，重启自动升级，成功后文件变为 `firmware.applied`。

**空板或救砖（工厂烧录）**：用官方 OASIS Factory Flasher 加载 `factory/` 目录（或 `factory/BI4WMS-DAQ-factory-v4.3.2-http.zip`），按 `flash_args.txt` 的偏移烧录。

**连接设备**：
- USB-C 串口：COM 口，波特率 1000000
- Wi-Fi TCP：连接热点 `BI4WMS-DAQ-<设备名>`，上位机 TCP 模式填 `192.168.4.1:5025`
- 浏览器下载：连接热点后打开 `http://192.168.4.1/`

详见 [docs/BI4WMS-DAQ-使用手册.md](docs/BI4WMS-DAQ-使用手册.md)。

### 关于上位机 exe

编译好的单文件 `OASIS-Control-Panel.exe`（约 100.4 MB）超过 GitHub 单文件 100 MB 上限，未随仓库发布。可用 `host-software/source/` 的源码与 `build_exe.ps1` 自行打包（Python 3.14 + PyQt6 + PyInstaller 6）。

### 许可

原 OASIS 项目硬件为 CC-BY 4.0、软件为 MIT（见源码 LICENSE）。本仓库的定制改动沿用相同许可。

---

## English

BI4WMS-DAQ is an 8-channel IEPE data acquisition board built on ESP32-S3 (S3FN8, 8 MB internal Flash), compatible with the OASIS-ERIS ecosystem. This repository releases the custom `v4.3.2-http` firmware, bilingual (CN/EN) host software source, factory flashing image and full documentation.

### What changed vs. official 4.3.2

- Wi-Fi on by default with a fresh NVS key (`wifi2`), SSID `BI4WMS-DAQ-<device name>` (password `Vibration`, 15 dBm)
- Wi-Fi init rewritten after WLED's stable approach (persistent netif/driver, power save off, explicit DHCP, startup verification)
- HTTP file server at `http://192.168.4.1/` for browsing/downloading TF-card files (read-only)
- Full TCP command set — TCP reuses the serial command handler, so the host works identically over Wi-Fi and USB
- Exact parsing of `ACQ:SAMPLE:EVERY:` 10-argument acquisition format
- HTTP task stack 8 KB→20 KB, fixing the browser-visit reboot

### Layout

- `firmware/firmware.bin` — OTA firmware (1,115,248 bytes)
- `firmware/source/` — firmware project source
- `firmware/firmware-source.zip` — complete firmware source incl. IDF managed components
- `host-software/source/` — PyQt6 host software source (CN/EN, with the real board photo)
- `factory/` — official factory-flasher image (4 binaries + params)
- `docs/` — user manual (Markdown + Word), firmware notes, release notes, MD5 checksums
- `assets/` — board photo

### Quick start

- **OTA upgrade**: copy `firmware/firmware.bin` to the root of an exFAT TF card, eject safely, reboot.
- **Blank board / recovery**: load `factory/` in the official OASIS Factory Flasher.
- **Connect**: USB-C serial at 1000000 baud, or Wi-Fi TCP to `192.168.4.1:5025`, or browser at `http://192.168.4.1/`.

See [docs/BI4WMS-DAQ-使用手册.md](docs/BI4WMS-DAQ-使用手册.md) for details.

### Note on the host exe

The prebuilt `OASIS-Control-Panel.exe` (~100.4 MB) exceeds GitHub's 100 MB per-file limit and is not included. Build it from `host-software/source/` with `build_exe.ps1` (Python 3.14 + PyQt6 + PyInstaller 6).

### License

Original OASIS project: hardware CC-BY 4.0, software MIT. Custom modifications follow the same licenses.
