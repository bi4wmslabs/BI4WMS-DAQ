# 8Ch IEPE DAQ 固件：新增 HTTP 文件服务器

本目录是官方 `oasis-firmware_source_code` 的完整副本，**官方原始功能全部保留**，仅增量加入一个只读 HTTP 文件服务器，用于通过 WiFi 在浏览器里浏览 exFAT TF 卡并用鼠标下载采集文件。同时修改了 WiFi 热点名和默认状态：
- **SSID**：`BI4WMS-DAQ-<设备名>`（前缀固定，按设备名区分多块板；设备名超 21 字符会截断以适配 32 字节上限）
- **密码**：仍为 `Vibration`
- **默认状态**：每次开机自动开启 WiFi AP，无需先发命令（历史板子也能生效）

## 改了什么（相对官方源码）

改动集中在 4 处，官方原件未动：

1. 新增 `main/app/oasis_http.ipp` —— HTTP 文件服务器实现（TCP 80，目录列表 + 文件下载）。
2. `main/main.cpp` —— 新增 `#include "app/oasis_http.ipp"`；`DeviceInfo` 的 `wifi_enabled` 默认值改为 `true`。
3. `main/app/oasis_wifi.ipp` —— WiFi AP 部分按 ESP-IDF / WLED 的稳定实践重写（详见下节）；`StartWiFiAp()` 成功后调用 `StartHttpServerTask()`；`StopWiFiAp()` 中调用 `StopHttpServer()`。
4. `main/app/oasis_config.ipp` —— `RebuildApSsid()` 改为输出 `BI4WMS-DAQ-<设备名>`；WiFi 偏好 NVS 键由 `wifi` 换成 `wifi2`（避开旧固件写入的 `wifi=0`，保证升级后默认开；`NET:WIFI OFF` 仍可持久关闭）。

固件版本 tag 为 `v4.3.2-http`，便于升级后在日志中识别。原有的 TFTP 功能已完全移除（不再有 UDP 69 服务）。

## WiFi AP 稳定性重写（v4.3.2-http 本次更新）

针对"官方固件日志显示 `WiFi AP started`，但电脑偶尔/几乎搜不到热点"的问题，把 `oasis_wifi.ipp` 的 AP 初始化按 ESP-IDF 官方 SoftAP 示例与 WLED 的做法重写。官方原版依赖驱动默认状态，而这些默认状态在工厂烧录/多次 OTA 后可能失效——`esp_wifi_start()` 返回成功并不代表 beacon 真的在发射。本次显式化了 6 项关键设置：

1. **保留 netif 与 driver**——不再反复 `esp_wifi_init()` / `esp_wifi_deinit()`，避免 netif 绑定残留；开关 WiFi 只调用 `esp_wifi_stop()` / `esp_wifi_start()`。
2. **显式启动 DHCP server**——保存 netif 句柄并调用 `esp_netif_dhcps_start()`。
3. **关闭 WiFi 省电**——`esp_wifi_set_ps(WIFI_PS_NONE)`，AP 持续发 beacon。
4. **设定中等发射功率**——`esp_wifi_set_max_tx_power(60)`（15 dBm），避免继承 NVS 里可能残留的低功率值，同时不使用最大功率（21 dBm）以降低 S3FN8 的发射电流峰值。
5. **强制完整 RF 校准**——`cfg.nvs_enable = 0`，忽略工厂烧录/多次 OTA 后可能损坏的 NVS PHY 校准数据。
6. **启动后回读验证**——日志新增 `WiFi AP verify`、`WiFi AP MAC`、`WiFi TX power` 三行，直接显示驱动实际生效的 SSID/信道/鉴权、MAC 与功率，方便判断是否真正上线。

**验证方法**：烧录后看 USB CDC 启动日志，确认出现 `WiFi AP started` 且带有上述三行 verify 信息；若仍搜不到热点，把这三行内容记录下来——它们能直接区分是"配置没生效"还是"射频没发射"。可先用手机（灵敏度高于电脑网卡）在 30 cm 内搜索确认。

## HTTP 服务稳定性加固（浏览器访问触发重启的修复）

症状：热点正常、可连接、ping 正常，但浏览器一打开 `http://192.168.4.1/` 设备立即重启。原因是 HTTP 任务栈溢出（CANARY 检测触发 panic reboot）——原实现 8 KB 栈上同时放 2 KB 请求缓冲 + 4 KB 发送缓冲，叠加 newlib 浮点 `snprintf`（约 2 KB 栈帧）与 `std::string` 拼接。加固内容：

1. **HTTP 任务栈 8 KB → 20 KB**。
2. **大缓冲移出栈**：请求缓冲（2 KB）与发送缓冲（4 KB）改为静态区（单任务串行处理，安全）。
3. **去掉浮点格式化**：文件大小显示改为纯整数运算，输出不变。
4. **修复 `snprintf` 返回值越界**：头部的 `header+n` 指针运算前先 clamp。
5. **新增诊断日志**：`HTTP request:` / `HTTP: build index` / `HTTP: index built` / `HTTP: index sent` / `HTTP: streaming`，烧录后可精确判断崩溃停在哪一步。

## TCP 命令集补齐（WiFi 上位机等价于串口）

官方 TCP server 只硬编码 3 条命令（`*IDN?` / `CONF:SPARAM?` / `ACQ:SAMPLE?`），导致 WiFi 连接后看不到设备信息、改不了参数、控制命令全部 `ERR: Unknown command`。本次改造：

1. **TCP 复用完整串口命令处理器**——非采集命令全部转给 `HandleSerialCommand()`，`OASIS.Info` / `OASIS.RawInfo` / `OASIS.SetDeviceInfo` / `OASIS.SetSamplingParams` / `OASIS.SetVoltageRange` / `OASIS.SetOversampling` / `OASIS.Mute` / `OASIS.Identify` / `OASIS.Reboot` / `SYST:*` / `NET:WIFI*` / `CONF:*` / SCPI 帧协议全部可用，与 USB CDC 完全一致。
2. **输出重定向**——新增全局 `g_tcp_active_client_fd`，`SerialWriteRaw()` 在处理 TCP 命令期间把响应同步镜像回 socket（同时仍写 USB CDC 便于本地调试）。上位机收到的文本与串口一致。
3. **采集直接回传**——`ACQ:SAMPLE?` 及新版变体 `ACQ:SAMPLE:EVERY:` / `ACQ:SAMPLE:` 都走 SCPI binary block（`#<位数><长度><数据>`）直接回传，数据即 `.OASISraw` 原始字节（每样本 18 字节），上位机 `decode_raw_data()` 解码后存 `.h5`/`.mat`，再用 `oasis2wav.py` 转 wav。
4. **新版 EVERY 参数精确解析**——新版 GUI 发的 `ACQ:SAMPLE:EVERY:<点数>,<采样率>,<8通道量程ID>`（10 参数）现在被精确解析：采样点数÷采样率换算成时长，8 个量程 ID 归一化后直接生效，**不再降级用存储参数**。例如 `EVERY:10000,1000,1,1,1,1,1,1,1,1` = 采集 10 秒、1000 Hz、8 通道全部 2.5 V 量程。仅当参数格式完全无法识别时才回退到存储值；CDC 日志打印 `TCP: params t=... f=... ranges=[...]`，可直接核对上位机设置是否生效。

**验证方法**：GUI 选 TCP 连 `192.168.4.1:5025`，应能看到设备信息、改参数、点采集成功；CDC 日志会显示每条命令的镜像输出，以及采集时解析出的实际采样参数。

## HTTP 功能说明

| 项目 | 说明 |
|---|---|
| 访问方式 | 手机/PC 浏览器打开 `http://192.168.4.1/` |
| 首页 | 自动列出 TF 卡**根目录**的所有文件（文件名、大小） |
| 下载 | 点文件名或“下载”，浏览器直接保存到本机下载目录 |
| 支持操作 | 仅 GET / HEAD（只读），不支持上传、删除、改文件 |
| 文件范围 | 仅 TF 卡根目录；URL 解码后做文件名白名单校验，禁止 `..`、绝对路径、目录穿越 |
| 传输 | HTTP/1.1，流式发送 4KB 分块，带 Content-Length 与断点续传所需的标准头；连接用完即关 |
| 并发 | 单连接串行处理，与 TCP 5025 SCPI 服务并行运行 |
| 与采集互斥 | 列目录/下载期间持有存储锁，**不能同时进行采集写卡**；结束自动释放 |
| SD 卡访问 | 复用官方 `EnsureStorageMountedToApp()` / `g_storage_mutex`，与 USB MSC 交接逻辑一致 |
| 编码 | 文件名 UTF-8，页面与下载链接均做 URL 编码，中文文件名可用 |

## 编译环境

- ESP-IDF **v6.0.1**（源码 README 写 v6.0.0，但官方没有该 tag，v6.0.1 是最接近的正式版）
- Target：`esp32s3`
- 硬件变体：`-DOASIS_HARDWARE_VARIANT=ERIS`
- 组件依赖（esp_tinyusb / led_strip / tinyusb）由 IDF component manager 自动下载
- 未引入任何新组件，HTTP 服务用 lwIP socket 手写，降低编译风险

编译命令见同目录 `build_tftp.ps1`（脚本文件名虽为旧名，内容通用）。

## 升级方法（官方拖放升级，无需数据线）

官方固件支持把 `firmware.bin` 拷到 TF 卡根目录，重启自动升级（走 `esp_ota` 双分区）。步骤：

1. 保持设备当前官方固件能正常启动（必须能挂上 TF 卡 USB MSC 大容量存储）。
2. 电脑通过 USB-C 连接设备，等它作为 U 盘出现（盘符含 `.OASISraw` 文件）。
3. 把交付目录的 `firmware.bin` 复制到该 U 盘**根目录**。
4. **安全弹出** U 盘（这一步很关键，官方代码检测弹出后才执行升级）。
5. 设备自动写入备用 OTA 分区并重启；成功后卡上的 `firmware.bin` 会被改名为 `firmware.applied`。
   - 失败则改名为 `firmware.failed`，可通过 CDC 日志看到 `esp_ota_*` 报错。
6. 重启后 WiFi AP **自动开启**，连 `BI4WMS-DAQ-<设备名>`（设备名未设置时为 `BI4WMS-DAQ-UNSET`），密码 `Vibration`。

> 首次烧录空白板或恢复出厂仍需用官方 factory flasher 全量烧录；`firmware.bin` 仅用于已有 OASIS 固件的升级。

## 下载数据（浏览器，无需装任何软件）

1. 手机或电脑连上 `BI4WMS-DAQ-<设备名>` WiFi（开机即广播）。
2. 浏览器打开 `http://192.168.4.1/` —— 会看到 TF 卡根目录的文件列表。
3. 点目标文件名或“下载”，文件即保存到本机下载目录。

不需要 FileZilla、Tftpd64 或任何命令行工具——浏览器就是客户端。

## 验证升级成功

升级后通过 USB CDC（波特率 1000000）或串口工具查看启动日志，应能看到：

```
[OASIS] WiFi AP started. IP: 192.168.4.1
[OASIS] TCP Server listening on port 5025
[OASIS] HTTP file server listening on http://192.168.4.1/
[OASIS] Firmware update: current=... new=v4.3.2-http
```

若能看到 HTTP 启动行且版本号为 `v4.3.2-http`，说明新固件已生效。再连 WiFi 用浏览器打开首页确认文件列表即可。
