void InitUsbDescriptorStrings() {
  if (!g_usb_serial_string.empty() && !g_usb_msc_string.empty() && !g_usb_volume_label.empty()) {
    return;
  }

  uint8_t mac[6] = {};
  if (esp_efuse_mac_get_default(mac) != ESP_OK) {
    g_usb_serial_string = "OASIS00000000";
    g_usb_msc_string = kUsbMscNameFallback;
    g_usb_volume_label = kUsbVolumeLabelFallback;
  } else {
    char serial[13];
    std::snprintf(serial,
                  sizeof(serial),
                  "%02X%02X%02X%02X%02X%02X",
                  mac[0],
                  mac[1],
                  mac[2],
                  mac[3],
                  mac[4],
                  mac[5]);
    g_usb_serial_string = serial;

    char msc_name[12];
    std::snprintf(msc_name, sizeof(msc_name), "OASIS-%02X:%02X", mac[4], mac[5]);
    g_usb_msc_string = msc_name;

    // FAT volume labels must not contain ':'; keep the same MAC suffix without punctuation.
    char volume_label[12];
    std::snprintf(volume_label, sizeof(volume_label), "OASIS-%02X%02X", mac[4], mac[5]);
    g_usb_volume_label = volume_label;
  }

  g_usb_descriptor_strings[3] = g_usb_serial_string.c_str();
  g_usb_descriptor_strings[5] = g_usb_msc_string.c_str();
}

void EnsureSdVolumeLabel() {
#if CONFIG_FATFS_USE_LABEL
  InitUsbDescriptorStrings();

  char current_label[16] = {};
  DWORD volume_serial = 0;
  FRESULT result = f_getlabel("0:", current_label, &volume_serial);
  if (result != FR_OK) {
    SerialPrintf("[OASIS] WARNING - Could not read SD volume label: %d\r\n",
                 static_cast<int>(result));
    return;
  }

  if (g_usb_volume_label == current_label) {
    return;
  }

  char label_spec[16] = {};
  std::snprintf(label_spec, sizeof(label_spec), "0:%s", g_usb_volume_label.c_str());
  result = f_setlabel(label_spec);
  if (result != FR_OK) {
    SerialPrintf("[OASIS] WARNING - Could not set SD volume label to %s: %d\r\n",
                 g_usb_volume_label.c_str(),
                 static_cast<int>(result));
    return;
  }

  SerialPrintf("[OASIS] SD volume label set to %s.\r\n", g_usb_volume_label.c_str());
#endif
}

bool HasActiveSerialHost() {
  return g_usb_host_attached.load(std::memory_order_acquire) &&
         g_usb_cdc_connected.load(std::memory_order_acquire);
}

bool IsUsbReadyForHostUse() {
  if (!tud_inited()) {
    return false;
  }
  if (!g_usb_host_attached.load(std::memory_order_acquire)) {
    return false;
  }
  return tud_ready();
}

void MarkUsbStorageDirty() {
  g_usb_storage_dirty.store(true, std::memory_order_release);
}

bool IsCaptureStorageBusy() {
  return g_adc_capture_active || g_live_stream_active || g_sd_writer_task != nullptr ||
         g_packet_to_write.load(std::memory_order_acquire) ||
         g_write_last_packet.load(std::memory_order_acquire);
}

void RequestUsbStorageRefresh() {
  g_usb_storage_refresh_requested.store(true, std::memory_order_release);
}

void ScheduleUsbReconnectForStorageRefresh() {
  if (!g_usb_host_attached.load(std::memory_order_acquire) || !tud_inited()) {
    g_usb_storage_dirty.store(false, std::memory_order_release);
    return;
  }
  g_usb_reconnect_due_us.store(esp_timer_get_time() + kUsbReconnectArmDelayUs,
                               std::memory_order_release);
  g_usb_reconnect_state.store(static_cast<int>(UsbReconnectState::kDisconnectPending),
                              std::memory_order_release);
}

bool IsSdCardDetectAsserted() {
  return gpio_get_level(static_cast<gpio_num_t>(SD_CD)) == 0;
}

bool IsSdHotplugIdle() {
  if (g_firmware_update_check_requested.load(std::memory_order_acquire) ||
      g_firmware_update_in_progress.load(std::memory_order_acquire) || IsCaptureStorageBusy()) {
    return false;
  }
  if (g_sampling_mutex != nullptr && xSemaphoreTake(g_sampling_mutex, 0) != pdTRUE) {
    return false;
  }
  if (g_sampling_mutex != nullptr) {
    xSemaphoreGive(g_sampling_mutex);
  }
  return true;
}

void TinyUsbCdcRxCallback(int itf, cdcacm_event_t* event) {
  if (itf != static_cast<int>(kUsbCdcPort) || g_usb_rx_queue == nullptr) {
    return;
  }

  uint8_t rx_buf[CONFIG_TINYUSB_CDC_RX_BUFSIZE];
  size_t rx_size = 0;
  if (tinyusb_cdcacm_read(kUsbCdcPort, rx_buf, sizeof(rx_buf), &rx_size) != ESP_OK) {
    return;
  }

  for (size_t idx = 0; idx < rx_size; ++idx) {
    const uint8_t ch = rx_buf[idx];
    xQueueSend(g_usb_rx_queue, &ch, 0);
  }
}

void TinyUsbCdcLineStateChangedCallback(int itf, cdcacm_event_t* event) {
  if (itf != static_cast<int>(kUsbCdcPort) || event == nullptr) {
    return;
  }

  const bool connected = event->line_state_changed_data.dtr;
  g_usb_cdc_connected.store(connected, std::memory_order_release);
}

void TinyUsbDeviceEventCallback(tinyusb_event_t* event, void*) {
  if (event == nullptr) {
    return;
  }

  switch (event->id) {
    case TINYUSB_EVENT_ATTACHED:
      g_usb_host_attached.store(true, std::memory_order_release);
      RequestUsbStorageRefresh();
      break;
    case TINYUSB_EVENT_DETACHED:
      g_usb_host_attached.store(false, std::memory_order_release);
      g_usb_cdc_connected.store(false, std::memory_order_release);
      g_usb_storage_dirty.store(false, std::memory_order_release);
      g_usb_reconnect_state.store(static_cast<int>(UsbReconnectState::kIdle),
                                  std::memory_order_release);
      g_usb_reconnect_due_us.store(0, std::memory_order_release);
      RequestUsbStorageRefresh();
      break;
    default:
      break;
  }
}

class UartLineReader {
 public:
  bool Poll(std::string* out_line, TickType_t timeout_ticks) {
    uint8_t ch = 0;
    if (g_usb_rx_queue == nullptr ||
        xQueueReceive(g_usb_rx_queue, &ch, timeout_ticks) != pdTRUE) {
      return false;
    }

    if (ch == '\r') {
      return false;
    }

    if (ch == '\n') {
      if (buffer_.empty()) {
        return false;
      }
      *out_line = buffer_;
      buffer_.clear();
      return true;
    }

    if (buffer_.size() < 2048) {
      buffer_.push_back(static_cast<char>(ch));
    }
    return false;
  }

 private:
  std::string buffer_;
};

UartLineReader g_uart_reader;

void RetrieveAdcSample();

std::string Trim(const std::string& in) {
  return oasis::core::Trim(in);
}

bool PathExists(const std::string& path);
std::string BuildSdPath(const std::string& basename, const char* ext);
std::string BuildSdRootPath(const char* filename);
bool AcquireSamplingMutex();
void ReleaseSamplingMutex();
bool IsStorageMountedToUsb();
bool EnsureStorageMountedToApp(const char* reason);
void MaybeExposeStorageToUsb(const char* reason);
esp_err_t CreateSdCardStorageLocked(const char* reason, bool log_absent);
void DestroySdCardStorageLocked(const char* reason);
void ProcessUsbStorageRefresh();
void ProcessUsbReconnect();
void ProcessPendingFirmwareUpdate();
void PollSdCardHotplug();
void MaybeIndicateReady();
void IdentifyAnimation();
void SetLedStateReady();

bool IsWhitespaceOnly(const std::string& value) {
  return Trim(value).empty();
}

void SerialWriteRaw(const uint8_t* data, size_t len) {
  if (data == nullptr || len == 0) {
    return;
  }

  // Mirror serial-command responses to the active TCP client so that GUI over
  // WiFi sees exactly the same replies as over USB CDC. The TCP fd is set only
  // while a TCP command is being handled, so boot logs still go to CDC only.
  const int tcp_fd = g_tcp_active_client_fd.load(std::memory_order_acquire);
  bool tcp_sent = false;
  if (tcp_fd >= 0) {
    size_t offset = 0;
    while (offset < len) {
      const int n = send(tcp_fd, data + offset, len - offset, 0);
      if (n <= 0) {
        break;
      }
      offset += static_cast<size_t>(n);
    }
    tcp_sent = offset == len;
  }

  if (!HasActiveSerialHost()) {
    return;
  }
  if (g_serial_mutex != nullptr) {
    xSemaphoreTake(g_serial_mutex, portMAX_DELAY);
  }
  if (tinyusb_cdcacm_initialized(kUsbCdcPort)) {
    size_t offset = 0;
    constexpr size_t kUsbWriteChunkSize = 256;
    while (offset < len) {
      const size_t chunk_len = std::min(kUsbWriteChunkSize, len - offset);
      const size_t queued = tinyusb_cdcacm_write_queue(kUsbCdcPort, data + offset, chunk_len);
      if (queued == 0) {
        tinyusb_cdcacm_write_flush(kUsbCdcPort, 0);
        break;
      }
      offset += queued;
      if (tinyusb_cdcacm_write_flush(kUsbCdcPort, 0) != ESP_OK) {
        break;
      }
    }
    tinyusb_cdcacm_write_flush(kUsbCdcPort, 0);
  }
  if (g_serial_mutex != nullptr) {
    xSemaphoreGive(g_serial_mutex);
  }
  (void)tcp_sent;
}

void SerialWrite(const std::string& text) {
  SerialWriteRaw(reinterpret_cast<const uint8_t*>(text.data()), text.size());
}

void SerialPrintln(const std::string& text = "") {
  SerialWrite(text);
  static const uint8_t kCrLf[] = {'\r', '\n'};
  SerialWriteRaw(kCrLf, sizeof(kCrLf));
}

void SerialPrintf(const char* fmt, ...) {
  char buffer[512];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buffer, sizeof(buffer), fmt, args);
  va_end(args);
  SerialWrite(buffer);
}
