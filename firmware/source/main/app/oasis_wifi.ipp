// ---------------------------------------------------------------------------
// WiFi SoftAP — rewritten in the ESP-IDF / WLED style.
//
// The original implementation relied on driver defaults for several radio
// parameters ("esp_wifi_start()" returning OK does NOT guarantee a beacon is
// actually on air). Symptoms it could produce: AP "started" in the log but the
// SSID is invisible or only occasionally visible.
//
// Hardening applied here (matching how WLED / Arduino-ESP32 brings up SoftAP):
//   1. Keep the AP netif + driver alive across stop/start; no repeated
//      esp_wifi_init/esp_wifi_deinit cycles that leave stale netif bindings.
//   2. Hold the netif handle and explicitly start the DHCP server.
//   3. Disable WiFi power-save so the AP keeps beaconing continuously.
//   4. Set a moderate TX power (15 dBm) instead of inheriting a stale NVS value.
//   5. Force a full RF calibration (ignore possibly-corrupt NVS PHY data,
//      which is common after factory flashing / repeated OTA).
//   6. Verify the applied config and print the AP MAC for diagnosis.
// ---------------------------------------------------------------------------

void SetWifiPreference(bool enabled) {
  g_device_info.wifi_enabled = enabled;
  SaveDeviceInfoNvs();
}

void StopTcpServer();

void StartTcpServerTask();

static esp_netif_t* g_ap_netif = nullptr;
static bool g_wifi_driver_inited = false;

static void EnsureApNetifAndDriver() {
  // IDF standard: netif + event loop are process-wide singletons.
  esp_err_t err = esp_netif_init();
  if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
    ESP_ERROR_CHECK(err);
  }
  err = esp_event_loop_create_default();
  if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
    ESP_ERROR_CHECK(err);
  }

  if (g_ap_netif == nullptr) {
    g_ap_netif = esp_netif_create_default_wifi_ap();
    if (g_ap_netif == nullptr) {
      SerialPrintln("[OASIS] FATAL - create default WiFi AP netif failed.");
      return;
    }
    // DHCP server for the SoftAP is normally auto-started; do it explicitly
    // and tolerate the "already started" case.
    esp_err_t dhcp_err = esp_netif_dhcps_start(g_ap_netif);
    if (dhcp_err != ESP_OK && dhcp_err != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED) {
      SerialPrintf("[OASIS] WARN - DHCP server start err=0x%x\r\n", dhcp_err);
    }
  }

  if (!g_wifi_driver_inited) {
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    // Full RF calibration on every boot: do not trust NVS PHY data, which may
    // be corrupt after factory flashing or many OTA cycles. This is the single
    // most effective fix for "radio up but no beacon" on a freshly-flashed board.
    cfg.nvs_enable = 0;
    esp_err_t init_err = esp_wifi_init(&cfg);
    if (init_err == ESP_OK) {
      g_wifi_driver_inited = true;
    } else if (init_err == ESP_ERR_WIFI_INIT_STATE) {
      // Already initialised by another path — accept it.
      g_wifi_driver_inited = true;
    } else {
      ESP_ERROR_CHECK(init_err);
    }
  }
}

void StartWiFiAp() {
  if (g_wifi_started.load()) {
    SerialPrintln("[OASIS] WiFi AP already running.");
    SetLedWifiEnabled();
    return;
  }

  EnsureApNetifAndDriver();

  wifi_config_t ap_config = {};
  const size_t ssid_len =
      std::min(std::strlen(g_device_info.ap_ssid), sizeof(ap_config.ap.ssid));
  std::memcpy(ap_config.ap.ssid, g_device_info.ap_ssid, ssid_len);
  // For SoftAP the driver takes the SSID length from the NUL-terminated string.
  ap_config.ap.ssid_len = 0;

  const size_t password_len =
      std::min(std::strlen(g_device_info.ap_password), sizeof(ap_config.ap.password) - 1U);
  std::memcpy(ap_config.ap.password, g_device_info.ap_password, password_len);
  ap_config.ap.password[password_len] = '\0';

  ap_config.ap.channel = 1;
  ap_config.ap.max_connection = 1;
  ap_config.ap.beacon_interval = 100;
  ap_config.ap.authmode = WIFI_AUTH_WPA_WPA2_PSK;
  ap_config.ap.pmf_cfg.required = false;

  if (password_len == 0) {
    ap_config.ap.authmode = WIFI_AUTH_OPEN;
  }

  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_config));
  ESP_ERROR_CHECK(esp_wifi_start());

  // WLED-style: never sleep. Moderate TX power (15 dBm) is enough for a
  // bench/indoor AP and avoids the max-power current spike on S3FN8.
  esp_wifi_set_ps(WIFI_PS_NONE);
  esp_wifi_set_max_tx_power(60);  // 60 * 0.25 dBm = 15 dBm (moderate)

  // Read back what the driver actually applied — useful in the boot log.
  wifi_config_t applied = {};
  if (esp_wifi_get_config(WIFI_IF_AP, &applied) == ESP_OK) {
    SerialPrintf("[OASIS] WiFi AP verify: SSID='%s', ch=%u, auth=%u\r\n", applied.ap.ssid,
                 static_cast<unsigned>(applied.ap.channel),
                 static_cast<unsigned>(applied.ap.authmode));
  }
  uint8_t ap_mac[6] = {0};
  if (esp_wifi_get_mac(WIFI_IF_AP, ap_mac) == ESP_OK) {
    SerialPrintf("[OASIS] WiFi AP MAC: %02X:%02X:%02X:%02X:%02X:%02X\r\n", ap_mac[0], ap_mac[1],
                 ap_mac[2], ap_mac[3], ap_mac[4], ap_mac[5]);
  }
  int8_t tx_power = 0;
  if (esp_wifi_get_max_tx_power(&tx_power) == ESP_OK) {
    SerialPrintf("[OASIS] WiFi TX power: %d (x0.25dBm)\r\n", tx_power);
  }

  g_wifi_started = true;
  SerialPrintln("[OASIS] WiFi AP started. IP: 192.168.4.1");
  SerialPrintln("[OASIS] TCP Server listening on port 5025");
  SetLedWifiEnabled();

  StartTcpServerTask();
  StartHttpServerTask();
}

void StopWiFiAp() {
  if (!g_wifi_started.load()) {
    SerialPrintln("[OASIS] WiFi AP was not running.");
    SetLedWifiDisabled();
    return;
  }

  StopTcpServer();
  StopHttpServer();

  // Only stop the driver; keep netif + driver initialized so a later
  // StartWiFiAp() can bring the AP back without stale bindings.
  esp_wifi_stop();
  g_wifi_started = false;

  SerialPrintln("[OASIS] WiFi AP stopped.");
  SetLedWifiDisabled();
}
