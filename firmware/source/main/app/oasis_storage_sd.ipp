// Run an SDMMC host driver call on core 0 so that its interrupt is allocated
// there, away from the ADC BUSY GPIO interrupt on core 1. The SDMMC ISR can
// mask level-3 interrupts for several microseconds during SD writes, which
// at sample rates >= 100 kHz delays or merges BUSY edges and loses
// conversions. Interrupts must also be freed from the core that allocated
// them, so deinit goes through here as well.
esp_err_t RunSdmmcHostOpOnCore0(esp_err_t (*op)()) {
  struct OpContext {
    esp_err_t (*op)();
    volatile esp_err_t result;
    volatile bool done;
  };
  OpContext ctx = {op, ESP_FAIL, false};

  const BaseType_t created = xTaskCreatePinnedToCore(
      [](void* arg) {
        auto* c = static_cast<OpContext*>(arg);
        c->result = c->op();
        c->done = true;
        vTaskDelete(nullptr);
      },
      "SdHostOp", 4096, &ctx, 10, nullptr, 0);
  if (created != pdPASS) {
    return ESP_ERR_NO_MEM;
  }
  while (!ctx.done) {
    vTaskDelay(pdMS_TO_TICKS(1));
  }
  return ctx.result;
}

esp_err_t EnsureUsbMscDriverInstalled() {
  if (g_usb_msc_driver_installed) {
    return ESP_OK;
  }

  tinyusb_msc_driver_config_t msc_cfg = {};
  msc_cfg.user_flags.auto_mount_off = 1;
  msc_cfg.callback = TinyUsbStorageCallback;

  esp_err_t err = tinyusb_msc_install_driver(&msc_cfg);
  if (err != ESP_OK) {
    SerialPrintf("[OASIS] FATAL ERROR - Failed to initialize USB MSC driver: %s\r\n",
                 esp_err_to_name(err));
    g_boot_failure = true;
    return err;
  }

  err = tinyusb_msc_set_storage_callback(TinyUsbStorageCallback, nullptr);
  if (err != ESP_OK) {
    SerialPrintf("[OASIS] FATAL ERROR - Failed to register USB MSC storage callback: %s\r\n",
                 esp_err_to_name(err));
    g_boot_failure = true;
    return err;
  }

  g_usb_msc_driver_installed = true;
  return ESP_OK;
}

void DestroySdCardStorageLocked(const char* reason) {
  if (g_usb_storage != nullptr) {
    const esp_err_t err = tinyusb_msc_delete_storage(g_usb_storage);
    if (err != ESP_OK) {
      SerialPrintf("[OASIS] WARNING - Failed to remove USB MSC storage (%s): %s\r\n",
                   reason != nullptr ? reason : "unknown",
                   esp_err_to_name(err));
    }
    g_usb_storage = nullptr;
  }

  g_sd_mounted = false;
  g_firmware_update_check_requested.store(false, std::memory_order_release);

  if (g_sd_card != nullptr) {
    sdmmc_host_deinit_slot(SDMMC_HOST_SLOT_1);
    RunSdmmcHostOpOnCore0(&sdmmc_host_deinit);
    std::free(g_sd_card);
    g_sd_card = nullptr;
  }
}

esp_err_t CreateSdCardStorageLocked(const char* reason, bool log_absent) {
  if (g_usb_storage != nullptr && g_sd_card != nullptr) {
    g_sd_mounted = true;
    return ESP_OK;
  }

  if (!IsSdCardDetectAsserted()) {
    if (log_absent) {
      SerialPrintf("[OASIS] WARNING - SD card not detected (%s).\r\n",
                   reason != nullptr ? reason : "unknown");
    }
    return ESP_ERR_NOT_FOUND;
  }

  esp_err_t err = EnsureUsbMscDriverInstalled();
  if (err != ESP_OK) {
    return err;
  }

  sdmmc_host_t host = SDMMC_HOST_DEFAULT();
  host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;

  sdmmc_slot_config_t slot_config = SDMMC_SLOT_CONFIG_DEFAULT();
  slot_config.width = 4;
  slot_config.clk = static_cast<gpio_num_t>(SD_CLK);
  slot_config.cmd = static_cast<gpio_num_t>(SD_CMD);
  slot_config.d0 = static_cast<gpio_num_t>(SD_D0);
  slot_config.d1 = static_cast<gpio_num_t>(SD_D1);
  slot_config.d2 = static_cast<gpio_num_t>(SD_D2);
  slot_config.d3 = static_cast<gpio_num_t>(SD_D3);
  slot_config.flags = 0;

  g_sd_card = static_cast<sdmmc_card_t*>(std::calloc(1, sizeof(sdmmc_card_t)));
  if (g_sd_card == nullptr) {
    SerialPrintln("[OASIS] FATAL ERROR - Failed to allocate SD card handle.");
    g_boot_failure = true;
    return ESP_ERR_NO_MEM;
  }

  bool host_inited = false;
  bool slot_inited = false;

  err = RunSdmmcHostOpOnCore0(&sdmmc_host_init);
  if (err == ESP_OK) {
    host_inited = true;
    err = sdmmc_host_init_slot(host.slot, &slot_config);
  }
  if (err == ESP_OK) {
    slot_inited = true;
    err = sdmmc_card_init(&host, g_sd_card);
  }
  if (err != ESP_OK) {
    SerialPrintf("[OASIS] WARNING - Failed to initialize SD card (%s): %s\r\n",
                 reason != nullptr ? reason : "unknown",
                 esp_err_to_name(err));
    if (slot_inited) {
      sdmmc_host_deinit_slot(host.slot);
    }
    if (host_inited) {
      RunSdmmcHostOpOnCore0(&sdmmc_host_deinit);
    }
    std::free(g_sd_card);
    g_sd_card = nullptr;
    return err;
  }

  tinyusb_msc_storage_config_t storage_cfg = {};
  storage_cfg.medium.card = g_sd_card;
  storage_cfg.fat_fs.base_path = const_cast<char*>(kSdMountPoint);
  storage_cfg.fat_fs.config.format_if_mount_failed = false;
  storage_cfg.fat_fs.config.max_files = 8;
  storage_cfg.fat_fs.config.allocation_unit_size = 16 * 1024;
  storage_cfg.fat_fs.config.disk_status_check_enable = true;
  storage_cfg.fat_fs.config.use_one_fat = false;
  storage_cfg.fat_fs.do_not_format = true;
  storage_cfg.fat_fs.format_flags = 0;
  storage_cfg.mount_point = TINYUSB_MSC_STORAGE_MOUNT_APP;

  err = tinyusb_msc_new_storage_sdmmc(&storage_cfg, &g_usb_storage);
  if (err != ESP_OK) {
    SerialPrintf("[OASIS] WARNING - Failed to initialize USB MSC storage (%s): %s\r\n",
                 reason != nullptr ? reason : "unknown",
                 esp_err_to_name(err));
    sdmmc_host_deinit_slot(host.slot);
    RunSdmmcHostOpOnCore0(&sdmmc_host_deinit);
    std::free(g_sd_card);
    g_sd_card = nullptr;
    return err;
  }

  g_sd_mounted = true;
  if (!IsMountedVolumeExFat()) {
    SerialPrintln("[OASIS] ERROR - SD card must be formatted as exFAT.");
    DestroySdCardStorageLocked("non-exfat");
    return ESP_ERR_INVALID_STATE;
  }

  ClearExFatVolumeDirtyFlag();
  EnsureSdVolumeLabel();
  WriteUsbIdentityFile();

  const uint64_t card_mb =
      g_sd_card->csd.capacity * g_sd_card->csd.sector_size / (1024ULL * 1024ULL);
  SerialPrintf("[OASIS] Detected SD card with %lluMB total capacity (%s).\r\n",
               card_mb,
               reason != nullptr ? reason : "ready");

  return ESP_OK;
}

esp_err_t InitSdCard() {
  SerialPrintln("[OASIS] Initializing SD Card...");

  esp_err_t err = CreateSdCardStorageLocked("boot", true);
  if (err != ESP_OK) {
    SerialPrintln("[OASIS] FATAL ERROR - SD card missing or not formatted as exFAT.");
    g_boot_failure = true;
    g_sd_card_present = false;
    return err;
  }

  g_sd_card_present = true;
  RequestUsbStorageRefresh();
  g_firmware_update_check_requested.store(true, std::memory_order_release);
  return ESP_OK;
}

bool WriteSampleMetafile(const std::string& sample_filename,
                         float t_sample,
                         float f_sample,
                         float trigger_level,
                         uint8_t sync_mode,
                         int n_sample,
                         const std::array<uint8_t, oasis::core::kChannels>& ranges,
                         uint8_t oversampling_factor) {
  if (!EnsureStorageMountedToApp("write-meta")) {
    return false;
  }
  const std::string path = BuildSdPath(sample_filename, ".OASISmeta");
  FILE* file = std::fopen(path.c_str(), "wb");
  if (file == nullptr) {
    SerialPrintf("[OASIS] ERROR - Could not open metadata file: %s\r\n", path.c_str());
    return false;
  }

  std::fprintf(file, "t_sample,%.6f;\n", t_sample);
  std::fprintf(file, "f_sample,%.6f;\n", f_sample);
  std::fprintf(file, "n_sample,%d;\n", n_sample);
  std::fprintf(file, "trigger_level,%.6f;\n", trigger_level);
  std::fprintf(file, "sync_mode,%u;\n", sync_mode);
  std::fprintf(file, "ADC_BITS,%u;\n", g_device_info.adc_bits);

  std::fprintf(file, "VoltageRangIDS");
  for (uint8_t entry : ranges) {
    uint8_t idx = oasis::core::NormalizeRangeIndex(entry);
    std::fprintf(file, ",%d", oasis::core::UserRangeIdFromIndex(idx));
  }
  std::fprintf(file, ";\n");

  std::fprintf(file, "VoltageRanges");
  for (uint8_t entry : ranges) {
    uint8_t idx = oasis::core::NormalizeRangeIndex(entry);
    float voltage = kVoltageRangeIdMap[idx];
    if (voltage >= 10.0f) {
      std::fprintf(file, ",%.1f", voltage);
    } else {
      std::fprintf(file, ",%.2f", voltage);
    }
  }
  std::fprintf(file, ";\n");

  uint8_t os = oversampling_factor <= 8 ? oversampling_factor : 2;
  std::fprintf(file, "OversamplingFactor,x%d;\n", oasis::core::kOversamplingIdMap[os]);
  std::fprintf(file, "DeviceArchitecture,%s;\n", g_device_info.oasis_ver_string.c_str());
  std::fprintf(file, "DeviceName,%s;\n", g_device_info.device_name.c_str());

  if (!FlushAndCloseFile(file, path.c_str())) {
    return false;
  }
  MarkUsbStorageDirty();
  return true;
}

void WritePreTriggerData(const std::string& sample_filename) {
  if (!EnsureStorageMountedToApp("write-pretrigger")) {
    return;
  }
  const std::string path = BuildSdPath(sample_filename + "_PRE", ".OASISraw");
  FILE* file = std::fopen(path.c_str(), "ab");
  if (file == nullptr) {
    return;
  }

  for (int n = 0; n < kPreCacheSize; ++n) {
    int idx = (g_pre_cache_index + 1 + n) % kPreCacheSize;
    std::fwrite(&g_oasis_cache_pre[idx * kBytesPerSample], 1, kBytesPerSample, file);
  }

  if (FlushAndCloseFile(file, path.c_str())) {
    MarkUsbStorageDirty();
  }
}

// Slave side of a triggered synchronized capture: the board recorded the
// whole CONVST stream because only the master knows when the trigger fired.
// The master stops driving CONVST right after storing its post-trigger
// window, so the stream tail is that window: keep the last n_keep samples as
// the main record and the kPreCacheSize samples before them as the _PRE
// file (zero-padded in front when the stream was shorter).
bool TrimContinuousCaptureTail(const std::string& sample_filename, int n_keep) {
  if (!EnsureStorageMountedToApp("trim-continuous")) {
    return false;
  }
  if (n_keep < 0) {
    n_keep = 0;
  }

  const std::string main_path = BuildSdPath(sample_filename, ".OASISraw");
  const std::string trim_path = BuildSdPath(sample_filename + "_TRIM", ".OASISraw");
  const std::string pre_path = BuildSdPath(sample_filename + "_PRE", ".OASISraw");

  FILE* src = std::fopen(main_path.c_str(), "rb");
  if (src == nullptr) {
    return false;
  }
  std::fseek(src, 0, SEEK_END);
  const long total_samples = std::ftell(src) / kBytesPerSample;
  const long keep = total_samples < n_keep ? total_samples : n_keep;
  // The established capture format duplicates the trigger sample: the _PRE
  // file's last entry is the first sample of the main record (the master's
  // pre-trigger ring includes the triggering conversion). Match that here so
  // pre-trigger data lines up sample-for-sample across boards.
  const long pre_end = total_samples - keep + (keep > 0 ? 1 : 0);
  long pre_avail = pre_end > kPreCacheSize ? kPreCacheSize : pre_end;

  constexpr int kChunkSamples = 227;  // ~4 KiB of 18-byte sample frames
  std::vector<uint8_t> buffer(static_cast<size_t>(kChunkSamples) * kBytesPerSample);

  auto copy_samples = [&](FILE* dst, long first_sample, long count) {
    if (std::fseek(src, first_sample * static_cast<long>(kBytesPerSample), SEEK_SET) != 0) {
      return false;
    }
    while (count > 0) {
      const long batch = count < kChunkSamples ? count : kChunkSamples;
      const size_t batch_bytes = static_cast<size_t>(batch) * kBytesPerSample;
      if (std::fread(buffer.data(), 1, batch_bytes, src) != batch_bytes) {
        return false;
      }
      if (std::fwrite(buffer.data(), 1, batch_bytes, dst) != batch_bytes) {
        return false;
      }
      count -= batch;
    }
    return true;
  };

  bool ok = true;
  FILE* pre = std::fopen(pre_path.c_str(), "wb");
  if (pre == nullptr) {
    std::fclose(src);
    return false;
  }
  std::memset(buffer.data(), 0, buffer.size());
  long zero_left = kPreCacheSize - pre_avail;
  while (ok && zero_left > 0) {
    const long batch = zero_left < kChunkSamples ? zero_left : kChunkSamples;
    const size_t batch_bytes = static_cast<size_t>(batch) * kBytesPerSample;
    ok = std::fwrite(buffer.data(), 1, batch_bytes, pre) == batch_bytes;
    zero_left -= batch;
  }
  if (ok) {
    ok = copy_samples(pre, pre_end - pre_avail, pre_avail);
  }
  if (!FlushAndCloseFile(pre, pre_path.c_str())) {
    ok = false;
  }

  if (ok) {
    FILE* dst = std::fopen(trim_path.c_str(), "wb");
    if (dst == nullptr) {
      ok = false;
    } else {
      ok = copy_samples(dst, total_samples - keep, keep);
      if (!FlushAndCloseFile(dst, trim_path.c_str())) {
        ok = false;
      }
    }
  }
  std::fclose(src);

  if (ok) {
    ok = std::remove(main_path.c_str()) == 0 &&
         std::rename(trim_path.c_str(), main_path.c_str()) == 0;
  }
  if (!ok) {
    std::remove(trim_path.c_str());
  } else {
    MarkUsbStorageDirty();
  }
  return ok;
}

std::string NextAvailableFilename(const std::string& prefix, int& counter) {
  auto exists = [&](const std::string& basename) {
    return PathExists(BuildSdPath(basename, ".OASISmeta")) ||
           PathExists(BuildSdPath(basename, ".OASISraw"));
  };
  return oasis::core::NextAvailableFilename(prefix, counter, exists);
}
