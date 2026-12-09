
void SendSocketAll(int socket_fd, const void* data, size_t len) {
  const uint8_t* ptr = static_cast<const uint8_t*>(data);
  size_t sent = 0;
  while (sent < len) {
    int n = send(socket_fd, ptr + sent, len - sent, 0);
    if (n <= 0) {
      return;
    }
    sent += static_cast<size_t>(n);
  }
}

void HandleTcpSampleQuery(int client_fd, const std::string& params_string) {
  if (!AcquireSamplingMutex()) {
    const char* busy = "ERR: Sampling already active\n";
    SendSocketAll(client_fd, busy, std::strlen(busy));
    return;
  }

  LoadSamplingParams();

  oasis::core::TcpSampleRequest request{};
  std::string error;
  if (!oasis::core::ParseTcpSampleQuery(params_string, g_sampling_params, &request, &error)) {
    // Unrecognised parameter shape: fall back to parameters already stored on
    // the device so acquisition still succeeds. The 10-token EVERY format and
    // stock 13/14-token format are both parsed exactly above.
    SerialPrintf("[OASIS] TCP: sample params '%s' not compatible (%s); using stored params.\r\n",
                 params_string.c_str(), error.c_str());
    request = oasis::core::TcpSampleRequest{};
    if (!oasis::core::ParseTcpSampleQuery("", g_sampling_params, &request, &error)) {
      const char* msg = "ERR: Could not resolve sampling parameters\n";
      SendSocketAll(client_fd, msg, std::strlen(msg));
      ReleaseSamplingMutex();
      return;
    }
  } else {
    // Report the effective parameters so the GUI-set values can be verified.
    char ranges[64] = {0};
    std::size_t pos = 0;
    for (std::size_t i = 0; i < oasis::core::kChannels && pos < sizeof(ranges) - 1; ++i) {
      const int written = std::snprintf(ranges + pos, sizeof(ranges) - pos, "%s%d",
                                        i == 0 ? "" : ",",
                                        oasis::core::UserRangeIdFromIndex(request.params.voltage_ranges[i]));
      if (written <= 0) break;
      pos += static_cast<std::size_t>(written);
    }
    SerialPrintf("[OASIS] TCP: params t=%.3fs f=%.0fHz ranges=[%s] ovr=%d trig=%d\r\n",
                 request.params.t_sample, request.params.f_sample, ranges,
                 request.params.oversampling_factor, request.params.trigger_mode ? 1 : 0);
  }

  ApplySamplingParamsToRuntime(request.params);

  if (request.has_filename) {
    g_sample_filename = request.filename;
  } else {
    g_sample_filename = NextAvailableFilename("tcp_sample_", g_tcp_sample_count);
  }

  if (request.has_filename) {
    if (PathExists(BuildSdPath(g_sample_filename, ".OASISmeta")) ||
        PathExists(BuildSdPath(g_sample_filename, ".OASISraw"))) {
      const char* msg = "ERR: File already exists. Choose another filename.\n";
      SendSocketAll(client_fd, msg, std::strlen(msg));
      ReleaseSamplingMutex();
      return;
    }
  }

  const char* status = "OASIS: Sampling...\n";
  SendSocketAll(client_fd, status, std::strlen(status));

  std::string distributed_error;
  if (!PerformDistributedMasterSampleFromRuntime(g_sample_filename, &distributed_error)) {
    std::string msg = "ERR: " + distributed_error + "\n";
    SendSocketAll(client_fd, msg.data(), msg.size());
    ReleaseSamplingMutex();
    return;
  }

  if (!EnsureStorageMountedToApp("tcp-send")) {
    const char* msg = "ERR: SD card not available for application access\n";
    SendSocketAll(client_fd, msg, std::strlen(msg));
    ReleaseSamplingMutex();
    return;
  }

  std::string data_path = BuildSdPath(g_sample_filename, ".OASISraw");
  FILE* file = std::fopen(data_path.c_str(), "rb");
  if (file == nullptr) {
    const char* msg = "ERR: Could not open data file\n";
    SendSocketAll(client_fd, msg, std::strlen(msg));
    ReleaseSamplingMutex();
    return;
  }

  std::fseek(file, 0, SEEK_END);
  long data_len = std::ftell(file);
  std::fseek(file, 0, SEEK_SET);

  std::string len_str = std::to_string(data_len);
  std::string header = "#" + std::to_string(len_str.length()) + len_str;
  SendSocketAll(client_fd, header.data(), header.size());

  uint8_t buffer[512];
  while (!std::feof(file)) {
    size_t n = std::fread(buffer, 1, sizeof(buffer), file);
    if (n > 0) {
      SendSocketAll(client_fd, buffer, n);
    }
  }
  std::fclose(file);
  const char newline = '\n';
  SendSocketAll(client_fd, &newline, 1);

  RequestUsbStorageRefresh();
  ReleaseSamplingMutex();
}

// TCP live waveform stream: sample + record to TF card exactly like the
// normal TCP acquisition, but also push decimated binary waveform frames to
// the client while the ADC is converting. At the end the full .OASISraw file
// is returned as an SCPI binary block so the host can still save H5/MAT.
bool HandleTcpLiveStreamQuery(int client_fd, const std::string& params_string) {
  if (!AcquireSamplingMutex()) {
    const char* busy = "ERR: Sampling already active\n";
    SendSocketAll(client_fd, busy, std::strlen(busy));
    return false;
  }

  LoadSamplingParams();

  oasis::core::TcpSampleRequest request{};
  std::string error;
  if (!oasis::core::ParseTcpSampleQuery(params_string, g_sampling_params, &request, &error)) {
    request = oasis::core::TcpSampleRequest{};
    if (!oasis::core::ParseTcpSampleQuery("", g_sampling_params, &request, &error)) {
      const char* msg = "ERR: Could not resolve sampling parameters\n";
      SendSocketAll(client_fd, msg, std::strlen(msg));
      ReleaseSamplingMutex();
      return false;
    }
  }

  ApplySamplingParamsToRuntime(request.params);

  if (request.has_filename) {
    g_sample_filename = request.filename;
  } else {
    g_sample_filename = NextAvailableFilename("tcp_live_", g_tcp_sample_count);
  }
  if (request.has_filename &&
      (PathExists(BuildSdPath(g_sample_filename, ".OASISmeta")) ||
       PathExists(BuildSdPath(g_sample_filename, ".OASISraw")))) {
    const char* msg = "ERR: File already exists. Choose another filename.\n";
    SendSocketAll(client_fd, msg, std::strlen(msg));
    ReleaseSamplingMutex();
    return false;
  }

  // Frame-rate-optimal decimation: keep displayed points/frame <= cap while
  // targeting kStreamTargetFps. <=8 kHz streams every sample; higher rates are
  // decimated so WiFi stays well below its throughput ceiling.
  const float fs = g_f_sample > 0.0f ? g_f_sample : request.params.f_sample;
  int decim = static_cast<int>(std::ceil(
      fs / (static_cast<float>(kStreamTargetFps) * kStreamMaxPointsPerFrame)));
  if (decim < 1) {
    decim = 1;
  }
  int points = static_cast<int>(
      std::lround(fs / (decim * static_cast<float>(kStreamTargetFps))));
  if (points < kStreamMinPointsPerFrame) {
    points = kStreamMinPointsPerFrame;
  }
  if (points > kStreamMaxPointsPerFrame) {
    points = kStreamMaxPointsPerFrame;
  }

  g_tcp_stream_decim = decim;
  g_tcp_stream_points_per_frame = points;
  g_tcp_stream_index = 0;
  g_tcp_stream_page = 1;
  g_tcp_stream_raw_counter = 0;
  g_tcp_stream_packet_to_send = false;
  g_tcp_stream_packet_len = 0;
  g_tcp_stream_seq = 0;
  g_tcp_stream_abort = false;

  // Static sender task: no runtime heap, immune to the fragmentation that
  // affects dynamic task creation on this PSRAM-less board.
  TaskHandle_t sender = xTaskCreateStaticPinnedToCore(
      TcpStreamSenderTask, "TcpStreamSender", 4096 / sizeof(StackType_t), nullptr, 4,
      g_tcp_stream_sender_stack, &g_tcp_stream_sender_tcb, 0);
  if (sender == nullptr) {
    const char* msg = "ERR: Could not start stream sender\n";
    SendSocketAll(client_fd, msg, std::strlen(msg));
    ReleaseSamplingMutex();
    return false;
  }

  g_tcp_stream_active = true;
  SerialPrintf("[OASIS] TCP live stream: fs=%.0fHz decim=%d pts/frame=%d (~%dfps).\r\n",
               static_cast<double>(fs), decim, points, kStreamTargetFps);
  const char* status = "OASIS: Streaming...\n";
  SendSocketAll(client_fd, status, std::strlen(status));

  std::string distributed_error;
  if (!PerformDistributedMasterSampleFromRuntime(g_sample_filename, &distributed_error)) {
    std::string msg = "ERR: " + distributed_error + "\n";
    SendSocketAll(client_fd, msg.data(), msg.size());
    g_tcp_stream_active = false;
    int guard = 0;
    while (g_tcp_stream_packet_to_send && guard++ < 500) {
      vTaskDelay(pdMS_TO_TICKS(1));
    }
    ReleaseSamplingMutex();
    return false;
  }

  // Drain any frame still buffered before ending the stream.
  int guard = 0;
  while (g_tcp_stream_packet_to_send && guard++ < 500) {
    vTaskDelay(pdMS_TO_TICKS(1));
  }
  g_tcp_stream_active = false;
  vTaskDelay(pdMS_TO_TICKS(5));

  if (!EnsureStorageMountedToApp("tcp-live-send")) {
    const char* msg = "ERR: SD card not available for application access\n";
    SendSocketAll(client_fd, msg, std::strlen(msg));
    ReleaseSamplingMutex();
    return false;
  }

  std::string data_path = BuildSdPath(g_sample_filename, ".OASISraw");
  FILE* file = std::fopen(data_path.c_str(), "rb");
  if (file == nullptr) {
    const char* msg = "ERR: Could not open data file\n";
    SendSocketAll(client_fd, msg, std::strlen(msg));
    ReleaseSamplingMutex();
    return false;
  }

  std::fseek(file, 0, SEEK_END);
  long data_len = std::ftell(file);
  std::fseek(file, 0, SEEK_SET);

  std::string len_str = std::to_string(data_len);
  std::string header = "#" + std::to_string(len_str.length()) + len_str;
  SendSocketAll(client_fd, header.data(), header.size());

  uint8_t buffer[512];
  while (!std::feof(file)) {
    size_t n = std::fread(buffer, 1, sizeof(buffer), file);
    if (n > 0) {
      SendSocketAll(client_fd, buffer, n);
    }
  }
  std::fclose(file);
  const char newline = '\n';
  SendSocketAll(client_fd, &newline, 1);

  RequestUsbStorageRefresh();
  ReleaseSamplingMutex();
  return true;
}

// Minimal legacy string responses kept for the stock 4.3.2 TCP API contract.
// Everything else is delegated to HandleSerialCommand() so that WiFi clients
// get the exact same device control surface as USB CDC clients.
void HandleTcpLegacyCommand(int client_fd, const std::string& command) {
  if (command == "*IDN?") {
    std::string idn = "OASIS,DAQ," + g_device_info.device_name + ",2025\r\n";
    SendSocketAll(client_fd, idn.data(), idn.size());
    return;
  }
  if (command == "CONF:SPARAM?") {
    std::string sparam = BuildStoredSamplingParamsCsv() + "\r\n";
    SendSocketAll(client_fd, sparam.data(), sparam.size());
    return;
  }
  const char* err = "ERR: Unknown command\n";
  SendSocketAll(client_fd, err, std::strlen(err));
}

// Handle one command received over TCP with full serial-command parity.
// Returns false when the caller should stop serving this client.
bool HandleTcpCommandLine(int client_fd, const std::string& command) {
  if (command.empty()) {
    return true;
  }

  // --- Acquisition: stream the .OASISraw file back as an SCPI binary block.
  // Accept the stock "ACQ:SAMPLE?<params>" plus newer GUI variants such as
  // "ACQ:SAMPLE:EVERY:<params>" / "ACQ:SAMPLE:<params>".
  // --- Live waveform stream: binary frames during sampling + full file after.
  // Distinct command prefix so stock ACQ:SAMPLE? and the entire official
  // serial command set remain byte-for-byte compatible.
  bool is_live_stream = (command.rfind("ACQ:STREAM?", 0) == 0);
  if (!is_live_stream && command.rfind("ACQ:STREAM:", 0) == 0) {
    is_live_stream = true;
  }
  if (is_live_stream) {
    SetLedStateArmed();
    SoundArmed();
    std::string params;
    std::size_t mark = command.find('?');
    if (mark == std::string::npos || mark + 1 >= command.size()) {
      mark = command.find(':');
    }
    if (mark != std::string::npos && mark + 1 < command.size()) {
      params = Trim(command.substr(mark + 1));
      if (params.rfind("EVERY:", 0) == 0) {
        params = Trim(params.substr(6));
      }
    }
    HandleTcpLiveStreamQuery(client_fd, params);
    return true;
  }

  bool is_sample = (command.rfind("ACQ:SAMPLE?", 0) == 0);
  if (!is_sample && command.rfind("ACQ:SAMPLE:", 0) == 0) {
    is_sample = true;
  }
  if (is_sample) {
    SetLedStateArmed();
    SoundArmed();

    std::string params;
    std::size_t mark = command.find('?');
    if (mark == std::string::npos || mark + 1 >= command.size()) {
      mark = command.find(':');
    }
    if (mark != std::string::npos && mark + 1 < command.size()) {
      params = Trim(command.substr(mark + 1));
      if (params.rfind("EVERY:", 0) == 0) {
        params = Trim(params.substr(6));
      }
    }

    // HandleTcpSampleQuery emits the "OASIS: Sampling..." status and the
    // SCPI binary block itself.
    HandleTcpSampleQuery(client_fd, params);
    return true;
  }

  // --- Legacy bare commands that predate the SCPI frame protocol.
  if (command == "*IDN?" || command == "CONF:SPARAM?") {
    HandleTcpLegacyCommand(client_fd, command);
    return true;
  }

  // --- Full serial command set (OASIS.*, SCPI frames, SYST:*, CONF:*, etc.).
  // SerialPrintf/SerialPrintln output is mirrored to this socket via
  // g_tcp_active_client_fd (set by the caller around this call).
  HandleSerialCommand(command);
  return true;
}

void HandleTcpClient(int client_fd) {
  std::string line;
  char c = 0;

  g_tcp_active_client_fd.store(client_fd, std::memory_order_release);
  while (recv(client_fd, &c, 1, 0) > 0) {
    if (c == '\r' || c == '\n') {
      std::string command = Trim(line);
      line.clear();
      if (command.empty()) {
        continue;
      }
      if (!HandleTcpCommandLine(client_fd, command)) {
        break;
      }
    } else {
      if (line.size() < 2048) {
        line.push_back(c);
      }
    }
  }
  g_tcp_active_client_fd.store(-1, std::memory_order_release);
}

void TcpServerTask(void*) {
  while (g_tcp_server_running.load()) {
    int listen_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (listen_fd < 0) {
      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }

    int opt = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(5025);

    if (bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        listen(listen_fd, 1) != 0) {
      close(listen_fd);
      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }

    g_tcp_listen_socket = listen_fd;

    while (g_tcp_server_running.load()) {
      sockaddr_in client_addr = {};
      socklen_t client_len = sizeof(client_addr);
      int client_fd = accept(listen_fd, reinterpret_cast<sockaddr*>(&client_addr), &client_len);
      if (client_fd < 0) {
        if (!g_tcp_server_running.load()) {
          break;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
        continue;
      }

      HandleTcpClient(client_fd);
      close(client_fd);
    }

    g_tcp_listen_socket = -1;
    close(listen_fd);
  }

  g_tcp_server_task = nullptr;
  vTaskDelete(nullptr);
}

void StartTcpServerTask() {
  if (g_tcp_server_running.load()) {
    return;
  }
  g_tcp_server_running = true;
  xTaskCreatePinnedToCore(TcpServerTask, "OasisTcpServer", 8192, nullptr, 4, &g_tcp_server_task,
                          0);
}

void StopTcpServer() {
  g_tcp_server_running = false;

  int listen_fd = g_tcp_listen_socket.load();
  if (listen_fd >= 0) {
    shutdown(listen_fd, SHUT_RDWR);
    close(listen_fd);
    g_tcp_listen_socket = -1;
  }

  int guard = 0;
  while (g_tcp_server_task != nullptr && guard++ < 200) {
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

void PollSyncPreambleDetector() {
  static int last_level = 0;
  static int legacy_pulse_count = 0;
  static int64_t pulse_window_start_us = 0;
  static int64_t rise_start_us = 0;
  const int64_t now_us = esp_timer_get_time();

  if (g_sync_master_broadcasting.load(std::memory_order_acquire) ||
      g_sync_external_request_pending.load(std::memory_order_acquire) ||
      g_sync_distributed_request_pending.load(std::memory_order_acquire)) {
    last_level = 0;
    legacy_pulse_count = 0;
    pulse_window_start_us = 0;
    rise_start_us = 0;
    return;
  }

  const int level = gpio_get_level(static_cast<gpio_num_t>(ADC_CONVST));
  const int64_t ignore_until_us =
      g_sync_ignore_legacy_until_us.load(std::memory_order_acquire);
  const bool ignore_legacy_sync = now_us < ignore_until_us;

  if (level != last_level) {
    if (level == 1) {
      rise_start_us = now_us;
    } else if (rise_start_us > 0) {
      const int64_t high_us = now_us - rise_start_us;
      rise_start_us = 0;

      if (high_us >= kOneWireStartPulseMinUs && high_us <= kOneWireStartPulseMaxUs) {
        std::vector<uint8_t> frame;
        std::string parse_error;
        OneWireDistributedAcquireCommand command;
        if (ReceiveOneWireFrameAfterStart(&frame) &&
            ParseDistributedAcquireFrame(frame, &command, &parse_error)) {
          g_sync_external_request_pending.store(false, std::memory_order_release);
          int64_t ignore_duration_us = static_cast<int64_t>(command.t_sample * 1000000.0f) +
                                       kSyncLegacyIgnoreMarginUs;
          if (ignore_duration_us < kSyncLegacyIgnoreMarginUs) {
            ignore_duration_us = kSyncLegacyIgnoreMarginUs;
          }
          g_sync_ignore_legacy_until_us.store(now_us + ignore_duration_us,
                                              std::memory_order_release);
          g_sync_distributed_request = command;
          g_sync_distributed_request_pending.store(true, std::memory_order_release);
          last_level = gpio_get_level(static_cast<gpio_num_t>(ADC_CONVST));
          legacy_pulse_count = 0;
          pulse_window_start_us = 0;
          return;
        }
      }

      if (!ignore_legacy_sync) {
        if (high_us >= kSyncLegacyPulseMinUs && high_us <= kSyncLegacyPulseMaxUs) {
          if (pulse_window_start_us == 0) {
            pulse_window_start_us = now_us;
          }
          ++legacy_pulse_count;
          if (legacy_pulse_count >= kSyncDetectMinLegacyPulses) {
            g_sync_external_request_pending.store(true, std::memory_order_release);
            legacy_pulse_count = 0;
            pulse_window_start_us = 0;
          }
        } else {
          legacy_pulse_count = 0;
          pulse_window_start_us = 0;
        }
      }
    }
  }

  if (ignore_legacy_sync) {
    last_level = level;
    legacy_pulse_count = 0;
    pulse_window_start_us = 0;
    return;
  }

  if (pulse_window_start_us != 0 && (now_us - pulse_window_start_us) > kSyncDetectWindowUs) {
    legacy_pulse_count = 0;
    pulse_window_start_us = 0;
  }

  last_level = level;
}
