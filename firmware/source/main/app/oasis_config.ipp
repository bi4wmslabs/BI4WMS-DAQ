std::string OASISVersionString(uint8_t ver) {
  switch (ver) {
    case 0:
      return "Original OASIS";
    case 1:
      return "OASIS-UROS";
    case 2:
      return "OASIS-ERIS";
    default:
      return "Unknown";
  }
}

void RebuildApSsid() {
  // Custom AP SSID: fixed BI4WMS prefix plus the per-board device name so
  // multiple boards can be told apart. Password stays "Vibration".
  // ESP-IDF caps softAP SSID at 32 bytes; prefix is 11 bytes, so keep at most
  // 21 bytes of the device name.
  std::snprintf(g_device_info.ap_ssid, sizeof(g_device_info.ap_ssid),
                "BI4WMS-DAQ-%.21s", g_device_info.device_name.c_str());
}

void SaveDeviceInfoNvs() {
  nvs_handle_t handle;
  if (nvs_open("oasis_cfg", NVS_READWRITE, &handle) != ESP_OK) {
    return;
  }
  nvs_set_u8(handle, "mute", static_cast<uint8_t>(g_device_info.mute));
  // Custom build uses a fresh key so a stale "wifi"=0 written by stock
  // firmware cannot keep the AP off after upgrading to this build.
  nvs_set_u8(handle, "wifi2", static_cast<uint8_t>(g_device_info.wifi_enabled));
  nvs_set_u8(handle, "ver", g_device_info.oasis_ver);
  nvs_set_u8(handle, "hwmaj", g_device_info.hw_major);
  nvs_set_u8(handle, "hwmin", g_device_info.hw_minor);
  nvs_set_u8(handle, "adcb", g_device_info.adc_bits);
  nvs_set_u8(handle, "fteds", g_device_info.f_teds);
  nvs_set_u8(handle, "fwss", g_device_info.f_wss);
  nvs_set_str(handle, "name", g_device_info.device_name.c_str());
  nvs_commit(handle);
  nvs_close(handle);
}

void SaveSamplingParams() {
  SamplingBlob blob{};
  blob.t_sample = g_sampling_params.t_sample;
  blob.f_sample = g_sampling_params.f_sample;
  blob.trigger_mode = static_cast<uint8_t>(g_sampling_params.trigger_mode);
  blob.trigger_level = g_sampling_params.trigger_level;
  blob.sync_mode = g_sampling_params.sync_mode;
  blob.oversampling_factor = g_sampling_params.oversampling_factor;
  for (std::size_t i = 0; i < oasis::core::kChannels; ++i) {
    blob.voltage_ranges[i] = g_sampling_params.voltage_ranges[i];
  }

  nvs_handle_t handle;
  if (nvs_open("sample_cfg", NVS_READWRITE, &handle) != ESP_OK) {
    return;
  }
  nvs_set_blob(handle, "params", &blob, sizeof(blob));
  nvs_commit(handle);
  nvs_close(handle);
}

void LoadSamplingParams() {
  g_sampling_params = oasis::core::DefaultSamplingParams();

  nvs_handle_t handle;
  if (nvs_open("sample_cfg", NVS_READONLY, &handle) != ESP_OK) {
    SaveSamplingParams();
    return;
  }

  SamplingBlob blob{};
  size_t size = sizeof(blob);
  if (nvs_get_blob(handle, "params", &blob, &size) == ESP_OK && size == sizeof(blob)) {
    g_sampling_params.t_sample = blob.t_sample;
    g_sampling_params.f_sample = blob.f_sample;
    g_sampling_params.trigger_mode = blob.trigger_mode != 0;
    g_sampling_params.trigger_level = blob.trigger_level;
    g_sampling_params.sync_mode = blob.sync_mode;
    g_sampling_params.oversampling_factor = blob.oversampling_factor <= 8 ? blob.oversampling_factor : 2;
    for (std::size_t i = 0; i < oasis::core::kChannels; ++i) {
      uint8_t v = blob.voltage_ranges[i];
      if (v < 1 || v > 5) {
        v = 5;
      }
      g_sampling_params.voltage_ranges[i] = v;
    }
  } else {
    SaveSamplingParams();
  }

  nvs_close(handle);
}

void LoadDeviceInfo() {
  g_device_info = DeviceInfo{};

  nvs_handle_t handle;
  if (nvs_open("oasis_cfg", NVS_READONLY, &handle) != ESP_OK) {
    g_device_info.oasis_ver_string = OASISVersionString(g_device_info.oasis_ver);
    RebuildApSsid();
    SaveDeviceInfoNvs();
    return;
  }

  uint8_t value = 0;
  if (nvs_get_u8(handle, "mute", &value) == ESP_OK) {
    g_device_info.mute = value != 0;
  }
  // Read the custom-build key only. If absent (fresh board or stock firmware
  // previously used), wifi_enabled keeps the true default from DeviceInfo.
  if (nvs_get_u8(handle, "wifi2", &value) == ESP_OK) {
    g_device_info.wifi_enabled = value != 0;
  }
  if (nvs_get_u8(handle, "ver", &value) == ESP_OK) {
    g_device_info.oasis_ver = value;
  }
  if (nvs_get_u8(handle, "hwmaj", &value) == ESP_OK) {
    g_device_info.hw_major = value;
  }
  if (nvs_get_u8(handle, "hwmin", &value) == ESP_OK) {
    g_device_info.hw_minor = value;
  }
  if (nvs_get_u8(handle, "adcb", &value) == ESP_OK) {
    g_device_info.adc_bits = value;
  }
  if (nvs_get_u8(handle, "fteds", &value) == ESP_OK) {
    g_device_info.f_teds = value;
  }
  if (nvs_get_u8(handle, "fwss", &value) == ESP_OK) {
    g_device_info.f_wss = value;
  }

  size_t name_len = 0;
  if (nvs_get_str(handle, "name", nullptr, &name_len) == ESP_OK && name_len > 0) {
    std::string name(name_len, '\0');
    if (nvs_get_str(handle, "name", name.data(), &name_len) == ESP_OK) {
      if (!name.empty() && name.back() == '\0') {
        name.pop_back();
      }
      if (!name.empty()) {
        g_device_info.device_name = name;
      }
    }
  }

  nvs_close(handle);

  g_device_info.oasis_ver_string = OASISVersionString(g_device_info.oasis_ver);
  RebuildApSsid();
}

void PrintRawDeviceInfo() {
  SerialPrintf("%u.%u;%s;%u;%u;%u;%s;%s;\r\n", g_device_info.hw_major, g_device_info.hw_minor,
               g_device_info.fw_version.c_str(), g_device_info.adc_bits, g_device_info.f_teds,
               g_device_info.f_wss, g_device_info.device_name.c_str(),
               g_device_info.oasis_ver_string.c_str());
}

void PrintFormattedDeviceInfo() {
  SerialPrintln("--------------------------------------------------------------------------");
  SerialPrintln("                          OASIS Device Information                        ");
  SerialPrintln("--------------------------------------------------------------------------");
  SerialPrintf("[OASIS] Device Architecture is %s (ID %u)\r\n",
               g_device_info.oasis_ver_string.c_str(), g_device_info.oasis_ver);
  SerialPrintf("[OASIS] Device Hardware Version is %u.%u\r\n", g_device_info.hw_major,
               g_device_info.hw_minor);
  SerialPrintf("[OASIS] Device Firmware Version is %s\r\n", g_device_info.fw_version.c_str());
  SerialPrintf("[OASIS] ADC resolution: %u\r\n", g_device_info.adc_bits);
  SerialPrintf("[OASIS] TEDS module installed (1=yes, 0=no): %u\r\n", g_device_info.f_teds);
  SerialPrintf("[OASIS] WSS module installed (1=yes, 0=no): %u\r\n", g_device_info.f_wss);
  SerialPrintf("[OASIS] Device name: %s\r\n", g_device_info.device_name.c_str());
  SerialPrintf("[OASIS] Current device configuration: MUTE: %d, WIFI_EN: %d\r\n",
               g_device_info.mute ? 1 : 0, g_device_info.wifi_enabled ? 1 : 0);
  SerialPrintln("--------------------------------------------------------------------------");
  SerialPrintln();
}

bool ParseDeviceInfoByte(const std::string& text,
                         const char* field,
                         uint8_t* out,
                         std::string* error) {
  if (out == nullptr) {
    return false;
  }

  const std::string trimmed = Trim(text);
  if (trimmed.empty()) {
    if (error != nullptr) {
      *error = std::string(field) + " is required";
    }
    return false;
  }

  char* end = nullptr;
  long value = std::strtol(trimmed.c_str(), &end, 10);
  if (end == trimmed.c_str() || *end != '\0' || value < 0 || value > 255) {
    if (error != nullptr) {
      *error = std::string(field) + " must be an integer from 0 to 255";
    }
    return false;
  }

  *out = static_cast<uint8_t>(value);
  return true;
}

bool ApplyDeviceInfoArgs(const std::vector<std::string>& args, std::string* error) {
  if (args.size() != 7) {
    if (error != nullptr) {
      *error =
          "expected 7 parameters: architecture_id,hw_major,hw_minor,adc_bits,teds,wss,device_name";
    }
    return false;
  }

  DeviceInfo next = g_device_info;
  if (!ParseDeviceInfoByte(args[0], "architecture_id", &next.oasis_ver, error) ||
      !ParseDeviceInfoByte(args[1], "hw_major", &next.hw_major, error) ||
      !ParseDeviceInfoByte(args[2], "hw_minor", &next.hw_minor, error) ||
      !ParseDeviceInfoByte(args[3], "adc_bits", &next.adc_bits, error) ||
      !ParseDeviceInfoByte(args[4], "teds", &next.f_teds, error) ||
      !ParseDeviceInfoByte(args[5], "wss", &next.f_wss, error)) {
    return false;
  }

  if (next.oasis_ver > 2) {
    if (error != nullptr) {
      *error = "architecture_id must be 0, 1, or 2";
    }
    return false;
  }
  if (next.f_teds > 1 || next.f_wss > 1) {
    if (error != nullptr) {
      *error = "teds and wss must be 0 or 1";
    }
    return false;
  }

  std::string name = Trim(args[6]);
  if (name.empty()) {
    if (error != nullptr) {
      *error = "device_name is required";
    }
    return false;
  }
  if (name.size() > 24) {
    name.resize(24);
  }

  next.device_name = name;
  next.oasis_ver_string = OASISVersionString(next.oasis_ver);
  g_device_info = next;
  RebuildApSsid();
  SaveDeviceInfoNvs();
  return true;
}
