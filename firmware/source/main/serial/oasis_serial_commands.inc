void HandleSetSamplingParams(const std::vector<std::string>& args) {
  if (args.size() < 14) {
    SerialPrintln("[OASIS] ERROR - OASIS.SetSamplingParams requires 14 parameters.");
    return;
  }

  g_sampling_params.t_sample = std::strtof(args[0].c_str(), nullptr);
  g_sampling_params.f_sample = std::strtof(args[1].c_str(), nullptr);
  g_sampling_params.trigger_mode = std::strtof(args[2].c_str(), nullptr) != 0.0f;
  g_sampling_params.trigger_level = std::strtof(args[3].c_str(), nullptr);
  g_sampling_params.sync_mode = static_cast<int>(std::strtof(args[4].c_str(), nullptr));
  g_sampling_params.oversampling_factor =
      static_cast<uint8_t>(std::strtof(args[5].c_str(), nullptr));

  if (g_sampling_params.oversampling_factor > 8) {
    g_sampling_params.oversampling_factor = 2;
  }

  for (std::size_t i = 0; i < oasis::core::kChannels; ++i) {
    int raw = static_cast<int>(std::strtof(args[6 + i].c_str(), nullptr));
    if (raw < 1 || raw > 5) {
      raw = 5;
    }
    g_sampling_params.voltage_ranges[i] = static_cast<uint8_t>(raw);
  }

  // Keep runtime sampling fields in sync so explicit OASIS.Sample(...) calls
  // honor the most recent OASIS.SetSamplingParams(...) voltage/oversampling IDs.
  g_oversampling_factor = g_sampling_params.oversampling_factor;
  for (std::size_t i = 0; i < oasis::core::kChannels; ++i) {
    g_voltage_range_to_set[i] = g_sampling_params.voltage_ranges[i];
  }

  SaveSamplingParams();
  SerialPrintln("[OASIS] Sampling parameters set.");
  SerialPrintln("[OASIS] OK");
}

std::string BuildStoredSamplingParamsCsv() {
  char head[96] = {0};
  std::snprintf(head, sizeof(head), "SPARAM,%g,%g,%d,%g,%d,%d",
                static_cast<double>(g_sampling_params.t_sample),
                static_cast<double>(g_sampling_params.f_sample),
                g_sampling_params.trigger_mode ? 1 : 0,
                static_cast<double>(g_sampling_params.trigger_level),
                g_sampling_params.sync_mode,
                static_cast<int>(g_sampling_params.oversampling_factor));
  std::string out = head;
  for (std::size_t i = 0; i < oasis::core::kChannels; ++i) {
    out += "," + std::to_string(static_cast<int>(g_sampling_params.voltage_ranges[i]));
  }
  return out;
}

void HandleGetSamplingParams() {
  SerialPrintln("[OASIS] " + BuildStoredSamplingParamsCsv());
  SerialPrintln("[OASIS] OK");
}

void HandleLiveStream(const std::vector<std::string>& args) {
  if (args.size() < 2) {
    SerialPrintln("[OASIS] ERROR - OASIS.LiveStream requires at least 2 parameters.");
    return;
  }

  if (!AcquireSamplingMutex()) {
    SerialPrintln("[OASIS] ERROR - Sampling already active.");
    return;
  }

  g_t_sample = std::strtof(args[0].c_str(), nullptr);
  g_f_sample = std::strtof(args[1].c_str(), nullptr);
  if (g_t_sample <= 0.0f) {
    SerialPrintln("[OASIS] ERROR - Live stream duration must be > 0.");
    ReleaseSamplingMutex();
    return;
  }
  if (g_f_sample <= 0.0f) {
    SerialPrintln("[OASIS] ERROR - Live stream sample rate must be > 0.");
    ReleaseSamplingMutex();
    return;
  }
  if (!HasActiveSerialHost()) {
    SerialPrintln("[OASIS] ERROR - Live stream requires an active USB serial host connection.");
    ReleaseSamplingMutex();
    return;
  }
  if (g_f_sample > kLiveStreamMaxRateHz) {
    SerialPrintf("[OASIS] WARN - Live stream sample rate limited to %.0fHz (USB bandwidth).\r\n",
                 kLiveStreamMaxRateHz);
    g_f_sample = kLiveStreamMaxRateHz;
  }

  if (args.size() >= 3) {
    g_live_refresh_ms = static_cast<uint16_t>(std::strtof(args[2].c_str(), nullptr));
  }

  g_trigger_mode = false;
  g_trigger_level = 0.0f;
  g_n_sample = static_cast<int>(g_f_sample * g_t_sample);

  GetAdcVoltageRanges(&g_voltage_ranges_got);
  g_oversampling_factor = GetOversamplingFactor();

  OASIS_LiveStream();
  ReleaseSamplingMutex();
}

void HandleSampleCommand(const std::vector<std::string>& args) {
  if (!AcquireSamplingMutex()) {
    SerialPrintln("[OASIS] ERROR - Sampling already active.");
    return;
  }

  SetLedStateArmed();
  SoundArmed();

  if (args.empty() || IsWhitespaceOnly(args[0])) {
    SerialPrintln("[OASIS] OK");
    SerialPrintln("[OASIS] Default sample triggered via serial (no arguments).");
    PerformSample("default_sample_", &g_default_sample_count, true);
    SerialPrintf("[OASIS] Sample stored on SD as %s\r\n", g_sample_filename.c_str());
    SerialPrintln("[OASIS] Retrieve capture files via USB MSC.");
    SerialPrintln("[OASIS] OK");
    RequestUsbStorageRefresh();
    ReleaseSamplingMutex();
    return;
  }

  if (args.size() < 5) {
    SerialPrintln("[OASIS] ERROR - OASIS.Sample requires 5 parameters when arguments are provided.");
    ReleaseSamplingMutex();
    return;
  }

  g_t_sample = std::strtof(args[0].c_str(), nullptr);
  g_f_sample = std::strtof(args[1].c_str(), nullptr);
  g_trigger_level = std::strtof(args[2].c_str(), nullptr);
  g_sync_mode = static_cast<int>(std::strtof(args[3].c_str(), nullptr));
  g_sample_filename = Trim(args[4]);
  g_n_sample = static_cast<int>(g_f_sample * g_t_sample);
  g_trigger_mode = g_trigger_level > 0.0f;

  // g_oversampling_factor is authoritative: boot defaults, OASIS.SetSamplingParams,
  // and OASIS.SetOversampling all update it, and the sample flow programs the ADC
  // from it. The ADC register is not a valid source here — ResetAdc() at boot
  // clears it regardless of the stored defaults.

  std::string dist_error;
  if (!PerformDistributedMasterSampleFromRuntime(g_sample_filename, &dist_error)) {
    if (!dist_error.empty()) {
      SerialPrintf("[OASIS] ERROR - %s\r\n", dist_error.c_str());
    }
    ReleaseSamplingMutex();
    return;
  }

  RequestUsbStorageRefresh();
  SerialPrintf("[OASIS] Sample stored on SD as %s\r\n", g_sample_filename.c_str());
  SerialPrintln("[OASIS] Retrieve capture files via USB MSC.");
  SerialPrintln("[OASIS] OK");
  ReleaseSamplingMutex();
}

void HandleSendData(const std::vector<std::string>& args) {
  if (args.empty()) {
    SerialPrintln("[OASIS] ERROR - OASIS.SendData requires a filename.");
    return;
  }

  SerialPrintln("[OASIS] ERROR - Measurement data transfer over CDC is disabled.");
  SerialPrintln("[OASIS] Use the USB MSC volume to retrieve .OASISraw/.OASISmeta files.");
}

void HandleSetVoltageRange(const std::vector<std::string>& args) {
  if (args.size() < oasis::core::kChannels) {
    SerialPrintln("[OASIS] ERROR - OASIS.SetVoltageRange requires 8 values.");
    return;
  }

  bool valid = true;
  for (std::size_t i = 0; i < oasis::core::kChannels; ++i) {
    int value = static_cast<int>(std::strtof(args[i].c_str(), nullptr));
    if (value < 1 || value > 5) {
      SerialPrintf("[OASIS] ERROR - Invalid voltage range id for channel %d: %d\r\n",
                   static_cast<int>(i + 1), value);
      SetLedStateError();
      SoundMinorError();
      valid = false;
      break;
    }
    g_voltage_range_to_set[i] = static_cast<uint8_t>(value);
  }

  if (!valid) {
    return;
  }

  SerialPrintln("[OASIS] Voltage ranges to set:");
  SerialPrintln("[OASIS]   CH1    CH2    CH3    CH4    CH5    CH6    CH7    CH8");
  SerialWrite("[OASIS] ");
  for (std::size_t i = 0; i < oasis::core::kChannels; ++i) {
    float voltage =
        kVoltageRangeIdMap[oasis::core::NormalizeRangeIndex(g_voltage_range_to_set[i])];
    char part[16] = {0};
    if (voltage >= 10.0f) {
      std::snprintf(part, sizeof(part), " %.1fV ", voltage);
    } else {
      std::snprintf(part, sizeof(part), " %.2fV ", voltage);
    }
    SerialWrite(part);
  }
  SerialPrintln();

  SetAdcVoltageRanges(g_voltage_range_to_set);
  SerialPrintln("[OASIS] Voltage ranges set.");
  SerialPrintln("[OASIS] OK");
  SerialPrintln();
}

void HandleGetVoltageRange() {
  GetAdcVoltageRanges(&g_voltage_ranges_got);

  SerialPrintln("[OASIS] Voltage ranges currently set:");
  SerialPrintln("[OASIS]   CH1    CH2    CH3    CH4    CH5    CH6    CH7    CH8");
  SerialWrite("[OASIS] ");
  for (std::size_t i = 0; i < oasis::core::kChannels; ++i) {
    float voltage = kVoltageRangeIdMap[g_voltage_ranges_got[i] % kVoltageRangeIdMap.size()];
    char part[16] = {0};
    if (voltage >= 10.0f) {
      std::snprintf(part, sizeof(part), " %.1fV ", voltage);
    } else {
      std::snprintf(part, sizeof(part), " %.2fV ", voltage);
    }
    SerialWrite(part);
  }
  SerialPrintln();
  SerialPrintln();
}

void HandleSetOversampling(const std::vector<std::string>& args) {
  if (args.empty()) {
    SerialPrintln("[OASIS] ERROR - OASIS.SetOversampling requires one parameter.");
    return;
  }

  int value = static_cast<int>(std::strtof(args[0].c_str(), nullptr));
  if (value >= 0 && value <= 8) {
    // Keep the runtime value in sync so a following OASIS.Sample(...) uses the
    // commanded factor instead of recovering it from an ADC register readback.
    g_oversampling_factor = static_cast<uint8_t>(value);
    SetOversamplingFactor(static_cast<uint8_t>(value));
    SerialPrintln("[OASIS] Oversampling factor set.");
    SerialPrintln("[OASIS] OK");
    SerialPrintln();
  } else {
    SerialPrintf("[OASIS] ERROR - Invalid oversampling factor id: %d\r\n", value);
    SetLedStateError();
    SoundMinorError();
  }
}

void HandleIdentify() {
  SerialPrintln("[OASIS] Running identify sequence...");
  IdentifyAnimation();
  if (g_wifi_started.load()) {
    SetLedWifiEnabled();
  } else {
    SetLedWifiDisabled();
  }
  SetLedStateReady();
  SerialPrintln("[OASIS] OK");
}

bool HandleSetDeviceInfoArgs(const std::vector<std::string>& args, std::string* error) {
  return ApplyDeviceInfoArgs(args, error);
}

void HandleReboot() {
  if (!AcquireSamplingMutex()) {
    SerialPrintln("[OASIS] ERROR - Cannot reboot while sampling is active.");
    return;
  }
  SerialPrintln("[OASIS] Rebooting...");
  tinyusb_cdcacm_write_flush(kUsbCdcPort, pdMS_TO_TICKS(50));
  if (tud_inited()) {
    tud_disconnect();
    vTaskDelay(pdMS_TO_TICKS(250));
  }
  ReleaseSamplingMutex();
  vTaskDelay(pdMS_TO_TICKS(100));
  esp_restart();
}

std::string ToUpperAscii(const std::string& value);

void HandleDeleteStoredCapture(const std::vector<std::string>& args) {
  if (args.empty() || IsWhitespaceOnly(args[0])) {
    SerialPrintln("[OASIS] ERROR - Delete requires a filename base.");
    return;
  }

  if (!EnsureStorageMountedToApp("delete-capture")) {
    SerialPrintln("[OASIS] ERROR - SD card is not mounted for application access.");
    return;
  }

  const std::string base = SanitizeFilenameBase(Trim(args[0]));
  bool removed_any = false;
  removed_any = RemoveFileIfExists(BuildSdPath(base, ".OASISmeta")) || removed_any;
  removed_any = RemoveFileIfExists(BuildSdPath(base, ".OASISraw")) || removed_any;
  removed_any = RemoveFileIfExists(BuildSdPath(base + "_PRE", ".OASISraw")) || removed_any;

  if (!removed_any) {
    SerialPrintf("[OASIS] WARNING - No capture files found for %s\r\n", base.c_str());
  }

  RequestUsbStorageRefresh();
  SerialPrintln("[OASIS] OK");
}

std::string ToUpperAscii(const std::string& value) {
  std::string out = value;
  for (char& c : out) {
    if (c >= 'a' && c <= 'z') {
      c = static_cast<char>(c - 'a' + 'A');
    }
  }
  return out;
}

bool SplitScpiOperation(const std::string& line, std::string* op, std::string* params) {
  if (op == nullptr || params == nullptr) {
    return false;
  }
  const std::string trimmed = Trim(line);
  if (trimmed.empty()) {
    return false;
  }

  std::size_t split = trimmed.find(' ');
  if (split == std::string::npos) {
    *op = trimmed;
    params->clear();
  } else {
    *op = Trim(trimmed.substr(0, split));
    *params = Trim(trimmed.substr(split + 1));
  }

  return !op->empty();
}

bool IsLikelyScpiCommandLine(const std::string& line) {
  return !line.empty() && (line[0] == '*' || line.find(':') != std::string::npos);
}

void EmitScpiSerialResponse(const std::string& payload, bool framed, uint8_t version) {
  if (framed) {
    SerialPrintln(oasis::core::BuildScpiFrame(version, payload));
  } else {
    SerialPrintln(payload);
  }
}

std::string BuildScpiHelpLine() {
  return "CMDS,*IDN?,SYST:VERS?,SYST:PROTO?,SYST:HELP?,SYST:INFO?,SYST:RAWINFO?,SYST:INFO <arch,hwmaj,hwmin,adcbits,teds,wss,name>,SYST:MUTE,SYST:UNMUTE,SYST:IDENT,SYST:REBOOT,NET:WIFI?,NET:WIFI ON|OFF,CONF:SPARAM,CONF:SPARAM?,CONF:VOLT,CONF:VOLT?,CONF:OVER,CONF:OVER?,ACQ:ABOR,ACQ:SAMPLE,ACQ:SAMPLE?,ACQ:LIVE,STOR:DELETE";
}

bool HandleScpiSerialCommand(const std::string& scpi_line, bool framed, uint8_t version) {
  std::string op;
  std::string params;
  if (!SplitScpiOperation(scpi_line, &op, &params)) {
    return false;
  }

  const std::string op_upper = ToUpperAscii(op);

  if (op_upper == "*IDN?") {
    EmitScpiSerialResponse("IDN,OASIS,DAQ," + g_device_info.device_name + "," + g_device_info.fw_version,
                           framed, version);
    return true;
  }

  if (op_upper == "SYST:VERS?") {
    EmitScpiSerialResponse("FW," + g_device_info.fw_version, framed, version);
    return true;
  }

  if (op_upper == "SYST:PROTO?") {
    EmitScpiSerialResponse("PROTO,PV" + std::to_string(oasis::core::kScpiProtocolVersion) +
                               ",CRC16-CCITT-FALSE",
                           framed, version);
    return true;
  }

  if (op_upper == "SYST:HELP?") {
    EmitScpiSerialResponse(BuildScpiHelpLine(), framed, version);
    return true;
  }

  if (op_upper == "SYST:INFO?") {
    PrintFormattedDeviceInfo();
    EmitScpiSerialResponse("OK", framed, version);
    return true;
  }

  if (op_upper == "SYST:RAWINFO?") {
    PrintRawDeviceInfo();
    EmitScpiSerialResponse("OK", framed, version);
    return true;
  }

  if (op_upper == "SYST:INFO") {
    std::string error;
    if (!HandleSetDeviceInfoArgs(oasis::core::SplitCsv(params), &error)) {
      EmitScpiSerialResponse("ERR," + error, framed, version);
      SetLedStateError();
      SoundMinorError();
      return true;
    }
    EmitScpiSerialResponse("OK", framed, version);
    return true;
  }

  if (op_upper == "SYST:MUTE") {
    SetSoundsDisabled();
    EmitScpiSerialResponse("OK", framed, version);
    return true;
  }

  if (op_upper == "SYST:UNMUTE") {
    SetSoundsEnabled();
    EmitScpiSerialResponse("OK", framed, version);
    return true;
  }

  if (op_upper == "SYST:IDENT") {
    HandleIdentify();
    EmitScpiSerialResponse("OK", framed, version);
    return true;
  }

  if (op_upper == "SYST:REBOOT") {
    EmitScpiSerialResponse("OK", framed, version);
    HandleReboot();
    return true;
  }

  if (op_upper == "NET:WIFI?") {
    EmitScpiSerialResponse(std::string("WIFI,") + (g_wifi_started.load() ? "1" : "0"), framed,
                           version);
    return true;
  }

  if (op_upper == "NET:WIFI") {
    const std::string value_upper = ToUpperAscii(params);
    if (value_upper == "1" || value_upper == "ON") {
      StartWiFiAp();
      SetWifiPreference(true);
      EmitScpiSerialResponse("OK", framed, version);
      return true;
    }
    if (value_upper == "0" || value_upper == "OFF") {
      StopWiFiAp();
      SetWifiPreference(false);
      EmitScpiSerialResponse("OK", framed, version);
      return true;
    }
    EmitScpiSerialResponse("ERR,NET:WIFI expects ON/OFF", framed, version);
    return true;
  }

  if (op_upper == "CONF:SPARAM") {
    HandleSetSamplingParams(oasis::core::SplitCsv(params));
    EmitScpiSerialResponse("OK", framed, version);
    return true;
  }

  if (op_upper == "CONF:SPARAM?") {
    EmitScpiSerialResponse(BuildStoredSamplingParamsCsv(), framed, version);
    return true;
  }

  if (op_upper == "CONF:VOLT") {
    HandleSetVoltageRange(oasis::core::SplitCsv(params));
    EmitScpiSerialResponse("OK", framed, version);
    return true;
  }

  if (op_upper == "CONF:VOLT?") {
    std::string out = "VOLT";
    for (std::size_t i = 0; i < oasis::core::kChannels; ++i) {
      uint8_t idx = oasis::core::NormalizeRangeIndex(g_voltage_range_to_set[i]);
      out += "," + std::to_string(oasis::core::UserRangeIdFromIndex(idx));
    }
    EmitScpiSerialResponse(out, framed, version);
    return true;
  }

  if (op_upper == "CONF:OVER") {
    HandleSetOversampling(oasis::core::SplitCsv(params));
    EmitScpiSerialResponse("OK", framed, version);
    return true;
  }

  if (op_upper == "CONF:OVER?") {
    EmitScpiSerialResponse("OVER," + std::to_string(GetOversamplingFactor()), framed, version);
    return true;
  }

  if (op_upper == "ACQ:ABOR") {
    g_live_abort_requested = true;
    EmitScpiSerialResponse("OK", framed, version);
    return true;
  }

  if (op_upper == "ACQ:LIVE") {
    HandleLiveStream(oasis::core::SplitCsv(params));
    EmitScpiSerialResponse("OK", framed, version);
    return true;
  }

  if (op_upper == "ACQ:SAMPLE" || op_upper == "ACQ:SAMPLE?") {
    HandleSampleCommand(oasis::core::SplitCsv(params));
    return true;
  }

  if (op_upper == "DATA:SEND") {
    HandleSendData(oasis::core::SplitCsv(params));
    return true;
  }

  if (op_upper == "STOR:DELETE") {
    HandleDeleteStoredCapture(oasis::core::SplitCsv(params));
    return true;
  }

  return false;
}

void HandleSerialCommand(const std::string& line) {
  const std::string trimmed = Trim(line);
  if (trimmed.empty()) {
    return;
  }

  if (oasis::core::LooksLikeScpiFrame(trimmed)) {
    oasis::core::ScpiFrame frame;
    std::string error;
    if (!oasis::core::ParseScpiFrame(trimmed, &frame, &error)) {
      SerialPrintf("[OASIS] ERROR - Invalid SCPI frame: %s\r\n", error.c_str());
      SetLedStateError();
      SoundMinorError();
      return;
    }

    if (frame.version != oasis::core::kScpiProtocolVersion) {
      SerialPrintln(oasis::core::BuildScpiFrame(frame.version, "ERR,Unsupported protocol version"));
      SetLedStateError();
      SoundMinorError();
      return;
    }

    SetLedStateReady();
    if (!HandleScpiSerialCommand(frame.command, true, frame.version)) {
      SerialPrintln(oasis::core::BuildScpiFrame(frame.version, "ERR,Unknown SCPI command"));
      SetLedStateError();
      SoundMinorError();
    }
    return;
  }

  if (IsLikelyScpiCommandLine(trimmed)) {
    SetLedStateReady();
    if (!HandleScpiSerialCommand(trimmed, false, oasis::core::kScpiProtocolVersion)) {
      SerialPrintf("[OASIS] ERROR - SCPI command is not valid: %s\r\n", trimmed.c_str());
      SetLedStateError();
      SoundMinorError();
    }
    return;
  }

  oasis::core::SerialCommand command;
  if (!oasis::core::ParseSerialCommand(trimmed, &command)) {
    return;
  }

  SetLedStateReady();

  if (command.name == "OASIS.SetSamplingParams") {
    HandleSetSamplingParams(command.args);
  } else if (command.name == "OASIS.GetSamplingParams") {
    HandleGetSamplingParams();
  } else if (command.name == "OASIS.LiveStream") {
    HandleLiveStream(command.args);
  } else if (command.name == "OASIS.Abort") {
    g_live_abort_requested = true;
    SerialPrintln("[OASIS] Abort requested.");
  } else if (command.name == "OASIS.Sample") {
    HandleSampleCommand(command.args);
  } else if (command.name == "OASIS.SendData") {
    HandleSendData(command.args);
  } else if (command.name == "OASIS.SetVoltageRange") {
    HandleSetVoltageRange(command.args);
  } else if (command.name == "OASIS.GetVoltageRange") {
    HandleGetVoltageRange();
  } else if (command.name == "OASIS.SetOversampling") {
    HandleSetOversampling(command.args);
  } else if (command.name == "OASIS.Mute") {
    SetSoundsDisabled();
    SerialPrintln("[OASIS] OK");
  } else if (command.name == "OASIS.Unmute") {
    SetSoundsEnabled();
    SerialPrintln("[OASIS] OK");
  } else if (command.name == "OASIS.Identify") {
    HandleIdentify();
  } else if (command.name == "OASIS.Reboot") {
    HandleReboot();
  } else if (command.name == "OASIS.DeleteData") {
    HandleDeleteStoredCapture(command.args);
  } else if (command.name == "OASIS.EnableWiFi") {
    StartWiFiAp();
    SetWifiPreference(true);
    SerialPrintln("[OASIS] OK");
  } else if (command.name == "OASIS.DisableWiFi") {
    StopWiFiAp();
    SetWifiPreference(false);
    SerialPrintln("[OASIS] OK");
  } else if (command.name == "OASIS.SetDeviceInfo") {
    std::string error;
    if (!HandleSetDeviceInfoArgs(command.args, &error)) {
      SerialPrintf("[OASIS] ERROR - OASIS.SetDeviceInfo: %s\r\n", error.c_str());
      SetLedStateError();
      SoundMinorError();
    } else {
      SerialPrintln("[OASIS] Device information set.");
      SerialPrintln("[OASIS] OK");
    }
  } else if (command.name == "OASIS.Info") {
    PrintFormattedDeviceInfo();
  } else if (command.name == "OASIS.RawInfo") {
    PrintRawDeviceInfo();
  } else {
    SerialPrintf("[OASIS] ERROR - Command is not valid: %s\r\n", command.name.c_str());
    SetLedStateError();
    SoundMinorError();
  }
}
