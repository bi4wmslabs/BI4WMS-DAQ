#include <array>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/sdmmc_host.h"
#include "esp_attr.h"
#include "esp_app_format.h"
#include "esp_cpu.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_rom_sys.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "esp_wifi.h"
#include "ff.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdmmc_cmd.h"
#include "soc/gpio_reg.h"
#include "soc/gpio_sig_map.h"
#include "tinyusb.h"
#include "tinyusb_cdc_acm.h"
#include "tinyusb_default_config.h"
#include "tinyusb_msc.h"
#include "device/usbd.h"

#include "led_strip.h"

#include "oasis_core.hpp"
#include "oasis_scpi.hpp"
#include "oasis_leds.h"
#include "oasis_pins.h"

namespace {

using oasis::core::SamplingParams;

constexpr const char* kTag = "oasis";
#ifndef OASIS_FIRMWARE_VERSION
#define OASIS_FIRMWARE_VERSION "unknown"
#endif
constexpr const char* kFirmwareVersion = OASIS_FIRMWARE_VERSION;
constexpr int kCacheSize = 4000;
constexpr int kPreCacheSize = 1000;
constexpr int kLiveCacheSize = 200;
constexpr int kBytesPerSample = 18;
constexpr float kLiveStreamMaxRateHz = 1500.0f;
constexpr int kRcPulseThresholdUs = 1500;
constexpr int kAdcReadByte = 64;
constexpr int kAdcWriteByte = 0;
constexpr uint8_t kAdcDataOutReg = 0x02;
constexpr uint8_t kAdcDataOut8Lines = 0x18;
constexpr int kAdcConfigRetries = 3;
constexpr const char* kSdMountPoint = "/sdcard";
constexpr const char* kUsbIdentityFilename = "OASIS.ID";
constexpr const char* kFirmwareDropFilename = "firmware.bin";
constexpr const char* kFirmwareAppliedFilename = "firmware.applied.bin";
constexpr const char* kFirmwareFailedFilename = "firmware.failed.bin";
constexpr std::size_t kFirmwareUpdateChunkSize = 4096;
constexpr uint32_t kWriterFinalizeTimeoutMs = 5000;
constexpr int64_t kUsbReconnectArmDelayUs = 50000;
constexpr int64_t kUsbReconnectPulseUs = 150000;
constexpr int64_t kSdHotplugDebounceUs = 100000;
constexpr uint32_t kSyncSlaveArmDelayMs = 40;
// Multi-board captures end nearly simultaneously on every board, and a USB
// re-enumeration on one board can couple into a neighbor's in-flight SD
// write through the shared EXT_SYNC/CONVST line (observed as SD card
// timeouts that wedge the card until reboot). Slave boards therefore wait
// out the master's USB bounce before finalizing their files, and postpone
// their own bounce until every sibling's SD writes are done.
constexpr uint32_t kContinuousTailSettleMs = 1500;
constexpr uint32_t kSlaveRefreshSettleMs = 2000;
constexpr int kSyncDetectMinLegacyPulses = 6;
constexpr int64_t kSyncDetectWindowUs = 500000;
constexpr int64_t kSyncLegacyIgnoreMarginUs = 1000000;
constexpr int64_t kSyncLegacyPulseMinUs = 8000;
constexpr int64_t kSyncLegacyPulseMaxUs = 22000;
constexpr int64_t kExternalConvstStallTimeoutUs = 1000000;
constexpr uint8_t kOneWireProtocolVersion = 2;
constexpr uint8_t kOneWireCmdDistributedAcquire = 0x01;
constexpr std::size_t kOneWireMaxFilenameLen = 31;
constexpr int64_t kOneWireStartPulseMinUs = 3500;
constexpr int64_t kOneWireStartPulseMaxUs = 9000;
constexpr uint32_t kOneWireStartHighUs = 6000;
constexpr uint32_t kOneWireStartLowUs = 2500;
constexpr uint32_t kOneWireBit0HighUs = 250;
constexpr uint32_t kOneWireBit1HighUs = 700;
constexpr uint32_t kOneWireBitLowUs = 250;
constexpr int64_t kOneWireBitThresholdUs = 475;
constexpr int64_t kOneWireEdgeTimeoutUs = 2500;
constexpr int kOneWireFrameRepeatCount = 1;
constexpr uint32_t kOneWireInterFrameGapUs = 1000;

#define ADC_CS_SET() REG_WRITE(GPIO_OUT_W1TS_REG, (1UL << ADC_CS))
#define ADC_CS_CLR() REG_WRITE(GPIO_OUT_W1TC_REG, (1UL << ADC_CS))
#define ADC_SCLK_SET() REG_WRITE(GPIO_OUT_W1TS_REG, (1UL << ADC_SCLK))
#define ADC_SCLK_CLR() REG_WRITE(GPIO_OUT_W1TC_REG, (1UL << ADC_SCLK))
#define ADC_SDI_SET() REG_WRITE(GPIO_OUT_W1TS_REG, (1UL << ADC_SDI))
#define ADC_SDI_CLR() REG_WRITE(GPIO_OUT_W1TC_REG, (1UL << ADC_SDI))

volatile uint32_t* const kGpioInRegPtr = reinterpret_cast<volatile uint32_t*>(GPIO_IN_REG);
constexpr UBaseType_t kAppTaskPriority = 4;
constexpr UBaseType_t kTinyUsbTaskPriority = 4;

struct DeviceInfo {
  bool mute = false;
  // Custom build: softAP is enabled by default on every boot.
  bool wifi_enabled = true;
  uint8_t oasis_ver = 2;
  uint8_t hw_major = 1;
  uint8_t hw_minor = 0;
  uint8_t adc_bits = 18;
  uint8_t f_teds = 0;
  uint8_t f_wss = 0;
  std::string oasis_ver_string = "OASIS-ERIS";
  std::string device_name = "UNSET";
  std::string fw_version = kFirmwareVersion;
  char ap_ssid[64] = {0};
  const char* ap_password = "Vibration";
};

struct SamplingBlob {
  float t_sample;
  float f_sample;
  uint8_t trigger_mode;
  float trigger_level;
  int32_t sync_mode;
  uint8_t oversampling_factor;
  uint8_t voltage_ranges[oasis::core::kChannels];
};

struct OneWireDistributedAcquireCommand {
  float t_sample = 0.0f;
  float f_sample = 0.0f;
  bool trigger_mode = false;
  float trigger_level = 0.0f;
  std::string filename;
};

DeviceInfo g_device_info;
SamplingParams g_sampling_params = oasis::core::DefaultSamplingParams();

sdmmc_card_t* g_sd_card = nullptr;
bool g_sd_mounted = false;
bool g_sd_card_present = false;
bool g_sd_card_presence_known = false;
bool g_sd_cd_raw_present = false;
int64_t g_sd_cd_last_change_us = 0;
tinyusb_msc_storage_handle_t g_usb_storage = nullptr;
bool g_usb_msc_driver_installed = false;

led_strip_handle_t g_led_strip = nullptr;

SemaphoreHandle_t g_serial_mutex = nullptr;
SemaphoreHandle_t g_sampling_mutex = nullptr;
SemaphoreHandle_t g_storage_mutex = nullptr;
QueueHandle_t g_usb_rx_queue = nullptr;

bool g_boot_failure = false;

volatile bool g_oasis_busy = false;
volatile bool g_fault_isr = false;
volatile bool g_fault_sd = false;
volatile bool g_adc_capture_active = false;

// Spurious-BUSY-edge rejection: EMI (e.g. from SD card write bursts) can
// glitch the ADC BUSY line and fire the negedge ISR without a new conversion
// result. Reading the ADC then advances its DOUT pointer by one channel and
// every line delivers the neighboring channel's data (ch1 shows up on ch8).
volatile uint32_t g_busy_gap_min_cycles = 0;
volatile uint32_t g_busy_last_accept_cycles = 0;
volatile uint32_t g_busy_spurious_count = 0;
volatile uint32_t g_conversion_count = 0;
// Diagnostics for lost conversions at high sample rates: split the spurious
// counter by rejection cause and record the gap extremes seen at accept time.
volatile uint32_t g_busy_rej_level_count = 0;
volatile uint32_t g_busy_rej_gate_count = 0;
volatile uint32_t g_busy_accept_gap_min_cycles = 0xFFFFFFFFU;
volatile uint32_t g_busy_accept_gap_max_cycles = 0;
volatile uint32_t g_busy_rej_gate_gap_min_cycles = 0xFFFFFFFFU;
// Missed-conversion fill: at 100 kHz the BUSY ISR's dispatch latency jitters
// by a few µs; a delayed ISR can push the next edge under the spurious gate,
// and a stall longer than one period merges two latched edges into a single
// interrupt. Either way conversions vanish from the record and synchronized
// boards drift apart. When an accepted edge arrives ~k periods after the
// previous one, the ISR stores the current reading k times so every board's
// sample index keeps matching the shared CONVST pulse count.
constexpr uint32_t kMaxMissedConversionFill = 4;
volatile uint32_t g_busy_period_cycles = 0;
volatile uint32_t g_busy_missed_conversions = 0;
volatile uint32_t g_missed_fill_count = 0;
// When this board drives CONVST, the ISR tri-states the pin the moment the
// final sample is stored: LEDC keeps toggling until the sampling task shuts
// it down, and stray tail pulses would append extra conversions on slave
// boards and shift their trailing trigger window.
volatile bool g_convst_cutoff_armed = false;

volatile bool g_trigger_signal = false;
// Trigger threshold as a signed 18-bit ADC code. The BUSY ISR runs at
// interrupt level 3, where the Xtensa FPU is unavailable (a float op there
// raises a coprocessor exception and panics), so the volts-domain trigger
// level is converted to the integer code domain before capture starts.
volatile int32_t g_trigger_level_code = 0;

volatile bool g_sd_writer_ready = false;
TaskHandle_t g_sd_writer_task = nullptr;

// Static allocation for the SD writer task. This board has no PSRAM and the
// internal heap is tight (~58 KB free at boot). HTTP (20 KB stack), TCP (8 KB)
// and the WiFi driver are created at boot while the heap is still fresh; by
// acquisition time the heap can be fragmented enough that a dynamic 8 KB
// xTaskCreate for the SD writer fails, which surfaced as
// "FATAL ERROR (SD) - Could not start SD writer task" on every capture mode.
// A compile-time static stack/TCB removes that runtime heap dependency.
StaticTask_t g_sd_writer_tcb;
StackType_t g_sd_writer_stack[8192 / sizeof(StackType_t)];
volatile int g_sd_writer_errno = 0;  // errno from fopen() failure, for diagnostics

volatile bool g_live_stream_active = false;
volatile bool g_live_abort_requested = false;
volatile bool g_live_packet_to_send = false;
volatile int g_live_packet_len = 0;
volatile int g_live_cache_index = 0;
volatile int g_live_cache_page = 1;
volatile uint8_t g_channel_overload_mask = 0;
TaskHandle_t g_live_sender_task = nullptr;
uint16_t g_live_refresh_ms = 200;
uint16_t g_live_chunk_samples = 20;

// --- TCP live waveform stream (binary frames, parallel to SD recording) ---
// A read-only tap on the sampling ISR: every kStreamDecim-th conversion is
// copied into a small static double buffer and pushed to the active TCP client
// at a bounded frame rate (kStreamTargetFps). The SD writer path is untouched.
// All state is static so no runtime heap is needed for the sender task.
constexpr int kStreamMaxPointsPerFrame = 512;   // upper bound of points/frame
constexpr int kStreamTargetFps = 30;            // display frames per second
constexpr int kStreamMinPointsPerFrame = 16;    // lower bound (very low fs)
constexpr int kStreamHeaderBytes = 16;          // 4 magic + 2 n + 2 decim + 4 fs + 4 seq

volatile bool g_tcp_stream_active = false;
volatile bool g_tcp_stream_abort = false;
volatile int g_tcp_stream_decim = 1;
volatile int g_tcp_stream_points_per_frame = 64;
volatile int g_tcp_stream_raw_counter = 0;
volatile int g_tcp_stream_index = 0;
volatile int g_tcp_stream_page = 1;
volatile bool g_tcp_stream_packet_to_send = false;
volatile int g_tcp_stream_packet_len = 0;
volatile uint32_t g_tcp_stream_seq = 0;
static SemaphoreHandle_t g_tcp_stream_send_mutex = nullptr;
static StaticSemaphore_t g_tcp_stream_send_mutex_buf;
// Defined in oasis_network_runtime.ipp (included later); needed by the sender.
void SendSocketAll(int socket_fd, const void* data, size_t len);

constexpr uint8_t kStreamMagic0 = 0x4F;  // 'O'
constexpr uint8_t kStreamMagic1 = 0x53;  // 'S'
constexpr uint8_t kStreamMagic2 = 0x4C;  // 'L'
constexpr uint8_t kStreamMagic3 = 0x56;  // 'V'

volatile int g_sample_count = 0;
float g_f_sample = g_sampling_params.f_sample;
int g_n_sample = static_cast<int>(g_sampling_params.f_sample * g_sampling_params.t_sample);
float g_t_sample = g_sampling_params.t_sample;
std::string g_sample_filename;
float g_trigger_level = g_sampling_params.trigger_level;
bool g_trigger_mode = g_sampling_params.trigger_mode;
bool g_triggered = false;
int g_sync_mode = g_sampling_params.sync_mode;
uint8_t g_oversampling_factor = g_sampling_params.oversampling_factor;
volatile bool g_drop_first_sample_pending = false;
// Slave-side triggered sync capture: the trigger is evaluated on the master
// board only, so slaves store every conversion of the shared CONVST stream
// (no n-sample stop) and trim the file to the trailing trigger window after
// the stream ends.
volatile bool g_continuous_capture = false;

int g_rc_sample_count = 0;
int g_manual_sample_count = 0;
int g_default_sample_count = 0;
int g_tcp_sample_count = 0;
int g_sync_sample_count = 0;

std::atomic<bool> g_sync_external_request_pending{false};
std::atomic<bool> g_sync_master_broadcasting{false};
std::atomic<bool> g_sync_distributed_request_pending{false};
std::atomic<int64_t> g_sync_ignore_legacy_until_us{0};
OneWireDistributedAcquireCommand g_sync_distributed_request;

const std::array<float, 5> kVoltageRangeIdMap = {2.5f, 5.0f, 6.25f, 10.0f, 12.5f};
std::array<uint8_t, oasis::core::kChannels> g_voltage_range_to_set =
    g_sampling_params.voltage_ranges;
std::array<uint8_t, oasis::core::kChannels> g_voltage_ranges_got = {0, 0, 0, 0, 0, 0, 0, 0};

float g_bit_divider = 131072.0f;

DRAM_ATTR uint8_t g_oasis_cache_a[kCacheSize * kBytesPerSample];
DRAM_ATTR uint8_t g_oasis_cache_b[kCacheSize * kBytesPerSample];
DRAM_ATTR uint8_t g_oasis_cache_pre[kPreCacheSize * kBytesPerSample];
DRAM_ATTR uint8_t g_live_cache_a[kLiveCacheSize * kBytesPerSample];
DRAM_ATTR uint8_t g_live_cache_b[kLiveCacheSize * kBytesPerSample];
// Static double buffer for TCP live frames. 512 * 18 = 9216 bytes each, 18 KB
// total in DRAM. Sized for kStreamMaxPointsPerFrame so any decimation fits.
DRAM_ATTR uint8_t g_tcp_stream_cache_a[kStreamMaxPointsPerFrame * kBytesPerSample];
DRAM_ATTR uint8_t g_tcp_stream_cache_b[kStreamMaxPointsPerFrame * kBytesPerSample];
StaticTask_t g_tcp_stream_sender_tcb;
StackType_t g_tcp_stream_sender_stack[4096 / sizeof(StackType_t)];

int g_cache_page = 1;
int g_cache_index = 0;
int g_pre_cache_index = 0;
std::atomic<bool> g_packet_to_write{false};
std::atomic<bool> g_write_last_packet{false};
std::atomic<int> g_full_packet_page{0};
std::atomic<int> g_last_packet_page{0};
std::atomic<int> g_last_packet_samples{0};

std::atomic<bool> g_wifi_started{false};
std::atomic<bool> g_tcp_server_running{false};
std::atomic<int> g_tcp_listen_socket{-1};
// Serial-command output redirection: when a TCP client is being served, its fd
// is stored here so SerialPrintf/SerialPrintln responses are mirrored back to
// the socket. -1 means no active TCP command session (USB CDC only).
std::atomic<int> g_tcp_active_client_fd{-1};
TaskHandle_t g_tcp_server_task = nullptr;
std::atomic<bool> g_usb_host_attached{false};
std::atomic<bool> g_usb_cdc_connected{false};
std::atomic<bool> g_usb_storage_refresh_requested{false};
std::atomic<bool> g_usb_storage_dirty{false};
std::atomic<bool> g_internal_app_mount_in_progress{false};
std::atomic<bool> g_firmware_update_check_requested{false};
std::atomic<bool> g_firmware_update_in_progress{false};
std::atomic<bool> g_ready_indicated{false};
enum class UsbReconnectState : int {
  kIdle = 0,
  kDisconnectPending = 1,
  kConnectPending = 2,
};
std::atomic<int> g_usb_reconnect_state{static_cast<int>(UsbReconnectState::kIdle)};
std::atomic<int64_t> g_usb_reconnect_due_us{0};

constexpr tinyusb_cdcacm_itf_t kUsbCdcPort = TINYUSB_CDC_ACM_0;
constexpr size_t kUsbRxQueueDepth = 4096;
constexpr std::size_t kUsbStringDescriptorCount = 6;
constexpr const char* kUsbManufacturerName = "OASIS Acquisition";
#if defined(OASIS_HW_ERIS)
constexpr const char* kUsbProductName = "OASIS-ERIS";
#elif defined(OASIS_HW_UROS)
constexpr const char* kUsbProductName = "OASIS-UROS";
#else
constexpr const char* kUsbProductName = "OASIS-DAQ";
#endif
constexpr const char* kUsbCdcName = "OASIS CDC";
constexpr const char* kUsbMscNameFallback = "OASIS-00:00";
constexpr const char* kUsbVolumeLabelFallback = "OASIS-0000";

constexpr ledc_mode_t kLedcMode = LEDC_LOW_SPEED_MODE;
constexpr ledc_timer_t kBuzzerTimer = LEDC_TIMER_0;
constexpr ledc_channel_t kBuzzerChannel = LEDC_CHANNEL_0;
constexpr ledc_timer_t kConvstTimer = LEDC_TIMER_1;
constexpr ledc_channel_t kConvstChannel = LEDC_CHANNEL_1;
// The AD7606C requires a minimum CONVST high time of ~25 ns. One LEDC tick is
// period/512 (9-bit timer), which falls below that above 78 kHz — and the
// LEDC fractional clock divider can shorten any single tick by one further
// source-clock cycle (12.5 ns). Size the pulse in nanoseconds instead and
// convert to ticks per sample rate; runt pulses cause lost or corrupted
// conversions. In synchronized setups the pulse also drives every slave's
// CONVST pin plus the unterminated BNC chain: a ~117 ns pulse degrades enough
// there that boards sporadically miss conversions at 100 kHz (source-end
// reflection notch), so keep the pulse wide relative to the edge/reflection
// timescale. 500 ns is still only 5% duty at 100 kHz.
constexpr float kConvstMinPulseNs = 500.0f;
bool g_convst_pwm_initialized = false;
char g_usb_lang_id[2] = {0x09, 0x04};
std::string g_usb_serial_string;
std::string g_usb_msc_string;
std::string g_usb_volume_label;
std::array<const char*, kUsbStringDescriptorCount> g_usb_descriptor_strings = {
    g_usb_lang_id,
    kUsbManufacturerName,
    kUsbProductName,
    nullptr,
    kUsbCdcName,
    nullptr,
};

void SerialPrintf(const char* fmt, ...);
bool IsStorageMountedToApp();
bool IsStorageMountedToUsb();

// Keep the firmware in one translation unit for feature-freeze safety while
// splitting the large implementation into focused files.
#include "app/oasis_usb.ipp"


#include "app/oasis_config.ipp"

#include "app/oasis_storage_core.ipp"

// HTTP read-only file server (incremental feature). Placed after storage_core
// so BuildSdRootPath / EnsureStorageMountedToApp are visible, and before wifi
// so StartWiFiAp can launch it.
#include "app/oasis_http.ipp"

#include "app/oasis_ui.ipp"

#include "app/oasis_sampling_core.ipp"

#include "app/oasis_storage_sd.ipp"


#include "app/oasis_sampling_runtime.ipp"

#include "app/oasis_wifi.ipp"

#include "serial/oasis_serial_commands.inc"
#include "app/oasis_network_runtime.ipp"


void SetupPins() {
  gpio_config_t cfg = {};

  cfg.intr_type = GPIO_INTR_DISABLE;
  cfg.mode = GPIO_MODE_INPUT;
  cfg.pin_bit_mask = (1ULL << ADC_DOUTA) | (1ULL << ADC_DOUTB) | (1ULL << ADC_DOUTC) |
                     (1ULL << ADC_DOUTD) | (1ULL << ADC_DOUTE) | (1ULL << ADC_DOUTF) |
                     (1ULL << ADC_DOUTG) | (1ULL << ADC_DOUTH);
  cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
  cfg.pull_up_en = GPIO_PULLUP_DISABLE;
  gpio_config(&cfg);

  cfg.mode = GPIO_MODE_OUTPUT;
  cfg.pin_bit_mask =
      (1ULL << ADC_SCLK) | (1ULL << ADC_CS) | (1ULL << ADC_RESET) | (1ULL << ADC_CONVST) |
      (1ULL << ADC_SDI);
  cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
  cfg.pull_up_en = GPIO_PULLUP_DISABLE;
  gpio_config(&cfg);

  cfg.mode = GPIO_MODE_INPUT;
  cfg.pin_bit_mask = (1ULL << ADC_BUSY);
  cfg.pull_down_en = GPIO_PULLDOWN_ENABLE;
  cfg.pull_up_en = GPIO_PULLUP_DISABLE;
  cfg.intr_type = GPIO_INTR_NEGEDGE;
  gpio_config(&cfg);

  cfg.mode = GPIO_MODE_INPUT;
  cfg.pin_bit_mask = (1ULL << USER_BTN);
  cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
  cfg.pull_up_en = GPIO_PULLUP_ENABLE;
  cfg.intr_type = GPIO_INTR_DISABLE;
  gpio_config(&cfg);

  cfg.mode = GPIO_MODE_INPUT;
  cfg.pin_bit_mask = (1ULL << RC_INPUT_PIN);
  cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
  cfg.pull_up_en = GPIO_PULLUP_DISABLE;
  gpio_config(&cfg);

  cfg.mode = GPIO_MODE_INPUT;
  cfg.pin_bit_mask = (1ULL << SD_CD);
  cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
  cfg.pull_up_en = GPIO_PULLUP_DISABLE;
  cfg.intr_type = GPIO_INTR_DISABLE;
  gpio_config(&cfg);

  gpio_set_level(static_cast<gpio_num_t>(ADC_RESET), 0);
  gpio_set_level(static_cast<gpio_num_t>(ADC_CONVST), 0);
  gpio_set_level(static_cast<gpio_num_t>(ADC_CS), 1);
  gpio_set_level(static_cast<gpio_num_t>(ADC_SCLK), 1);
  gpio_set_level(static_cast<gpio_num_t>(ADC_SDI), 0);

  // The BUSY ISR stays on core 1: core 0 runs TinyUSB, and a 25-60% ISR duty
  // cycle there starves the USB stack until the host drops the device. The
  // SDMMC host interrupt is moved to core 0 instead (see
  // RunSdmmcHostOpOnCore0) so SD write bursts cannot delay this ISR.
  gpio_install_isr_service(ESP_INTR_FLAG_IRAM | ESP_INTR_FLAG_LEVEL3);
  gpio_isr_handler_add(static_cast<gpio_num_t>(ADC_BUSY), GpioIsr, nullptr);
  SetConvstListenMode();
}

void SetupSerial() {
  InitUsbDescriptorStrings();

  g_usb_rx_queue = xQueueCreate(kUsbRxQueueDepth, sizeof(uint8_t));
  if (g_usb_rx_queue == nullptr) {
    ESP_LOGE(kTag, "Failed to create USB CDC RX queue");
    g_boot_failure = true;
    return;
  }

  tinyusb_config_t tusb_cfg = TINYUSB_DEFAULT_CONFIG(TinyUsbDeviceEventCallback, nullptr);
  tusb_cfg.task.priority = kTinyUsbTaskPriority;
  tusb_cfg.task.xCoreID = 0;
  tusb_cfg.descriptor.string = g_usb_descriptor_strings.data();
  tusb_cfg.descriptor.string_count = static_cast<int>(g_usb_descriptor_strings.size());
  ESP_ERROR_CHECK(tinyusb_driver_install(&tusb_cfg));

  tinyusb_config_cdcacm_t cdc_cfg = {
      .cdc_port = kUsbCdcPort,
      .callback_rx = TinyUsbCdcRxCallback,
      .callback_rx_wanted_char = nullptr,
      .callback_line_state_changed = TinyUsbCdcLineStateChangedCallback,
      .callback_line_coding_changed = nullptr,
  };
  ESP_ERROR_CHECK(tinyusb_cdcacm_init(&cdc_cfg));

}

void Setup() {
  esp_log_level_set("*", ESP_LOG_WARN);

  g_serial_mutex = xSemaphoreCreateMutex();
  g_sampling_mutex = xSemaphoreCreateMutex();
  g_storage_mutex = xSemaphoreCreateMutex();
  g_tcp_stream_send_mutex = xSemaphoreCreateMutexStatic(&g_tcp_stream_send_mutex_buf);
  g_ready_indicated.store(false, std::memory_order_release);

  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    nvs_flash_erase();
    err = nvs_flash_init();
  }
  if (err != ESP_OK) {
    SerialPrintln("[OASIS] FATAL ERROR - NVS init failed.");
    g_boot_failure = true;
  } else {
    LoadDeviceInfo();
    LoadSamplingParams();
    ApplySamplingParamsToRuntime(g_sampling_params);
  }

  SetupPins();
  if (!InitLedsAndBuzzer()) {
    SerialPrintln("[OASIS] FATAL ERROR - LED/Buzzer init failed.");
    g_boot_failure = true;
  }

  g_sd_card_presence_known = false;
  g_sd_cd_raw_present = IsSdCardDetectAsserted();
  g_sd_cd_last_change_us = esp_timer_get_time();
  g_sd_card_present = false;

  InitSdCard();

  if (g_boot_failure) {
    HaltWithBootFailure();
  }

  if (!g_boot_failure && ApplyFirmwareUpdateFromSd()) {
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
  }

  if (!g_boot_failure && g_usb_storage != nullptr &&
      !SetStorageMountPointLocked(TINYUSB_MSC_STORAGE_MOUNT_USB, "boot-ready")) {
    g_boot_failure = true;
  }

  if (!g_boot_failure) {
    SetupSerial();
  }

  StartupAnimation();
  SerialPrintln("[OASIS] Open Acquisition System for IEPE Sensors starting up...");
  SerialPrintln();
  PrintFormattedDeviceInfo();

  SerialPrintln("[OASIS] Loaded sampling parameters.");
  SerialPrintln();

  ResetAdc();
  PrepareAdcControlIdle();
  SerialPrintln();
  SerialPrintln("[OASIS] Setting ADC data out format to 8 lines...");
  EnsureAdcDataOut8Lines(true);
  SerialPrintln();

  if (g_device_info.wifi_enabled) {
    StartWiFiAp();
    SerialPrintln();
  }

  if (!g_boot_failure) {
    MaybeIndicateReady();
  } else {
    SerialPrintln();
    SerialPrintln("[OASIS] FATAL ERROR - Critical self check failed!");
    SerialPrintln();

    HaltWithBootFailure();
  }

  if (g_device_info.device_name == "UNSET") {
    SerialPrintln(
        "[OASIS] WARN - Device info is not set properly. Consider updating the device info using 'OASIS.SetDeviceInfo(...)'");
    SerialPrintln();
  }
}

void Loop() {
  static bool rc_was_above = false;
  static bool rc_now_above = false;
  static int last_rc_level = 0;
  static int64_t rc_rise_us = 0;
  static bool button_was_pressed = false;

  const int rc_level = gpio_get_level(static_cast<gpio_num_t>(RC_INPUT_PIN));
  const int64_t now_us = esp_timer_get_time();
  if (rc_level == 1 && last_rc_level == 0) {
    rc_rise_us = now_us;
  } else if (rc_level == 0 && last_rc_level == 1 && rc_rise_us > 0) {
    const int64_t pulse_us = now_us - rc_rise_us;
    rc_now_above = pulse_us > kRcPulseThresholdUs;
    rc_rise_us = 0;
  }
  last_rc_level = rc_level;

  if (!rc_was_above && rc_now_above && AcquireSamplingMutex()) {
    SetLedStateArmed();
    SoundArmed();
    PerformSample("RC_Sample_", &g_rc_sample_count, true);
    RequestUsbStorageRefresh();
    ReleaseSamplingMutex();
  }
  rc_was_above = rc_now_above;

  bool button_pressed = gpio_get_level(static_cast<gpio_num_t>(USER_BTN)) == 0;
  if (!button_was_pressed && button_pressed && AcquireSamplingMutex()) {
    SetLedStateArmed();
    SoundArmed();
    PerformSample("man_Sample_", &g_manual_sample_count, true);
    RequestUsbStorageRefresh();
    ReleaseSamplingMutex();
  }
  button_was_pressed = button_pressed;

  PollSyncPreambleDetector();
  if (g_sync_distributed_request_pending.load(std::memory_order_acquire) &&
      AcquireSamplingMutex()) {
    g_sync_distributed_request_pending.store(false, std::memory_order_release);
    g_sync_external_request_pending.store(false, std::memory_order_release);
    SetLedStateArmed();
    PerformDistributedSlaveSample(g_sync_distributed_request);
    RequestUsbStorageRefresh();
    ReleaseSamplingMutex();
  }

  if (g_sync_external_request_pending.load(std::memory_order_acquire) && AcquireSamplingMutex()) {
    g_sync_external_request_pending.store(false, std::memory_order_release);
    SetLedStateArmed();
    SoundArmed();
    SerialPrintln("[OASIS] Sync preamble received. Starting external-CONVST sample.");
    PerformSample("sync_sample_", &g_sync_sample_count, false);
    RequestUsbStorageRefresh();
    ReleaseSamplingMutex();
  }

  PollSdCardHotplug();
  ProcessPendingFirmwareUpdate();
  ProcessUsbStorageRefresh();
  ProcessUsbReconnect();
  MaybeIndicateReady();

  std::string line;
  if (g_uart_reader.Poll(&line, 0)) {
    SerialPrintln(line);
    HandleSerialCommand(line);
  }

  vTaskDelay(pdMS_TO_TICKS(1));
}

}  // namespace

extern "C" bool tud_msc_is_writable_cb(uint8_t lun) {
  (void)lun;
  return IsStorageMountedToUsb();
}

extern "C" void app_main(void) {
  TaskHandle_t app_task = nullptr;
  if (xTaskCreatePinnedToCore(
          [](void*) {
            Setup();
            while (true) {
              Loop();
            }
          },
          "OasisAppTask", 12288, nullptr, kAppTaskPriority, &app_task, 1) == pdPASS) {
    vTaskDelete(nullptr);
  } else {
    Setup();
    while (true) {
      Loop();
    }
  }
}
