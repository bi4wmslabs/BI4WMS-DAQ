bool EnablePwm(float f_sample) {
  if (f_sample <= 0.0f) {
    return false;
  }

  const uint32_t target_freq_hz = static_cast<uint32_t>(f_sample);
  if (target_freq_hz == 0U) {
    return false;
  }

  ledc_timer_config_t timer_cfg = {
      .speed_mode = kLedcMode,
      .duty_resolution = LEDC_TIMER_9_BIT,
      .timer_num = kConvstTimer,
      .freq_hz = target_freq_hz,
      .clk_cfg = LEDC_AUTO_CLK,
      .deconfigure = false,
  };
  if (ledc_timer_config(&timer_cfg) != ESP_OK) {
    return false;
  }

  if (!g_convst_pwm_initialized) {
    ledc_channel_config_t channel_cfg = {
        .gpio_num = ADC_CONVST,
        .speed_mode = kLedcMode,
        .channel = kConvstChannel,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = kConvstTimer,
        .duty = 0,
        .hpoint = 0,
        .sleep_mode = LEDC_SLEEP_MODE_NO_ALIVE_NO_PD,
        .flags = {
            .output_invert = 0,
        },
        .deconfigure = false,
    };
    if (ledc_channel_config(&channel_cfg) != ESP_OK) {
      return false;
    }
    g_convst_pwm_initialized = true;
  } else if (ledc_set_pin(ADC_CONVST, kLedcMode, kConvstChannel) != ESP_OK) {
    return false;
  }

  // One timer tick lasts period/512; emit enough ticks to guarantee the
  // ADC's minimum CONVST high time at any sample rate.
  const float tick_ns = 1e9f / (512.0f * f_sample);
  uint32_t duty_ticks = static_cast<uint32_t>(std::ceil(kConvstMinPulseNs / tick_ns));
  if (duty_ticks < 1U) {
    duty_ticks = 1U;
  }
  if (duty_ticks > 256U) {
    duty_ticks = 256U;
  }
  ledc_set_duty(kLedcMode, kConvstChannel, duty_ticks);
  ledc_update_duty(kLedcMode, kConvstChannel);
  return true;
}

void DisablePwm() {
  if (!g_convst_pwm_initialized) {
    gpio_set_level(static_cast<gpio_num_t>(ADC_CONVST), 0);
    return;
  }
  ledc_set_duty(kLedcMode, kConvstChannel, 0);
  ledc_update_duty(kLedcMode, kConvstChannel);
  ledc_stop(kLedcMode, kConvstChannel, 0);
  gpio_set_level(static_cast<gpio_num_t>(ADC_CONVST), 0);
}

void SetConvstDriveMode() {
  gpio_reset_pin(static_cast<gpio_num_t>(ADC_CONVST));
  gpio_set_direction(static_cast<gpio_num_t>(ADC_CONVST), GPIO_MODE_OUTPUT);
  gpio_pullup_dis(static_cast<gpio_num_t>(ADC_CONVST));
  gpio_pulldown_dis(static_cast<gpio_num_t>(ADC_CONVST));
  gpio_set_level(static_cast<gpio_num_t>(ADC_CONVST), 0);
}

void SetConvstListenMode() {
  gpio_reset_pin(static_cast<gpio_num_t>(ADC_CONVST));
  gpio_set_direction(static_cast<gpio_num_t>(ADC_CONVST), GPIO_MODE_INPUT);
  gpio_pullup_dis(static_cast<gpio_num_t>(ADC_CONVST));
  gpio_pulldown_en(static_cast<gpio_num_t>(ADC_CONVST));
}

uint16_t ComputeCrc16(const std::vector<uint8_t>& bytes) {
  if (bytes.empty()) {
    return oasis::core::Crc16Ccitt(std::string());
  }
  std::string payload(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  return oasis::core::Crc16Ccitt(payload);
}

void AppendU32Le(std::vector<uint8_t>* out, uint32_t value) {
  if (out == nullptr) {
    return;
  }
  out->push_back(static_cast<uint8_t>(value & 0xFFU));
  out->push_back(static_cast<uint8_t>((value >> 8) & 0xFFU));
  out->push_back(static_cast<uint8_t>((value >> 16) & 0xFFU));
  out->push_back(static_cast<uint8_t>((value >> 24) & 0xFFU));
}

uint32_t ReadU32Le(const std::vector<uint8_t>& bytes, std::size_t offset) {
  if (offset + 4 > bytes.size()) {
    return 0U;
  }
  return static_cast<uint32_t>(bytes[offset]) |
         (static_cast<uint32_t>(bytes[offset + 1]) << 8U) |
         (static_cast<uint32_t>(bytes[offset + 2]) << 16U) |
         (static_cast<uint32_t>(bytes[offset + 3]) << 24U);
}

std::string SanitizeFilenameBase(const std::string& value) {
  std::string out;
  out.reserve(value.size());
  for (char c : value) {
    const unsigned char uc = static_cast<unsigned char>(c);
    if (std::isalnum(uc) != 0 || c == '_' || c == '-' || c == '.') {
      out.push_back(c);
    } else {
      out.push_back('_');
    }
  }
  out = Trim(out);
  if (out.empty()) {
    out = "dist_sample";
  }
  if (out.size() > kOneWireMaxFilenameLen) {
    out.resize(kOneWireMaxFilenameLen);
  }
  return out;
}

std::string EnsureUniqueFilenameBase(const std::string& requested) {
  const std::string sanitized = SanitizeFilenameBase(requested);
  auto exists = [&](const std::string& base) {
    return PathExists(BuildSdPath(base, ".OASISmeta")) || PathExists(BuildSdPath(base, ".OASISraw"));
  };

  if (!exists(sanitized)) {
    return sanitized;
  }

  int suffix = 1;
  std::string candidate;
  do {
    candidate = sanitized + "_" + std::to_string(suffix++);
    if (candidate.size() > kOneWireMaxFilenameLen) {
      candidate.resize(kOneWireMaxFilenameLen);
    }
  } while (exists(candidate));
  return candidate;
}

bool BuildDistributedAcquireFrame(float t_sample,
                                  float f_sample,
                                  bool trigger_mode,
                                  float trigger_level,
                                  const std::string& filename,
                                  std::vector<uint8_t>* out_frame) {
  if (out_frame == nullptr) {
    return false;
  }
  out_frame->clear();

  const float t_safe = t_sample > 0.0f ? t_sample : 0.001f;
  const float f_safe = f_sample > 0.0f ? f_sample : 1.0f;
  const uint32_t t_ms = static_cast<uint32_t>(std::llround(t_safe * 1000.0f));
  const uint32_t f_hz = static_cast<uint32_t>(std::llround(f_safe));
  const uint8_t flags = trigger_mode ? 0x01U : 0x00U;
  const uint32_t trigger_level_mv =
      trigger_mode ? static_cast<uint32_t>(std::llround(trigger_level * 1000.0f)) : 0U;

  const std::string name = SanitizeFilenameBase(filename);
  out_frame->push_back(kOneWireProtocolVersion);
  out_frame->push_back(kOneWireCmdDistributedAcquire);
  AppendU32Le(out_frame, t_ms);
  AppendU32Le(out_frame, f_hz);
  out_frame->push_back(flags);
  AppendU32Le(out_frame, trigger_level_mv);
  out_frame->push_back(static_cast<uint8_t>(name.size()));
  out_frame->insert(out_frame->end(), name.begin(), name.end());

  const uint16_t crc = ComputeCrc16(*out_frame);
  out_frame->push_back(static_cast<uint8_t>(crc & 0xFFU));
  out_frame->push_back(static_cast<uint8_t>((crc >> 8) & 0xFFU));
  return true;
}

bool ParseDistributedAcquireFrame(const std::vector<uint8_t>& frame,
                                  OneWireDistributedAcquireCommand* out,
                                  std::string* error) {
  if (out == nullptr) {
    if (error != nullptr) {
      *error = "internal parse error";
    }
    return false;
  }

  // version + cmd + t_ms + f_hz + flags + trigger_mv + name_len
  constexpr std::size_t kHeaderLen = 1 + 1 + 4 + 4 + 1 + 4 + 1;
  if (frame.size() < kHeaderLen + 2) {
    if (error != nullptr) {
      *error = "frame too short";
    }
    return false;
  }

  if (frame[0] != kOneWireProtocolVersion) {
    if (error != nullptr) {
      *error = "unsupported one-wire version";
    }
    return false;
  }
  if (frame[1] != kOneWireCmdDistributedAcquire) {
    if (error != nullptr) {
      *error = "unsupported one-wire command";
    }
    return false;
  }

  const std::size_t name_len = frame[15];
  if (name_len > kOneWireMaxFilenameLen) {
    if (error != nullptr) {
      *error = "filename too long";
    }
    return false;
  }

  const std::size_t expected_size = kHeaderLen + name_len + 2;
  if (frame.size() != expected_size) {
    if (error != nullptr) {
      *error = "frame length mismatch";
    }
    return false;
  }

  std::vector<uint8_t> payload(frame.begin(), frame.end() - 2);
  const uint16_t received_crc =
      static_cast<uint16_t>(frame[frame.size() - 2]) |
      (static_cast<uint16_t>(frame[frame.size() - 1]) << 8U);
  const uint16_t computed_crc = ComputeCrc16(payload);
  if (received_crc != computed_crc) {
    if (error != nullptr) {
      *error = "CRC mismatch";
    }
    return false;
  }

  const uint32_t t_ms = ReadU32Le(frame, 2);
  const uint32_t f_hz = ReadU32Le(frame, 6);
  if (t_ms == 0U || f_hz == 0U) {
    if (error != nullptr) {
      *error = "invalid sampling values";
    }
    return false;
  }

  out->t_sample = static_cast<float>(t_ms) / 1000.0f;
  out->f_sample = static_cast<float>(f_hz);
  out->trigger_mode = (frame[10] & 0x01U) != 0U;
  out->trigger_level = static_cast<float>(ReadU32Le(frame, 11)) / 1000.0f;
  out->filename = SanitizeFilenameBase(
      std::string(reinterpret_cast<const char*>(&frame[16]), name_len));
  return true;
}

void SendOneWireFrame(const std::vector<uint8_t>& frame) {
  if (frame.empty()) {
    return;
  }

  g_sync_master_broadcasting.store(true, std::memory_order_release);
  g_sync_external_request_pending.store(false, std::memory_order_release);
  g_sync_distributed_request_pending.store(false, std::memory_order_release);

  SetConvstDriveMode();
  gpio_set_level(static_cast<gpio_num_t>(ADC_CONVST), 0);
  esp_rom_delay_us(kOneWireStartLowUs);

  for (int repeat = 0; repeat < kOneWireFrameRepeatCount; ++repeat) {
    gpio_set_level(static_cast<gpio_num_t>(ADC_CONVST), 1);
    esp_rom_delay_us(kOneWireStartHighUs);
    gpio_set_level(static_cast<gpio_num_t>(ADC_CONVST), 0);
    esp_rom_delay_us(kOneWireStartLowUs);

    for (uint8_t byte : frame) {
      for (int bit = 0; bit < 8; ++bit) {
        const bool one = ((byte >> bit) & 0x1U) != 0U;
        gpio_set_level(static_cast<gpio_num_t>(ADC_CONVST), 1);
        esp_rom_delay_us(one ? kOneWireBit1HighUs : kOneWireBit0HighUs);
        gpio_set_level(static_cast<gpio_num_t>(ADC_CONVST), 0);
        esp_rom_delay_us(kOneWireBitLowUs);
      }
    }

    if (repeat + 1 < kOneWireFrameRepeatCount) {
      gpio_set_level(static_cast<gpio_num_t>(ADC_CONVST), 0);
      esp_rom_delay_us(kOneWireInterFrameGapUs);
    }
  }

  gpio_set_level(static_cast<gpio_num_t>(ADC_CONVST), 0);
  g_sync_master_broadcasting.store(false, std::memory_order_release);
  SetConvstListenMode();
  vTaskDelay(pdMS_TO_TICKS(kSyncSlaveArmDelayMs));
}

bool WaitForOneWireLevel(int expected_level, int64_t timeout_us) {
  const int64_t start_us = esp_timer_get_time();
  while ((esp_timer_get_time() - start_us) < timeout_us) {
    if (gpio_get_level(static_cast<gpio_num_t>(ADC_CONVST)) == expected_level) {
      return true;
    }
  }
  return false;
}

bool ReceiveOneWireBit(uint8_t* out_bit) {
  if (out_bit == nullptr) {
    return false;
  }

  if (!WaitForOneWireLevel(1, kOneWireEdgeTimeoutUs)) {
    return false;
  }
  const int64_t rise_us = esp_timer_get_time();
  if (!WaitForOneWireLevel(0, kOneWireEdgeTimeoutUs)) {
    return false;
  }
  const int64_t fall_us = esp_timer_get_time();
  *out_bit = (fall_us - rise_us) >= kOneWireBitThresholdUs ? 1U : 0U;
  return true;
}

bool ReceiveOneWireFrameAfterStart(std::vector<uint8_t>* out_frame) {
  if (out_frame == nullptr) {
    return false;
  }
  out_frame->clear();

  // version + cmd + t_ms + f_hz + flags + trigger_mv + name_len
  constexpr std::size_t kHeaderLen = 1 + 1 + 4 + 4 + 1 + 4 + 1;
  std::vector<uint8_t> header(kHeaderLen, 0);
  for (std::size_t i = 0; i < kHeaderLen; ++i) {
    uint8_t value = 0;
    for (int bit = 0; bit < 8; ++bit) {
      uint8_t decoded_bit = 0;
      if (!ReceiveOneWireBit(&decoded_bit)) {
        return false;
      }
      value = static_cast<uint8_t>(value | (decoded_bit << bit));
    }
    header[i] = value;
  }

  const std::size_t name_len = header[15];
  if (name_len > kOneWireMaxFilenameLen) {
    return false;
  }

  const std::size_t tail_len = name_len + 2;
  std::vector<uint8_t> tail(tail_len, 0);
  for (std::size_t i = 0; i < tail_len; ++i) {
    uint8_t value = 0;
    for (int bit = 0; bit < 8; ++bit) {
      uint8_t decoded_bit = 0;
      if (!ReceiveOneWireBit(&decoded_bit)) {
        return false;
      }
      value = static_cast<uint8_t>(value | (decoded_bit << bit));
    }
    tail[i] = value;
  }

  out_frame->reserve(header.size() + tail.size());
  out_frame->insert(out_frame->end(), header.begin(), header.end());
  out_frame->insert(out_frame->end(), tail.begin(), tail.end());
  return true;
}

void ResetAdc() {
  SerialPrintln("[OASIS] Resetting ADC...");
  gpio_set_level(static_cast<gpio_num_t>(ADC_RESET), 1);
  vTaskDelay(pdMS_TO_TICKS(1));
  gpio_set_level(static_cast<gpio_num_t>(ADC_RESET), 0);
  vTaskDelay(pdMS_TO_TICKS(1));
}

void PrepareAdcControlIdle() {
  gpio_set_level(static_cast<gpio_num_t>(ADC_CONVST), 0);
  ADC_CS_SET();
  ADC_SCLK_SET();
  ADC_SDI_CLR();
}

inline void SetSdiBit(uint8_t bit) {
  if (bit != 0) {
    ADC_SDI_SET();
  } else {
    ADC_SDI_CLR();
  }
}

uint8_t ShiftByte(uint8_t tx) {
  uint8_t rx = 0;
  for (int bit = 7; bit >= 0; --bit) {
    SetSdiBit((tx >> bit) & 0x1);
    // Sample DOUT before driving the falling edge: the ADC launches each
    // response bit on the falling edge and stops driving after the frame's
    // last bit, so sampling after the edge reads the final bit as 0.
    rx = static_cast<uint8_t>((rx << 1) | gpio_get_level(static_cast<gpio_num_t>(ADC_DOUTA)));
    ADC_SCLK_CLR();
    ADC_SCLK_SET();
  }
  return rx;
}

uint8_t ReadAdcConfig(uint8_t addr) {
  PrepareAdcControlIdle();
  ADC_CS_CLR();
  ShiftByte(static_cast<uint8_t>(kAdcReadByte + addr));
  ShiftByte(0x00);
  ShiftByte(0x00);
  uint8_t readback = ShiftByte(0x00);
  ShiftByte(0x00);
  ShiftByte(0x00);
  ADC_CS_SET();
  return readback;
}

bool WriteAdcConfig(uint8_t addr, uint8_t register_data, bool fatal_on_failure) {
  PrepareAdcControlIdle();
  ADC_CS_CLR();
  ShiftByte(0x42);
  ShiftByte(0x00);
  ShiftByte(static_cast<uint8_t>(kAdcWriteByte + addr));
  ShiftByte(register_data);
  ShiftByte(static_cast<uint8_t>(kAdcReadByte + addr));
  uint8_t readback = ShiftByte(0x00);
  ShiftByte(0x00);
  ShiftByte(0x00);
  ADC_CS_SET();

  if (readback == register_data) {
    SerialPrintf("[OASIS] Successfully written 0x%02X to address 0x%02X\r\n", register_data,
                 addr);
    return true;
  }

  SerialPrintf("[OASIS] ERROR - Register write/readback mismatch at 0x%02X: wrote 0x%02X, read "
               "0x%02X\r\n",
               addr, register_data, readback);
  if (fatal_on_failure) {
    SerialPrintln("[OASIS] FATAL ERROR - Register write or readback failed!");
    g_boot_failure = true;
    SetLedStateError();
    SoundFatalError();
  }
  return false;
}

bool WriteAdcConfig(uint8_t addr, uint8_t register_data) {
  return WriteAdcConfig(addr, register_data, true);
}

bool EnsureAdcDataOut8Lines(bool fatal_on_failure) {
  for (int attempt = 1; attempt <= kAdcConfigRetries; ++attempt) {
    if (WriteAdcConfig(kAdcDataOutReg, kAdcDataOut8Lines, false)) {
      const uint8_t mode = ReadAdcConfig(kAdcDataOutReg);
      if ((mode & kAdcDataOut8Lines) == kAdcDataOut8Lines) {
        return true;
      }
      SerialPrintf("[OASIS] WARN - ADC DOUT format readback is 0x%02X (attempt %d/%d)\r\n", mode,
                   attempt, kAdcConfigRetries);
    } else {
      SerialPrintf("[OASIS] WARN - Failed to set ADC DOUT format (attempt %d/%d)\r\n", attempt,
                   kAdcConfigRetries);
    }

    if (attempt < kAdcConfigRetries) {
      ResetAdc();
      PrepareAdcControlIdle();
    }
  }

  SerialPrintln("[OASIS] ERROR - Could not configure ADC data out format to 8 lines.");
  if (fatal_on_failure) {
    SetLedStateError();
    SoundFatalError();
    g_boot_failure = true;
  }
  return false;
}

void SetAdcVoltageRanges(const std::array<uint8_t, oasis::core::kChannels>& ranges_user_ids) {
  SerialPrintln("[OASIS] Setting voltage ranges in ADC...");
  for (int i = 0; i < 4; ++i) {
    uint8_t low = oasis::core::NormalizeRangeIndex(ranges_user_ids[i * 2]);
    uint8_t high = oasis::core::NormalizeRangeIndex(ranges_user_ids[i * 2 + 1]);
    uint8_t packed = static_cast<uint8_t>((high << 4) | low);
    WriteAdcConfig(static_cast<uint8_t>(0x03 + i), packed);
  }
}

void GetAdcVoltageRanges(std::array<uint8_t, oasis::core::kChannels>* readback) {
  if (readback == nullptr) {
    return;
  }
  for (int i = 0; i < 4; ++i) {
    uint8_t value = ReadAdcConfig(static_cast<uint8_t>(0x03 + i));
    (*readback)[i * 2] = static_cast<uint8_t>(value & 0x0F);
    (*readback)[i * 2 + 1] = static_cast<uint8_t>((value >> 4) & 0x0F);
  }
}

void SetOversamplingFactor(uint8_t factor) {
  if (factor > 8) {
    factor = 8;
  }
  SerialPrintf("[OASIS] Setting oversampling factor x%d in ADC...\r\n",
               oasis::core::kOversamplingIdMap[factor]);
  WriteAdcConfig(0x08, factor);
}

uint8_t GetOversamplingFactor() {
  uint8_t value = ReadAdcConfig(0x08);
  return static_cast<uint8_t>(value & 0x0F);
}

inline __attribute__((always_inline)) uint8_t IRAM_ATTR ReadAdcByteFast() {
  ADC_SCLK_CLR();
  uint8_t sample = static_cast<uint8_t>((*kGpioInRegPtr & 0x1FEU) >> 1U);
  ADC_SCLK_SET();
  return sample;
}

inline __attribute__((always_inline)) uint8_t IRAM_ATTR ReadAdcSample18(uint8_t* dst) {
  uint8_t sign_bits = 0;
  uint8_t lower_and = 0xFF;
  uint8_t lower_or = 0x00;
#pragma GCC unroll 18
  for (int i = 0; i < kBytesPerSample; ++i) {
    const uint8_t sample = ReadAdcByteFast();
    dst[i] = sample;
    if (i == 0) {
      sign_bits = sample;
    } else {
      lower_and &= sample;
      lower_or |= sample;
    }
  }
  return static_cast<uint8_t>((static_cast<uint8_t>(~sign_bits) & lower_and) |
                              (sign_bits & static_cast<uint8_t>(~lower_or)));
}
