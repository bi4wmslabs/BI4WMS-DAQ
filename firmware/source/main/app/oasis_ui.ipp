void SetChannelLedsAllGreen();

void MaybeIndicateReady() {
  if (g_ready_indicated.load(std::memory_order_acquire) || g_boot_failure) {
    return;
  }
  if (g_usb_host_attached.load(std::memory_order_acquire) && !IsUsbReadyForHostUse()) {
    return;
  }
  if (g_usb_storage != nullptr && g_usb_host_attached.load(std::memory_order_acquire) &&
      !IsStorageMountedToUsb()) {
    return;
  }
  g_ready_indicated.store(true, std::memory_order_release);
  SetLedStateReady();
  SetChannelLedsAllGreen();
  SerialPrintln();
  SerialPrintln("[OASIS] Finished booting.");
  SerialPrintln();
}

void SetLed(int num, uint8_t r, uint8_t g, uint8_t b) {
  if (g_led_strip == nullptr) {
    return;
  }
  led_strip_set_pixel(g_led_strip, num, r, g, b);
  led_strip_refresh(g_led_strip);
}

void SetChannelLedsFromOverloadMask(uint8_t overload_mask) {
  if (g_led_strip == nullptr) {
    return;
  }

  static constexpr std::array<int, oasis::core::kChannels> kChannelLeds = {
      LED_CH1, LED_CH2, LED_CH3, LED_CH4, LED_CH5, LED_CH6, LED_CH7, LED_CH8};

  for (std::size_t ch = 0; ch < kChannelLeds.size(); ++ch) {
    const bool overloaded = (overload_mask & (1U << ch)) != 0;
    led_strip_set_pixel(g_led_strip, kChannelLeds[ch], overloaded ? 100 : 0,
                        overloaded ? 0 : 100, 0);
  }
  led_strip_refresh(g_led_strip);
}

void SetChannelLedsAllGreen() { SetChannelLedsFromOverloadMask(0); }

void SetLedStateReady() { SetLed(LED_STATUS, 0, 100, 0); }
void SetLedStateArmed() { SetLed(LED_STATUS, 100, 0, 80); }
void SetLedStateSampling() { SetLed(LED_STATUS, 0, 0, 100); }
void SetLedStateError() { SetLed(LED_STATUS, 100, 0, 0); }
void SetLedStateOff() { SetLed(LED_STATUS, 0, 0, 0); }
void SetLedWifiEnabled() { SetLed(LED_WIFI, 0, 100, 0); }
void SetLedWifiDisabled() { SetLed(LED_WIFI, 0, 0, 0); }

void Tone(int frequency_hz, int duration_ms) {
  if (!g_device_info.mute) {
    ledc_set_freq(kLedcMode, kBuzzerTimer, frequency_hz);
    ledc_set_duty(kLedcMode, kBuzzerChannel, 512);
    ledc_update_duty(kLedcMode, kBuzzerChannel);
  }
  vTaskDelay(pdMS_TO_TICKS(duration_ms));
  ledc_set_duty(kLedcMode, kBuzzerChannel, 0);
  ledc_update_duty(kLedcMode, kBuzzerChannel);
}

void SoundConfirm() {
  Tone(500, 100);
  vTaskDelay(pdMS_TO_TICKS(100));
  Tone(500, 200);
}

void SoundArmed() { Tone(500, 100); }
void SoundSampleStart() { Tone(1047, 125); }
void SoundSampleEnd() { Tone(947, 125); }

void SoundMinorError() {
  Tone(1047, 200);
  vTaskDelay(pdMS_TO_TICKS(100));
  Tone(1047, 500);
}

void SoundFatalError() {
  const bool muted_before = g_device_info.mute;
  g_device_info.mute = false;
  Tone(1047, 250);
  SetLedStateOff();
  vTaskDelay(pdMS_TO_TICKS(250));
  SetLedStateError();
  Tone(1047, 250);
  SetLedStateOff();
  vTaskDelay(pdMS_TO_TICKS(250));
  SetLedStateError();
  Tone(1047, 250);
  SetLedStateOff();
  g_device_info.mute = muted_before;
}

void HaltWithBootFailure() {
  SetLedStateError();
  SoundFatalError();

  while (true) {
    vTaskDelay(pdMS_TO_TICKS(250));
    SetLedStateError();
    vTaskDelay(pdMS_TO_TICKS(250));
    SetLedStateOff();
  }
}

void StartupAnimation() {
  const std::array<int, 10> leds = {LED_CH1,  LED_CH2, LED_CH3, LED_CH4, LED_CH5,
                                    LED_CH6,  LED_CH7, LED_CH8, LED_WIFI, LED_STATUS};
  int freq = 500;
  for (int led : leds) {
    SetLed(led, 0, 0, 100);
    Tone(freq, 80);
    freq += 50;
  }
  vTaskDelay(pdMS_TO_TICKS(500));
  if (g_led_strip != nullptr) {
    led_strip_clear(g_led_strip);
    led_strip_refresh(g_led_strip);
  }
}

void IdentifyAnimation() {
  if (g_led_strip != nullptr) {
    led_strip_clear(g_led_strip);
    led_strip_refresh(g_led_strip);
  }

  // Rainbow sweep with ascending C major scale
  struct NoteColor { int led; int hz; int ms; uint8_t r, g, b; };
  const std::array<NoteColor, 8> sequence = {{
    {LED_CH1, 523,  80, 100,   0,   0},   // C5 - Red
    {LED_CH2, 587,  80, 100,  60,   0},   // D5 - Orange
    {LED_CH3, 659,  80, 100, 100,   0},   // E5 - Yellow
    {LED_CH4, 784,  80,   0, 100,   0},   // G5 - Green
    {LED_CH5, 880,  80,   0, 100, 100},   // A5 - Cyan
    {LED_CH6, 988,  80,   0,   0, 100},   // B5 - Blue
    {LED_CH7, 1047, 80,  80,   0, 100},   // C6 - Violet
    {LED_CH8, 1175, 80,  80,  80,  80},   // D6 - White
  }};

  // Forward
  for (const auto& n : sequence) {
    SetLed(n.led, n.r, n.g, n.b);
    Tone(n.hz, n.ms);
  }

  // Backward — descending notes, but rainbow colors also reversed (CH8=red, CH1=white)
  for (int i = static_cast<int>(sequence.size()) - 1; i >= 0; --i) {
    const auto& n = sequence[i];
    const auto& c = sequence[static_cast<int>(sequence.size()) - 1 - i];
    SetLed(n.led, c.r, c.g, c.b);
    Tone(n.hz, n.ms);
  }

  // Forward again
  for (const auto& n : sequence) {
    SetLed(n.led, n.r, n.g, n.b);
    Tone(n.hz, n.ms);
  }

  // Big finish — all lit, high note hold
  SetLed(LED_WIFI,   0, 100,  80);
  SetLed(LED_STATUS, 100, 100, 100);
  Tone(1319, 350);  // E6

  vTaskDelay(pdMS_TO_TICKS(150));

  // Chase fade-out
  const std::array<int, 10> all_leds = {LED_CH1, LED_CH2, LED_CH3, LED_CH4, LED_CH5,
                                         LED_CH6, LED_CH7, LED_CH8, LED_WIFI, LED_STATUS};
  for (int led : all_leds) {
    SetLed(led, 0, 0, 0);
    vTaskDelay(pdMS_TO_TICKS(40));
  }

  if (g_led_strip != nullptr) {
    led_strip_clear(g_led_strip);
    led_strip_refresh(g_led_strip);
  }
}

void SetSoundsEnabled() {
  g_device_info.mute = false;
  SaveDeviceInfoNvs();
  SerialPrintln("[OASIS] Unmuted buzzer.");
  SoundConfirm();
}

void SetSoundsDisabled() {
  g_device_info.mute = true;
  SaveDeviceInfoNvs();
  SerialPrintln("[OASIS] Muted buzzer.");
}

bool InitLedStrip() {
  led_strip_config_t strip_config = {
      .strip_gpio_num = LED_DATA,
      .max_leds = 10,
      .led_model = LED_MODEL_WS2812,
      .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
      .flags = {
          .invert_out = false,
      },
  };
  led_strip_rmt_config_t rmt_config = {
      .clk_src = RMT_CLK_SRC_DEFAULT,
      .resolution_hz = 10 * 1000 * 1000,
      .mem_block_symbols = 64,
      .flags = {
          .with_dma = false,
      },
  };

  esp_err_t err = led_strip_new_rmt_device(&strip_config, &rmt_config, &g_led_strip);
  if (err != ESP_OK) {
    SerialPrintf("[OASIS] FATAL ERROR - LED strip init failed: %s\r\n", esp_err_to_name(err));
    return false;
  }
  led_strip_clear(g_led_strip);
  led_strip_refresh(g_led_strip);
  return true;
}

bool InitLedsAndBuzzer() {
  ledc_timer_config_t buzzer_timer = {
      .speed_mode = kLedcMode,
      .duty_resolution = LEDC_TIMER_10_BIT,
      .timer_num = kBuzzerTimer,
      .freq_hz = 2000,
      .clk_cfg = LEDC_AUTO_CLK,
      .deconfigure = false,
  };
  if (ledc_timer_config(&buzzer_timer) != ESP_OK) {
    return false;
  }

  ledc_channel_config_t buzzer_channel = {
      .gpio_num = BUZZER_PIN,
      .speed_mode = kLedcMode,
      .channel = kBuzzerChannel,
      .intr_type = LEDC_INTR_DISABLE,
      .timer_sel = kBuzzerTimer,
      .duty = 0,
      .hpoint = 0,
      .sleep_mode = LEDC_SLEEP_MODE_NO_ALIVE_NO_PD,
      .flags = {
          .output_invert = 0,
      },
      .deconfigure = false,
  };
  if (ledc_channel_config(&buzzer_channel) != ESP_OK) {
    return false;
  }

  return InitLedStrip();
}
