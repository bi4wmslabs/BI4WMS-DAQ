# BI4WMS-DAQ 交付包说明

八通道 IEPE 数据采集器（基于 OASIS-ERIS 定制固件）发布交付物。

固件版本：`v4.3.2-http`（基于官方 4.3.2，ESP-IDF 6.0.1 / ESP32-S3）
定制功能：WiFi 热点默认开启、SSID `BI4WMS-DAQ-<设备名>`、HTTP 文件服务器、TCP 完整命令集、WiFi AP 稳定性加固。

---

## 一、交付目录结构

```
交付/
├── README-发布说明.md              ← 本文件
├── MD5校验表.md                    ← 各交付物 MD5
│
├── firmware.bin                    ← OTA 升级用固件（TF 卡根目录）
├── BI4WMS-DAQ-工厂烧录包/          ← 空板首次烧录 / 救砖（文件夹版）
│   ├── bootloader.bin
│   ├── partition-table.bin
│   ├── ota_data_initial.bin
│   ├── firmware.bin
│   ├── oasis-flasher-args_v4.3.2-http.json
│   └── flash_args.txt
├── BI4WMS-DAQ-工厂烧录包-v4.3.2-http.zip  ← 同上，zip 版（直接导入工厂工具）
│
├── OASIS-Control-Panel.exe         ← 上位机可执行程序（单文件，含双语+新板图）
├── 上位机源代码/                    ← 上位机源码（可自行构建）
├── 上位机源代码.zip
├── 固件源代码/                      ← 固件源码（可离线编译）
├── 固件源代码.zip
│
├── BI4WMS-DAQ-使用手册.docx         ← 产品与上位机使用手册（Word）
├── BI4WMS-DAQ-使用手册.md           ← 同上（Markdown）
└── 固件功能说明.md                  ← 固件改动与功能说明（HTTP_README）
```

## 二、两种烧录方式（务必区分）

### 1. 空板首次烧录 / 救砖 → 用工厂烧录包

官方工厂工具 `OASIS Factory Flasher.exe` 会按描述文件把 4 个镜像写到对应地址：

| 镜像 | 地址 |
|---|---|
| bootloader.bin | 0x0 |
| partition-table.bin | 0x8000 |
| ota_data_initial.bin | 0xf000 |
| firmware.bin | 0x20000 |

操作：
1. 板子进入 ROM 下载模式（按住 BOOT → 点 RESET → 松开 BOOT）
2. 打开工厂工具，Bundle 选择 `BI4WMS-DAQ-工厂烧录包-v4.3.2-http.zip`（或解压后的文件夹）
3. 选串口 → Flash Board
4. 完成后按一次 RESET

> 也可用 esptool 命令行，参数见包内 `flash_args.txt`。
> **注意：首次烧录不能只用 `firmware.bin`，必须用完整烧录包。**

### 2. 已在运行 OASIS 固件的板子升级 → 用 firmware.bin

1. 把 `firmware.bin` 拷到 TF 卡根目录（TF 卡须为 **exFAT** 格式）
2. 安全弹出 U 盘（USB MSC 卷），板子自动写入备用分区并重启
3. 升级后日志中固件版本带 `dirty` / `-http` 后缀，表示已是定制固件

## 三、连接与使用

- **WiFi**：热点 `BI4WMS-DAQ-<设备名>`，密码 `Vibration`，默认开机开启
- **HTTP 文件下载**：连上热点后浏览器打开 `http://192.168.4.1/` 浏览并下载 TF 卡文件
- **上位机**：运行 `OASIS-Control-Panel.exe`，可选串口（USB CDC，1000000 baud）或 TCP（`192.168.4.1:5025`）
- 完整操作流程见 `BI4WMS-DAQ-使用手册.docx`

## 四、源码构建

### 上位机（`上位机源代码/`）

```powershell
pip install pyqt6 pyqtgraph numpy h5py pyserial oasis-api pyinstaller pillow
powershell -ExecutionPolicy Bypass -File .\build_exe.ps1
```

源码已包含中英文双语（状态栏 `中文/EN` 一键切换）与 BI4WMS-DAQ 板卡照片。
产物在 `gui_build/dist_onefile/OASIS-Control-Panel.exe`。

### 固件（`固件源代码/`）

需先安装 ESP-IDF v6.0.1 与 esp32s3 工具链，然后：

```powershell
# 方式一：设置环境变量后运行
$env:IDF_PATH="你的\esp-idf-v6.0.1"
$env:IDF_PYTHON_ENV_PATH="你的\python_env"
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

源码含 `managed_components`，可离线编译。产物 `build/firmware.bin`。

## 五、版本与校验

各文件 MD5 见 `MD5校验表.md`。烧录前建议校验，确保交付物完整。
