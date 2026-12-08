bool PathExists(const std::string& path) {
  if (!EnsureStorageMountedToApp("stat")) {
    return false;
  }
  struct stat st {};
  return ::stat(path.c_str(), &st) == 0;
}

bool RemoveFileIfExists(const std::string& path) {
  if (!PathExists(path)) {
    return true;
  }
  if (::unlink(path.c_str()) == 0) {
    MarkUsbStorageDirty();
    return true;
  }
  return false;
}

std::string BuildSdPath(const std::string& basename, const char* ext) {
  return std::string(kSdMountPoint) + "/" + basename + ext;
}

std::string BuildSdRootPath(const char* filename) {
  return std::string(kSdMountPoint) + "/" + filename;
}

std::string BuildFirmwareUpdatePath(const char* filename) {
  return std::string(kSdMountPoint) + "/" + filename;
}

bool IsStorageMountedToApp() {
  if (g_usb_storage == nullptr) {
    return g_sd_mounted;
  }

  tinyusb_msc_mount_point_t mount_point = TINYUSB_MSC_STORAGE_MOUNT_USB;
  if (tinyusb_msc_get_storage_mount_point(g_usb_storage, &mount_point) != ESP_OK) {
    return false;
  }
  return mount_point == TINYUSB_MSC_STORAGE_MOUNT_APP;
}

bool IsStorageMountedToUsb() {
  if (g_usb_storage == nullptr) {
    return !g_sd_mounted;
  }

  tinyusb_msc_mount_point_t mount_point = TINYUSB_MSC_STORAGE_MOUNT_APP;
  if (tinyusb_msc_get_storage_mount_point(g_usb_storage, &mount_point) != ESP_OK) {
    return false;
  }
  return mount_point == TINYUSB_MSC_STORAGE_MOUNT_USB;
}

bool RenameFileWithOverwrite(const std::string& from, const std::string& to) {
  if (!RemoveFileIfExists(to)) {
    return false;
  }
  if (::rename(from.c_str(), to.c_str()) == 0) {
    MarkUsbStorageDirty();
    return true;
  }
  return false;
}

bool FlushAndCloseFile(FILE* file, const char* log_path = nullptr) {
  if (file == nullptr) {
    return false;
  }

  bool ok = true;
  if (std::fflush(file) != 0) {
    ok = false;
  }

  const int fd = fileno(file);
  if (fd >= 0 && ::fsync(fd) != 0) {
    ok = false;
  }

  if (std::fclose(file) != 0) {
    ok = false;
  }

  if (!ok && log_path != nullptr) {
    SerialPrintf("[OASIS] WARNING - Could not fully flush %s to SD card.\r\n", log_path);
  }
  return ok;
}

bool GetMountedFatFsInfo(BYTE* fs_type, LBA_t* volume_base_sector) {
  FF_DIR dir = {};
  const FRESULT result = f_opendir(&dir, "0:/");
  if (result != FR_OK) {
    SerialPrintf("[OASIS] ERROR - Could not inspect SD filesystem: %d\r\n",
                 static_cast<int>(result));
    return false;
  }

  FATFS* fs = dir.obj.fs;
  if (fs == nullptr) {
    f_closedir(&dir);
    SerialPrintln("[OASIS] ERROR - SD filesystem object is unavailable.");
    return false;
  }

  if (fs_type != nullptr) {
    *fs_type = fs->fs_type;
  }
  if (volume_base_sector != nullptr) {
    *volume_base_sector = fs->volbase;
  }
  f_closedir(&dir);
  return true;
}

bool IsMountedVolumeExFat() {
  BYTE fs_type = 0;
  if (!GetMountedFatFsInfo(&fs_type, nullptr)) {
    return false;
  }
  return fs_type == FS_EXFAT;
}

bool ClearExFatVolumeDirtyFlag() {
  if (g_sd_card == nullptr || !IsStorageMountedToApp()) {
    return false;
  }

  BYTE fs_type = 0;
  LBA_t volume_base_sector = 0;
  if (!GetMountedFatFsInfo(&fs_type, &volume_base_sector) || fs_type != FS_EXFAT) {
    return false;
  }

  const uint16_t kExFatDirtyMask = 0x0002;
  const size_t sector_size = g_sd_card->csd.sector_size;
  if (sector_size != 512) {
    SerialPrintf("[OASIS] WARNING - Cannot clear exFAT dirty flag on %u-byte sectors.\r\n",
                 static_cast<unsigned>(sector_size));
    return false;
  }

  std::array<uint8_t, 512> sector = {};
  auto clear_sector = [&](LBA_t lba) -> bool {
    esp_err_t err = sdmmc_read_sectors(g_sd_card, sector.data(), lba, 1);
    if (err != ESP_OK) {
      SerialPrintf("[OASIS] WARNING - Could not read exFAT boot sector %llu: %s\r\n",
                   static_cast<unsigned long long>(lba),
                   esp_err_to_name(err));
      return false;
    }
    if (std::memcmp(sector.data() + 3, "EXFAT   ", 8) != 0) {
      return false;
    }

    uint16_t flags = static_cast<uint16_t>(sector[106] | (sector[107] << 8));
    if ((flags & kExFatDirtyMask) == 0) {
      return true;
    }
    flags = static_cast<uint16_t>(flags & ~kExFatDirtyMask);
    sector[106] = static_cast<uint8_t>(flags & 0xFF);
    sector[107] = static_cast<uint8_t>((flags >> 8) & 0xFF);

    err = sdmmc_write_sectors(g_sd_card, sector.data(), lba, 1);
    if (err != ESP_OK) {
      SerialPrintf("[OASIS] WARNING - Could not write exFAT boot sector %llu: %s\r\n",
                   static_cast<unsigned long long>(lba),
                   esp_err_to_name(err));
      return false;
    }
    return true;
  };

  const bool primary_ok = clear_sector(volume_base_sector);
  const bool backup_ok = clear_sector(volume_base_sector + 12);
  return primary_ok || backup_ok;
}

bool WriteUsbIdentityFile() {
  InitUsbDescriptorStrings();

  const std::string path = BuildSdRootPath(kUsbIdentityFilename);
  FILE* file = std::fopen(path.c_str(), "wb");
  if (file == nullptr) {
    SerialPrintf("[OASIS] WARNING - Could not create %s.\r\n", kUsbIdentityFilename);
    return false;
  }

  std::fprintf(file, "SERIAL=%s\n", g_usb_serial_string.c_str());
  std::fprintf(file, "MSC_NAME=%s\n", g_usb_msc_string.c_str());
  std::fprintf(file, "VOLUME=%s\n", g_usb_volume_label.c_str());
  std::fprintf(file, "FW=%s\n", kFirmwareVersion);
  std::fprintf(file, "PROTO=PV1\n");

  if (!FlushAndCloseFile(file, kUsbIdentityFilename)) {
    SerialPrintf("[OASIS] WARNING - Could not finalize %s.\r\n", kUsbIdentityFilename);
    return false;
  }
  return true;
}

void TinyUsbStorageCallback(tinyusb_msc_storage_handle_t,
                            tinyusb_msc_event_t* event,
                            void*) {
  if (event == nullptr) {
    return;
  }

  switch (event->id) {
    case TINYUSB_MSC_EVENT_MOUNT_COMPLETE:
      g_sd_mounted = event->mount_point == TINYUSB_MSC_STORAGE_MOUNT_APP;
      if (event->mount_point == TINYUSB_MSC_STORAGE_MOUNT_USB &&
          g_usb_storage_dirty.load(std::memory_order_acquire)) {
        if (g_usb_host_attached.load(std::memory_order_acquire)) {
          ScheduleUsbReconnectForStorageRefresh();
        } else {
          g_usb_storage_dirty.store(false, std::memory_order_release);
        }
      }
      if (event->mount_point == TINYUSB_MSC_STORAGE_MOUNT_APP &&
          !g_internal_app_mount_in_progress.load(std::memory_order_acquire)) {
        g_firmware_update_check_requested.store(true, std::memory_order_release);
      }
      break;
    case TINYUSB_MSC_EVENT_MOUNT_FAILED:
      SerialPrintln("[OASIS] ERROR - USB MSC mount transition failed.");
      break;
    case TINYUSB_MSC_EVENT_FORMAT_REQUIRED:
      SerialPrintln("[OASIS] ERROR - USB MSC storage requires formatting.");
      break;
    default:
      break;
  }
}

bool ApplyFirmwareUpdateFromSd() {
  const std::string firmware_path = BuildFirmwareUpdatePath(kFirmwareDropFilename);
  struct stat st {};
  if (::stat(firmware_path.c_str(), &st) != 0 || st.st_size <= 0) {
    return false;
  }

  FILE* file = std::fopen(firmware_path.c_str(), "rb");
  if (file == nullptr) {
    SerialPrintf("[OASIS] ERROR - Could not open %s for firmware update.\r\n",
                 firmware_path.c_str());
    return false;
  }

  constexpr std::size_t kHeaderSize =
      sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t);
  std::array<uint8_t, kHeaderSize> header = {};
  const size_t header_len = std::fread(header.data(), 1, header.size(), file);
  if (header_len != header.size()) {
    SerialPrintln("[OASIS] ERROR - firmware.bin is too small to be a valid ESP-IDF image.");
    std::fclose(file);
    return false;
  }

  const auto* new_app_desc = reinterpret_cast<const esp_app_desc_t*>(
      header.data() + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t));
  const esp_partition_t* running_partition = esp_ota_get_running_partition();
  esp_app_desc_t running_app_desc = {};
  if (running_partition != nullptr &&
      esp_ota_get_partition_description(running_partition, &running_app_desc) == ESP_OK) {
    SerialPrintf("[OASIS] Firmware update: current=%s new=%s\r\n",
                 running_app_desc.version,
                 new_app_desc->version);
  } else {
    SerialPrintf("[OASIS] Firmware update: new=%s\r\n", new_app_desc->version);
  }

  const esp_partition_t* update_partition = esp_ota_get_next_update_partition(nullptr);
  if (update_partition == nullptr) {
    SerialPrintln("[OASIS] ERROR - No OTA partition available for firmware update.");
    std::fclose(file);
    return false;
  }

  esp_ota_handle_t ota_handle = 0;
  esp_err_t err = esp_ota_begin(update_partition, static_cast<size_t>(st.st_size), &ota_handle);
  if (err != ESP_OK) {
    SerialPrintf("[OASIS] ERROR - esp_ota_begin failed: %s\r\n", esp_err_to_name(err));
    std::fclose(file);
    return false;
  }

  std::size_t written = 0;
  bool success = true;
  err = esp_ota_write(ota_handle, header.data(), header.size());
  if (err != ESP_OK) {
    SerialPrintf("[OASIS] ERROR - esp_ota_write(header) failed: %s\r\n", esp_err_to_name(err));
    success = false;
  } else {
    written = header.size();
  }

  std::array<uint8_t, kFirmwareUpdateChunkSize> buffer = {};
  while (success) {
    const size_t read_len = std::fread(buffer.data(), 1, buffer.size(), file);
    if (read_len == 0) {
      break;
    }

    err = esp_ota_write(ota_handle, buffer.data(), read_len);
    if (err != ESP_OK) {
      SerialPrintf("[OASIS] ERROR - esp_ota_write failed after %u bytes: %s\r\n",
                   static_cast<unsigned>(written),
                   esp_err_to_name(err));
      success = false;
      break;
    }
    written += read_len;
  }

  if (std::ferror(file) != 0) {
    SerialPrintln("[OASIS] ERROR - Failed while reading firmware.bin from SD card.");
    success = false;
  }
  std::fclose(file);

  if (!success) {
    esp_ota_abort(ota_handle);
    RenameFileWithOverwrite(firmware_path, BuildFirmwareUpdatePath(kFirmwareFailedFilename));
    return false;
  }

  err = esp_ota_end(ota_handle);
  if (err != ESP_OK) {
    if (err == ESP_ERR_OTA_VALIDATE_FAILED) {
      SerialPrintln("[OASIS] ERROR - firmware.bin validation failed.");
    } else {
      SerialPrintf("[OASIS] ERROR - esp_ota_end failed: %s\r\n", esp_err_to_name(err));
    }
    RenameFileWithOverwrite(firmware_path, BuildFirmwareUpdatePath(kFirmwareFailedFilename));
    return false;
  }

  err = esp_ota_set_boot_partition(update_partition);
  if (err != ESP_OK) {
    SerialPrintf("[OASIS] ERROR - esp_ota_set_boot_partition failed: %s\r\n",
                 esp_err_to_name(err));
    RenameFileWithOverwrite(firmware_path, BuildFirmwareUpdatePath(kFirmwareFailedFilename));
    return false;
  }

  if (!RenameFileWithOverwrite(firmware_path, BuildFirmwareUpdatePath(kFirmwareAppliedFilename))) {
    SerialPrintln("[OASIS] WARN - Could not rename firmware.bin after successful update.");
  }

  SerialPrintf("[OASIS] Firmware update staged successfully (%u bytes). Restarting...\r\n",
               static_cast<unsigned>(written));
  return true;
}

void ProcessPendingFirmwareUpdate() {
  if (!g_firmware_update_check_requested.load(std::memory_order_acquire) ||
      g_firmware_update_in_progress.load(std::memory_order_acquire)) {
    return;
  }
  if (!IsStorageMountedToApp()) {
    return;
  }
  if (!AcquireSamplingMutex()) {
    return;
  }

  g_firmware_update_check_requested.store(false, std::memory_order_release);
  g_firmware_update_in_progress.store(true, std::memory_order_release);

  const bool should_restart = ApplyFirmwareUpdateFromSd();

  g_firmware_update_in_progress.store(false, std::memory_order_release);
  ReleaseSamplingMutex();

  if (should_restart) {
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
  }
}

void PollSdCardHotplug() {
  const bool raw_present = IsSdCardDetectAsserted();
  const int64_t now_us = esp_timer_get_time();

  if (!g_sd_card_presence_known) {
    g_sd_cd_raw_present = raw_present;
    g_sd_cd_last_change_us = now_us;
    g_sd_card_presence_known = true;
    g_sd_card_present = raw_present && g_usb_storage != nullptr;
    return;
  }

  if (raw_present != g_sd_cd_raw_present) {
    g_sd_cd_raw_present = raw_present;
    g_sd_cd_last_change_us = now_us;
    return;
  }

  if ((now_us - g_sd_cd_last_change_us) < kSdHotplugDebounceUs ||
      raw_present == g_sd_card_present) {
    return;
  }
  if (!IsSdHotplugIdle()) {
    return;
  }

  if (g_storage_mutex != nullptr) {
    xSemaphoreTake(g_storage_mutex, portMAX_DELAY);
  }

  if (!raw_present) {
    DestroySdCardStorageLocked("hotplug-remove");
    g_sd_card_present = false;
    g_usb_storage_dirty.store(true, std::memory_order_release);
    ScheduleUsbReconnectForStorageRefresh();
    SerialPrintln("[OASIS] SD card removed.");
  } else {
    const esp_err_t err = CreateSdCardStorageLocked("hotplug-insert", true);
    if (err == ESP_OK) {
      g_sd_card_present = true;
      MarkUsbStorageDirty();
      RequestUsbStorageRefresh();
      g_firmware_update_check_requested.store(true, std::memory_order_release);
      SerialPrintln("[OASIS] SD card inserted.");
    }
  }

  if (g_storage_mutex != nullptr) {
    xSemaphoreGive(g_storage_mutex);
  }
}

bool SetStorageMountPointLocked(tinyusb_msc_mount_point_t target, const char* reason) {
  if (g_usb_storage == nullptr) {
    return g_sd_mounted;
  }

  tinyusb_msc_mount_point_t current = TINYUSB_MSC_STORAGE_MOUNT_APP;
  esp_err_t err = tinyusb_msc_get_storage_mount_point(g_usb_storage, &current);
  if (err != ESP_OK) {
    SerialPrintf("[OASIS] ERROR - Could not query USB MSC mount state: %s\r\n",
                 esp_err_to_name(err));
    return false;
  }
  if (current == target) {
    g_sd_mounted = target == TINYUSB_MSC_STORAGE_MOUNT_APP;
    return true;
  }

  if (target == TINYUSB_MSC_STORAGE_MOUNT_USB && current == TINYUSB_MSC_STORAGE_MOUNT_APP) {
    ClearExFatVolumeDirtyFlag();
  }

  if (target == TINYUSB_MSC_STORAGE_MOUNT_APP) {
    g_internal_app_mount_in_progress.store(true, std::memory_order_release);
  }
  err = tinyusb_msc_set_storage_mount_point(g_usb_storage, target);
  if (target == TINYUSB_MSC_STORAGE_MOUNT_APP) {
    g_internal_app_mount_in_progress.store(false, std::memory_order_release);
  }
  if (err != ESP_OK) {
    SerialPrintf("[OASIS] ERROR - Could not switch SD ownership to %s (%s): %s\r\n",
                 target == TINYUSB_MSC_STORAGE_MOUNT_APP ? "app" : "USB",
                 reason != nullptr ? reason : "unknown", esp_err_to_name(err));
    return false;
  }

  const int64_t deadline_us = esp_timer_get_time() + 2000000LL;
  while (esp_timer_get_time() < deadline_us) {
    tinyusb_msc_mount_point_t observed = current;
    if (tinyusb_msc_get_storage_mount_point(g_usb_storage, &observed) == ESP_OK &&
        observed == target) {
      const bool ready = target == TINYUSB_MSC_STORAGE_MOUNT_APP ? g_sd_mounted : !g_sd_mounted;
      if (ready) {
        break;
      }
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }

  tinyusb_msc_mount_point_t final_state = current;
  if (tinyusb_msc_get_storage_mount_point(g_usb_storage, &final_state) != ESP_OK ||
      final_state != target ||
      (target == TINYUSB_MSC_STORAGE_MOUNT_APP && !g_sd_mounted) ||
      (target == TINYUSB_MSC_STORAGE_MOUNT_USB && g_sd_mounted)) {
    SerialPrintf("[OASIS] ERROR - Timed out waiting for SD ownership switch to %s (%s).\r\n",
                 target == TINYUSB_MSC_STORAGE_MOUNT_APP ? "app" : "USB",
                 reason != nullptr ? reason : "unknown");
    return false;
  }

  SerialPrintf("[OASIS] USB MSC storage now owned by %s (%s).\r\n",
               target == TINYUSB_MSC_STORAGE_MOUNT_APP ? "app" : "USB",
               reason != nullptr ? reason : "state-change");
  g_sd_mounted = target == TINYUSB_MSC_STORAGE_MOUNT_APP;
  return true;
}

bool EnsureStorageMountedToApp(const char* reason) {
  if (g_storage_mutex != nullptr) {
    xSemaphoreTake(g_storage_mutex, portMAX_DELAY);
  }
  const bool ok = SetStorageMountPointLocked(TINYUSB_MSC_STORAGE_MOUNT_APP, reason);
  if (g_storage_mutex != nullptr) {
    xSemaphoreGive(g_storage_mutex);
  }
  return ok;
}

void MaybeExposeStorageToUsb(const char* reason) {
  if (!g_usb_host_attached.load(std::memory_order_acquire) || g_usb_storage == nullptr) {
    return;
  }
  if (g_firmware_update_check_requested.load(std::memory_order_acquire) ||
      g_firmware_update_in_progress.load(std::memory_order_acquire) || IsCaptureStorageBusy()) {
    return;
  }

  if (g_sampling_mutex != nullptr) {
    if (xSemaphoreTake(g_sampling_mutex, 0) != pdTRUE) {
      return;
    }
    xSemaphoreGive(g_sampling_mutex);
  }

  if (g_storage_mutex != nullptr) {
    xSemaphoreTake(g_storage_mutex, portMAX_DELAY);
  }
  SetStorageMountPointLocked(TINYUSB_MSC_STORAGE_MOUNT_USB, reason);
  if (g_storage_mutex != nullptr) {
    xSemaphoreGive(g_storage_mutex);
  }
}

void ProcessUsbStorageRefresh() {
  if (!g_usb_storage_refresh_requested.load(std::memory_order_acquire) ||
      g_usb_storage == nullptr) {
    return;
  }
  if (g_firmware_update_check_requested.load(std::memory_order_acquire) ||
      g_firmware_update_in_progress.load(std::memory_order_acquire) || IsCaptureStorageBusy()) {
    return;
  }

  if (!g_usb_host_attached.load(std::memory_order_acquire)) {
    if (EnsureStorageMountedToApp("usb-detach")) {
      g_usb_storage_refresh_requested.store(false, std::memory_order_release);
    }
    return;
  }

  if (g_sampling_mutex != nullptr && xSemaphoreTake(g_sampling_mutex, 0) != pdTRUE) {
    return;
  }
  if (g_sampling_mutex != nullptr) {
    xSemaphoreGive(g_sampling_mutex);
  }

  MaybeExposeStorageToUsb("usb-idle");
  g_usb_storage_refresh_requested.store(false, std::memory_order_release);
}

void ProcessUsbReconnect() {
  if (!g_usb_host_attached.load(std::memory_order_acquire)) {
    g_usb_reconnect_state.store(static_cast<int>(UsbReconnectState::kIdle),
                                std::memory_order_release);
    g_usb_reconnect_due_us.store(0, std::memory_order_release);
    return;
  }
  if (g_firmware_update_check_requested.load(std::memory_order_acquire) ||
      g_firmware_update_in_progress.load(std::memory_order_acquire) || IsCaptureStorageBusy()) {
    return;
  }

  const UsbReconnectState state =
      static_cast<UsbReconnectState>(g_usb_reconnect_state.load(std::memory_order_acquire));
  if (state == UsbReconnectState::kIdle) {
    return;
  }
  if (g_usb_storage != nullptr && !IsStorageMountedToUsb()) {
    return;
  }

  if (g_sampling_mutex != nullptr && xSemaphoreTake(g_sampling_mutex, 0) != pdTRUE) {
    return;
  }
  if (g_sampling_mutex != nullptr) {
    xSemaphoreGive(g_sampling_mutex);
  }

  const int64_t due_us = g_usb_reconnect_due_us.load(std::memory_order_acquire);
  if (due_us != 0 && esp_timer_get_time() < due_us) {
    return;
  }

  if (state == UsbReconnectState::kDisconnectPending) {
    tinyusb_cdcacm_write_flush(kUsbCdcPort, pdMS_TO_TICKS(50));
    if (!tud_disconnect()) {
      SerialPrintln("[OASIS] WARNING - USB disconnect request failed.");
      g_usb_reconnect_state.store(static_cast<int>(UsbReconnectState::kIdle),
                                  std::memory_order_release);
      g_usb_reconnect_due_us.store(0, std::memory_order_release);
      g_usb_storage_dirty.store(false, std::memory_order_release);
      return;
    }
    g_usb_reconnect_due_us.store(esp_timer_get_time() + kUsbReconnectPulseUs,
                                 std::memory_order_release);
    g_usb_reconnect_state.store(static_cast<int>(UsbReconnectState::kConnectPending),
                                std::memory_order_release);
    return;
  }

  if (!tud_connect()) {
    SerialPrintln("[OASIS] WARNING - USB reconnect request failed.");
  }
  g_usb_storage_dirty.store(false, std::memory_order_release);
  g_usb_reconnect_state.store(static_cast<int>(UsbReconnectState::kIdle),
                              std::memory_order_release);
  g_usb_reconnect_due_us.store(0, std::memory_order_release);
}
