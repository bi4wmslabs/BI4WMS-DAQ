inline void IRAM_ATTR ClearPendingBusyInterrupt() {
  REG_WRITE(GPIO_STATUS_W1TC_REG, (1UL << ADC_BUSY));
}

// Configure the spurious-BUSY-edge filter for the upcoming capture. Real
// end-of-conversion edges arrive one sample period apart, so anything much
// earlier cannot carry a new conversion result. External CONVST mode uses a
// wider tolerance because the true rate is only known from configuration.
void ArmBusyEdgeFilter(float f_sample, bool external_convst) {
  // 0.5 of a period on both drive and listen mode: the ISR-to-ISR spacing of
  // real edges jitters by a few µs (interrupt dispatch latency), and a wider
  // gate starts rejecting real conversions at 100 kHz.
  (void)external_convst;
  const float factor = 0.5f;
  const float ticks_per_us = static_cast<float>(esp_rom_get_cpu_ticks_per_us());
  const float max_gap_cycles = 1e6f * ticks_per_us;  // clamp gate to 1 second
  float gap_cycles = 0.0f;
  float period_cycles = 0.0f;
  if (f_sample > 0.0f) {
    period_cycles = (1e6f / f_sample) * ticks_per_us;
    gap_cycles = factor * period_cycles;
  }
  if (gap_cycles > max_gap_cycles) {
    gap_cycles = max_gap_cycles;
  }
  if (period_cycles > max_gap_cycles) {
    period_cycles = max_gap_cycles;
  }
  g_busy_period_cycles = static_cast<uint32_t>(period_cycles);
  g_busy_missed_conversions = 0;
  g_missed_fill_count = 0;
  g_busy_gap_min_cycles = static_cast<uint32_t>(gap_cycles);
  // Backdate the last-accept stamp so the first edge always passes the gate.
  g_busy_last_accept_cycles = esp_cpu_get_cycle_count() - g_busy_gap_min_cycles;
  g_busy_spurious_count = 0;
  g_conversion_count = 0;
  g_busy_rej_level_count = 0;
  g_busy_rej_gate_count = 0;
  g_busy_accept_gap_min_cycles = 0xFFFFFFFFU;
  g_busy_accept_gap_max_cycles = 0;
  g_busy_rej_gate_gap_min_cycles = 0xFFFFFFFFU;
}

void IRAM_ATTR GpioIsr(void*) {
  if (!g_adc_capture_active) {
    return;
  }
  // BUSY still high means a conversion is in progress, so this falling edge
  // was a glitch on the line, not an end-of-conversion event. Reading now
  // would advance the ADC's DOUT pointer and rotate all channels by one.
  if (((*kGpioInRegPtr >> ADC_BUSY) & 1U) != 0U) {
    g_busy_spurious_count = g_busy_spurious_count + 1;
    g_busy_rej_level_count = g_busy_rej_level_count + 1;
    return;
  }
  // Too soon after the previous accepted read: no new conversion can have
  // completed yet, so this edge is spurious as well.
  const uint32_t now_cycles = esp_cpu_get_cycle_count();
  const uint32_t gap_cycles = now_cycles - g_busy_last_accept_cycles;
  if (gap_cycles < g_busy_gap_min_cycles) {
    g_busy_spurious_count = g_busy_spurious_count + 1;
    g_busy_rej_gate_count = g_busy_rej_gate_count + 1;
    if (gap_cycles < g_busy_rej_gate_gap_min_cycles) {
      g_busy_rej_gate_gap_min_cycles = gap_cycles;
    }
    return;
  }
  if (g_oasis_busy) {
    g_fault_isr = true;
    return;
  }
  g_oasis_busy = true;
  g_busy_last_accept_cycles = now_cycles;
  // A gap of ~k periods means k-1 conversions never reached this handler
  // (merged edges or gate-rejected predecessors); flag them so the store
  // path can fill their slots and keep the sample index locked to the
  // shared CONVST pulse count. Skipped for the first conversion, whose gap
  // spans the arming delay.
  uint32_t missed = 0;
  if (g_conversion_count != 0U && g_busy_period_cycles != 0U) {
    const uint32_t periods =
        (gap_cycles + (g_busy_period_cycles >> 1)) / g_busy_period_cycles;
    if (periods > 1U) {
      missed = periods - 1U;
      if (missed > kMaxMissedConversionFill) {
        missed = kMaxMissedConversionFill;
      }
    }
  }
  g_busy_missed_conversions = missed;
  g_conversion_count = g_conversion_count + 1 + missed;
  if (gap_cycles < g_busy_accept_gap_min_cycles) {
    g_busy_accept_gap_min_cycles = gap_cycles;
  }
  if (gap_cycles > g_busy_accept_gap_max_cycles) {
    g_busy_accept_gap_max_cycles = gap_cycles;
  }
  RetrieveAdcSample();
}

// TCP live waveform tap. Read-only copy of one freshly sampled 18-byte frame
// into the static stream buffer at a fixed integer decimation. No allocation,
// no FPU, no blocking - safe to call from the BUSY ISR. The SD writer path is
// completely independent. If the previous frame has not been drained yet the
// new one is dropped (live preview prefers freshness over completeness).
inline void IRAM_ATTR TapTcpStreamSample(const uint8_t* src) {
  if (!g_tcp_stream_active) {
    return;
  }
  g_tcp_stream_raw_counter = g_tcp_stream_raw_counter + 1;
  if (g_tcp_stream_raw_counter < g_tcp_stream_decim) {
    return;
  }
  g_tcp_stream_raw_counter = 0;
  uint8_t* dst =
      (((g_tcp_stream_page & 1) != 0) ? g_tcp_stream_cache_a : g_tcp_stream_cache_b) +
      (g_tcp_stream_index * kBytesPerSample);
  for (int b = 0; b < kBytesPerSample; ++b) {
    dst[b] = src[b];
  }
  g_tcp_stream_index = g_tcp_stream_index + 1;
  if (g_tcp_stream_index >= g_tcp_stream_points_per_frame) {
    if (g_tcp_stream_packet_to_send) {
      g_tcp_stream_index = 0;  // sender not ready: drop this frame
    } else {
      g_tcp_stream_packet_len = g_tcp_stream_index * kBytesPerSample;
      g_tcp_stream_packet_to_send = true;
      g_tcp_stream_index = 0;
      g_tcp_stream_page = g_tcp_stream_page + 1;
    }
  }
}

void IRAM_ATTR RetrieveAdcSample() {
  if (g_live_stream_active) {
    uint8_t* live_dst =
        (((g_live_cache_page & 1) != 0) ? g_live_cache_a : g_live_cache_b) +
        (g_live_cache_index * kBytesPerSample);
    ADC_CS_CLR();
    g_channel_overload_mask |= ReadAdcSample18(live_dst);
    ADC_CS_SET();

    if (g_drop_first_sample_pending) {
      g_drop_first_sample_pending = false;
      ClearPendingBusyInterrupt();
      g_oasis_busy = false;
      return;
    }

    g_live_cache_index = g_live_cache_index + 1;
    g_sample_count = g_sample_count + 1;

    if (g_live_cache_index >= g_live_chunk_samples) {
      if (g_live_packet_to_send) {
        g_fault_sd = true;
      }
      g_live_cache_index = 0;
      g_live_cache_page = g_live_cache_page + 1;
      g_live_packet_len = static_cast<int>(g_live_chunk_samples) * kBytesPerSample;
      g_live_packet_to_send = true;
    }

    ClearPendingBusyInterrupt();
    g_oasis_busy = false;
    return;
  }

  // Continuous (slave-side triggered sync) captures have no sample limit:
  // only the master knows when the trigger fired, so slaves record the whole
  // CONVST stream and trim to the trailing trigger window afterwards.
  if (!g_continuous_capture && g_sample_count >= g_n_sample) {
    g_oasis_busy = false;
    return;
  }

  ADC_CS_CLR();
  if (!g_triggered && g_trigger_mode) {
    uint8_t* pre_dst = g_oasis_cache_pre + (g_pre_cache_index * kBytesPerSample);
    g_channel_overload_mask |= ReadAdcSample18(pre_dst);

    // Fill ring slots for conversions whose BUSY edges were merged or
    // rejected: duplicate the current reading so the newest sample stays at
    // the ring head and the entry count matches the CONVST pulse count.
    uint32_t fill = g_busy_missed_conversions;
    g_busy_missed_conversions = 0;
    while (fill != 0U) {
      fill = fill - 1U;
      const int next_idx = (g_pre_cache_index + 1) % kPreCacheSize;
      uint8_t* fill_dst = g_oasis_cache_pre + (next_idx * kBytesPerSample);
      for (int i = 0; i < kBytesPerSample; ++i) {
        fill_dst[i] = pre_dst[i];
      }
      g_pre_cache_index = next_idx;
      pre_dst = fill_dst;
      g_missed_fill_count = g_missed_fill_count + 1;
    }

    uint32_t adc_code = 0;
    for (int i = 0; i < kBytesPerSample; ++i) {
      adc_code += ((pre_dst[i] & 1U) << (17 - i));
    }
    // Sign-extend the 18-bit two's-complement channel-1 code and compare in
    // the integer domain: this ISR runs at interrupt level 3, where any FPU
    // instruction raises a coprocessor exception and panics the chip.
    int32_t signed_code = static_cast<int32_t>(adc_code);
    if ((adc_code & 0x20000U) != 0U) {
      signed_code -= 0x40000;
    }

    if (signed_code > g_trigger_level_code) {
      g_triggered = true;
      g_trigger_signal = true;

      uint8_t* dst =
          (((g_cache_page & 1) != 0) ? g_oasis_cache_a : g_oasis_cache_b) +
          (g_cache_index * kBytesPerSample);
      for (int i = 0; i < kBytesPerSample; ++i) {
        dst[i] = pre_dst[i];
      }
      TapTcpStreamSample(dst);
      ++g_cache_index;
      g_sample_count = g_sample_count + 1;
    } else {
      g_pre_cache_index = (g_pre_cache_index + 1) % kPreCacheSize;
    }
  } else {
    uint8_t* dst =
        (((g_cache_page & 1) != 0) ? g_oasis_cache_a : g_oasis_cache_b) +
        (g_cache_index * kBytesPerSample);
    g_channel_overload_mask |= ReadAdcSample18(dst);
    TapTcpStreamSample(dst);

    if (g_drop_first_sample_pending) {
      g_drop_first_sample_pending = false;
    } else {
      ++g_cache_index;

      if (g_cache_index == kCacheSize) {
        if (g_packet_to_write.load(std::memory_order_acquire)) {
          g_fault_sd = true;
        }
        g_full_packet_page.store(g_cache_page, std::memory_order_relaxed);
        g_cache_index = 0;
        ++g_cache_page;
        g_packet_to_write.store(true, std::memory_order_release);
      }
      g_sample_count = g_sample_count + 1;

      // Fill slots for conversions whose BUSY edges were merged or rejected
      // (see GpioIsr): duplicate the current reading so this board's sample
      // index keeps matching the shared CONVST pulse count.
      uint32_t fill = g_busy_missed_conversions;
      g_busy_missed_conversions = 0;
      while (fill != 0U) {
        fill = fill - 1U;
        if (!g_continuous_capture && g_sample_count >= g_n_sample) {
          break;
        }
        uint8_t* fill_dst =
            (((g_cache_page & 1) != 0) ? g_oasis_cache_a : g_oasis_cache_b) +
            (g_cache_index * kBytesPerSample);
        for (int i = 0; i < kBytesPerSample; ++i) {
          fill_dst[i] = dst[i];
        }
        ++g_cache_index;
        if (g_cache_index == kCacheSize) {
          if (g_packet_to_write.load(std::memory_order_acquire)) {
            g_fault_sd = true;
          }
          g_full_packet_page.store(g_cache_page, std::memory_order_relaxed);
          g_cache_index = 0;
          ++g_cache_page;
          g_packet_to_write.store(true, std::memory_order_release);
        }
        g_sample_count = g_sample_count + 1;
        g_missed_fill_count = g_missed_fill_count + 1;
      }
    }
  }

  if (g_convst_cutoff_armed && g_sample_count >= g_n_sample) {
    // Final sample stored: cut CONVST off the shared bus before LEDC can
    // emit another pulse (see g_convst_cutoff_armed). Clearing GPIO_ENABLE
    // is not enough — with the pin matrix-routed to LEDC the peripheral
    // controls the pad's output enable — so re-route the output select to
    // the GPIO core instead, whose OUT bit for this pin is 0.
    REG_WRITE(GPIO_FUNC0_OUT_SEL_CFG_REG + (ADC_CONVST * 4), SIG_GPIO_OUT_IDX);
    g_convst_cutoff_armed = false;
  }

  ADC_CS_SET();
  // Swallow any BUSY glitch that arrived while SCLK was toggling during the
  // readout above; otherwise it would re-fire the ISR and trigger a duplicate
  // read of the same conversion.
  ClearPendingBusyInterrupt();
  g_oasis_busy = false;
}

void SdWriterTask(void*) {
  const std::string path = BuildSdPath(g_sample_filename, ".OASISraw");
  FILE* file = std::fopen(path.c_str(), "wb");
  if (file == nullptr) {
    g_sd_writer_errno = errno;
    SerialPrintf("[OASIS] SD writer: fopen failed for '%s' (errno %d).\r\n",
                 path.c_str(), g_sd_writer_errno);
    g_fault_sd = true;
    g_packet_to_write.store(false, std::memory_order_release);
    g_write_last_packet.store(false, std::memory_order_release);
    g_sd_writer_ready = true;
    g_sd_writer_task = nullptr;
    vTaskDelete(nullptr);
    return;
  }
  g_sd_writer_errno = 0;

  g_sd_writer_ready = true;

  for (;;) {
    if (g_packet_to_write.load(std::memory_order_acquire)) {
      const int full_packet_page = g_full_packet_page.load(std::memory_order_relaxed);
      const size_t write_size = static_cast<size_t>(kCacheSize) * kBytesPerSample;
      size_t written = 0;
      if ((full_packet_page & 1) != 0) {
        written = std::fwrite(g_oasis_cache_a, 1, write_size, file);
      } else {
        written = std::fwrite(g_oasis_cache_b, 1, write_size, file);
      }
      if (written != write_size) {
        g_fault_sd = true;
      }
      g_packet_to_write.store(false, std::memory_order_release);
    }

    if (g_write_last_packet.load(std::memory_order_acquire)) {
      const int last_packet_page = g_last_packet_page.load(std::memory_order_relaxed);
      int samples = g_last_packet_samples.load(std::memory_order_relaxed);
      if (samples < 0) {
        samples = 0;
      }
      if (samples > kCacheSize) {
        samples = kCacheSize;
      }
      const size_t write_size = static_cast<size_t>(samples) * kBytesPerSample;
      size_t written = write_size;
      if (write_size > 0) {
        if ((last_packet_page & 1) != 0) {
          written = std::fwrite(g_oasis_cache_a, 1, write_size, file);
        } else {
          written = std::fwrite(g_oasis_cache_b, 1, write_size, file);
        }
        if (written != write_size) {
          g_fault_sd = true;
        }
      }

      if (!FlushAndCloseFile(file, path.c_str())) {
        g_fault_sd = true;
      }
      if (!g_fault_sd) {
        MarkUsbStorageDirty();
      }
      g_write_last_packet.store(false, std::memory_order_release);
      g_sd_writer_task = nullptr;
      vTaskDelete(nullptr);
      return;
    }

    vTaskDelay(pdMS_TO_TICKS(1));
  }
}

inline void AppendByteHex(std::string* out, uint8_t value) {
  static constexpr char kHexDigits[] = "0123456789ABCDEF";
  out->push_back(kHexDigits[(value >> 4) & 0x0F]);
  out->push_back(kHexDigits[value & 0x0F]);
}

void LiveSenderTask(void*) {
  while (g_live_stream_active || g_live_packet_to_send) {
    if (g_live_packet_to_send) {
      int send_page = g_live_cache_page - 1;
      uint8_t* buffer = (send_page % 2) != 0 ? g_live_cache_a : g_live_cache_b;
      int length_bytes = g_live_packet_len;
      if (length_bytes <= 0) {
        length_bytes = static_cast<int>(g_live_chunk_samples) * kBytesPerSample;
      }
      if (length_bytes > kLiveCacheSize * kBytesPerSample) {
        length_bytes = kLiveCacheSize * kBytesPerSample;
      }

      std::string hex_payload;
      hex_payload.reserve(static_cast<size_t>(length_bytes) * 2U + 16U);
      for (int i = 0; i < length_bytes; ++i) {
        AppendByteHex(&hex_payload, buffer[i]);
      }

      int samples_sent = length_bytes / kBytesPerSample;
      std::string out = "[LIVE] n=" + std::to_string(samples_sent) + " hex=" + hex_payload;
      SerialPrintln(out);

      g_live_packet_to_send = false;
      g_live_packet_len = 0;
    }
    vTaskDelay(pdMS_TO_TICKS(1));
  }

  g_live_sender_task = nullptr;
  vTaskDelete(nullptr);
}

// Push binary waveform frames to the active TCP client while sampling runs.
// Frame layout (little endian):
//   magic[4]='O','S','L','V' | n(uint16) | decim(uint16) | fs(float32) | seq(uint32)
//   payload = n * 18 bytes (same packed 8ch x 18-bit layout as .OASISraw)
// The header is sent as raw bytes; the framing is self-describing so the host
// can resynchronise after any dropped frame. Serialises all writes to the
// shared socket through g_tcp_stream_send_mutex.
void TcpStreamSenderTask(void*) {
  while (g_tcp_stream_active || g_tcp_stream_packet_to_send) {
    if (g_tcp_stream_packet_to_send) {
      const int send_page = g_tcp_stream_page - 1;
      uint8_t* buffer = (send_page % 2) != 0 ? g_tcp_stream_cache_a : g_tcp_stream_cache_b;
      int length_bytes = g_tcp_stream_packet_len;
      if (length_bytes > kStreamMaxPointsPerFrame * kBytesPerSample) {
        length_bytes = kStreamMaxPointsPerFrame * kBytesPerSample;
      }
      const int n_points = length_bytes / kBytesPerSample;
      const float effective_fs = g_f_sample / static_cast<float>(g_tcp_stream_decim);
      const uint32_t seq = g_tcp_stream_seq;
      g_tcp_stream_seq = g_tcp_stream_seq + 1;

      const int fd = g_tcp_active_client_fd.load(std::memory_order_acquire);
      if (fd >= 0 && g_tcp_stream_send_mutex != nullptr) {
        xSemaphoreTake(g_tcp_stream_send_mutex, portMAX_DELAY);
        uint8_t header[kStreamHeaderBytes];
        header[0] = kStreamMagic0;
        header[1] = kStreamMagic1;
        header[2] = kStreamMagic2;
        header[3] = kStreamMagic3;
        const uint16_t n16 = static_cast<uint16_t>(n_points);
        const uint16_t d16 = static_cast<uint16_t>(g_tcp_stream_decim);
        std::memcpy(header + 4, &n16, sizeof(n16));
        std::memcpy(header + 6, &d16, sizeof(d16));
        std::memcpy(header + 8, &effective_fs, sizeof(effective_fs));
        std::memcpy(header + 12, &seq, sizeof(seq));
        SendSocketAll(fd, header, sizeof(header));
        SendSocketAll(fd, buffer, static_cast<size_t>(length_bytes));
        xSemaphoreGive(g_tcp_stream_send_mutex);
      }
      g_tcp_stream_packet_to_send = false;
    }
    vTaskDelay(pdMS_TO_TICKS(1));
  }
  vTaskDelete(nullptr);
}

void AbortAndFinalizeWriter() {
  if (g_sd_writer_task == nullptr) {
    return;
  }

  TickType_t start = xTaskGetTickCount();
  while (g_packet_to_write.load(std::memory_order_acquire)) {
    if ((xTaskGetTickCount() - start) > pdMS_TO_TICKS(kWriterFinalizeTimeoutMs)) {
      SerialPrintln("[OASIS] ERROR - Timeout waiting SD writer packet flush.");
      g_fault_sd = true;
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(1));
  }

  if (g_sd_writer_task == nullptr) {
    return;
  }

  start = xTaskGetTickCount();
  g_last_packet_page.store(g_cache_page, std::memory_order_relaxed);
  g_last_packet_samples.store(g_cache_index, std::memory_order_relaxed);
  g_write_last_packet.store(true, std::memory_order_release);
  while (g_write_last_packet.load(std::memory_order_acquire)) {
    if ((xTaskGetTickCount() - start) > pdMS_TO_TICKS(kWriterFinalizeTimeoutMs)) {
      SerialPrintln("[OASIS] ERROR - Timeout waiting SD writer final close.");
      g_fault_sd = true;
      g_write_last_packet.store(false, std::memory_order_release);
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(1));
  }
}

void OASIS_Sample(bool drive_convst_pwm) {
  g_sample_count = 0;
  g_fault_isr = false;
  g_fault_sd = false;
  g_oasis_busy = false;
  g_adc_capture_active = false;
  g_cache_page = 1;
  g_cache_index = 0;
  g_pre_cache_index = 0;
  g_packet_to_write.store(false, std::memory_order_relaxed);
  g_write_last_packet.store(false, std::memory_order_relaxed);
  g_full_packet_page.store(0, std::memory_order_relaxed);
  g_last_packet_page.store(0, std::memory_order_relaxed);
  g_last_packet_samples.store(0, std::memory_order_relaxed);
  g_triggered = false;
  // The first CONVST conversion after reconfiguring the ADC is dropped on
  // every board (master and external-CONVST slaves alike) so that sample k
  // maps to the same conversion on all synchronized boards. Trigger-mode
  // captures keep it: the master's pre-trigger ring and the slaves' tail
  // trim absorb any leading samples.
  g_drop_first_sample_pending = !g_trigger_mode && !g_continuous_capture;
  g_convst_cutoff_armed = drive_convst_pwm;
  g_channel_overload_mask = 0;

  if (drive_convst_pwm) {
    SetConvstDriveMode();
  } else {
    SetConvstListenMode();
  }
  gpio_set_direction(static_cast<gpio_num_t>(ADC_SCLK), GPIO_MODE_OUTPUT);
  PrepareAdcControlIdle();
  auto restore_convst_idle = []() { SetConvstListenMode(); };
  if (!EnsureAdcDataOut8Lines(false)) {
    SetLedStateError();
    SoundMinorError();
    SerialPrintln("[OASIS] Sampling aborted: Could not configure ADC output format.");
    SerialPrintln();
    restore_convst_idle();
    return;
  }

  if (!EnsureStorageMountedToApp("sample-start")) {
    SetLedStateError();
    SoundMinorError();
    SerialPrintln("[OASIS] Sampling aborted: SD card is not mounted for application access.");
    SerialPrintln();
    restore_convst_idle();
    return;
  }

  g_sd_writer_ready = false;
  g_sd_writer_errno = 0;
  // Static creation: no heap allocation, immune to runtime heap fragmentation
  // caused by the always-on HTTP/TCP/WiFi tasks on this PSRAM-less board.
  g_sd_writer_task = xTaskCreateStaticPinnedToCore(
      SdWriterTask, "SDWriterTask", 8192 / sizeof(StackType_t), nullptr, 5,
      g_sd_writer_stack, &g_sd_writer_tcb, 0);
  if (g_sd_writer_task == nullptr) {
    SerialPrintf("[OASIS] FATAL ERROR (SD) - Could not start SD writer task "
                 "(static create failed, free heap %u bytes).\r\n",
                 static_cast<unsigned>(esp_get_free_heap_size()));
    g_fault_sd = true;
  } else {
    while (!g_sd_writer_ready) {
      vTaskDelay(pdMS_TO_TICKS(1));
    }
  }
  if (g_sd_writer_task == nullptr || g_fault_sd) {
    if (g_sd_writer_errno != 0) {
      SerialPrintf("[OASIS] FATAL ERROR (SD) - Could not open data file "
                   "(errno %d, free heap %u bytes).\r\n",
                   g_sd_writer_errno, static_cast<unsigned>(esp_get_free_heap_size()));
    }
    SetLedStateError();
    SoundFatalError();
    restore_convst_idle();
    return;
  }

  if (g_trigger_mode) {
    g_trigger_signal = false;
    // Convert the volts-domain trigger level into the signed ADC code domain
    // of channel 1's programmed range; the BUSY ISR compares integers only
    // (see g_trigger_level_code). floor() keeps "code > level" bit-exact with
    // the previous float comparison.
    const float range_v =
        kVoltageRangeIdMap[oasis::core::NormalizeRangeIndex(g_voltage_range_to_set[0])];
    g_trigger_level_code =
        static_cast<int32_t>(std::floor(g_trigger_level / range_v * g_bit_divider));
  }

  SerialPrintln("[OASIS] Starting sample procedure...");
  SerialPrintf("[OASIS] Sampling for %.3f second(s) with %.3fHz.\r\n", g_t_sample, g_f_sample);
  if (g_trigger_mode) {
    SerialPrintf("[OASIS] Waiting for TRIGGER on channel 1; when surpassing %.3fV...\r\n",
                 g_trigger_level);
  }

  SetChannelLedsAllGreen();
  SetLedStateSampling();
  if (!drive_convst_pwm) {
    // Ignore any stale BUSY edges that may have arrived while this board
    // was transitioning into external-CONVST sample mode.
    g_fault_isr = false;
    g_oasis_busy = false;
  }
  ArmBusyEdgeFilter(g_f_sample, !drive_convst_pwm);
  g_adc_capture_active = true;
  if (drive_convst_pwm) {
    if (!EnablePwm(g_f_sample)) {
      g_adc_capture_active = false;
      SetLedStateError();
      SoundMinorError();
      SerialPrintln("[OASIS] Sampling aborted: Could not enable PWM.");
      SerialPrintln();
      AbortAndFinalizeWriter();
      restore_convst_idle();
      return;
    }
  }
  SoundSampleStart();
  
  bool faulted = false;
  bool trigger_announced = false;
  uint32_t last_conversion_count = g_conversion_count;
  int64_t last_progress_us = esp_timer_get_time();
  bool external_convst_finished = false;
  while (true) {
    if (g_trigger_mode && g_trigger_signal && !trigger_announced) {
      trigger_announced = true;
      SerialPrintln("[OASIS] TRIGGERED");
    }
    if (g_fault_isr || g_fault_sd) {
      if (drive_convst_pwm) {
        DisablePwm();
      }
      if (g_fault_isr) {
        SerialPrintln(
            "[OASIS] FATAL ERROR (ISR) - Sampling too fast! Processing task did not finish in time.");
      } else {
        SerialPrintln(
            "[OASIS] FATAL ERROR (SD) - Sampling too fast! Storage task did not finish in time.");
      }
      SerialPrintln("[OASIS] Sampling aborted.");
      SerialPrintln();
      SetLedStateError();
      SoundFatalError();
      faulted = true;
      break;
    }

    // Track completed conversions, not stored samples: in trigger mode the
    // sample count stays 0 while pre-trigger conversions stream in, and that
    // wait must not be mistaken for a stall.
    const uint32_t current_conversions = g_conversion_count;
    const int64_t now_us = esp_timer_get_time();
    if (current_conversions != last_conversion_count) {
      last_conversion_count = current_conversions;
      last_progress_us = now_us;
    } else if ((now_us - last_progress_us) > kExternalConvstStallTimeoutUs) {
      if (!drive_convst_pwm) {
        if (g_sample_count > 0) {
          external_convst_finished = true;
        } else {
          SerialPrintln("[OASIS] Sync sample aborted: No external CONVST pulses.");
          SetLedStateError();
          SoundMinorError();
          faulted = true;
        }
      } else {
        // Self-driven sampling must never stall; abort cleanly instead of
        // spinning forever (which starves this core and can wedge the
        // device until a power cycle).
        SerialPrintln(
            "[OASIS] FATAL ERROR (ADC) - Sampling stalled: no conversions are completing.");
        SerialPrintln("[OASIS] Sampling aborted.");
        SerialPrintln();
        SetLedStateError();
        SoundFatalError();
        faulted = true;
      }
      break;
    }
    if (drive_convst_pwm && g_sample_count >= g_n_sample) {
      break;
    }
  }

  g_adc_capture_active = false;
  g_oasis_busy = false;
  if (drive_convst_pwm) {
    DisablePwm();
  }

  gpio_set_level(static_cast<gpio_num_t>(ADC_CS), 0);
  gpio_set_level(static_cast<gpio_num_t>(ADC_SCLK), 0);

  if (g_continuous_capture && !faulted) {
    // Let the master's post-capture USB bounce pass before touching the SD
    // card again (see kContinuousTailSettleMs).
    vTaskDelay(pdMS_TO_TICKS(kContinuousTailSettleMs));
  }

  AbortAndFinalizeWriter();

  if (faulted) {
    restore_convst_idle();
    return;
  }

  if (external_convst_finished) {
    SerialPrintf("[OASIS] External CONVST stream ended after %d sample(s).\r\n", g_sample_count);
  }

  SoundSampleEnd();

  if (g_trigger_mode) {
    WritePreTriggerData(g_sample_filename);
  }
  if (g_continuous_capture) {
    // Slave side of a triggered sync capture: keep only the trailing
    // n_sample window plus the kPreCacheSize samples before it, matching
    // the record the master stored around its trigger.
    SerialPrintf("[OASIS] Trimming continuous capture (%d recorded) to %d + %d pre-trigger sample(s)...\r\n",
                 g_sample_count, g_n_sample, kPreCacheSize);
    if (TrimContinuousCaptureTail(g_sample_filename, g_n_sample)) {
      SerialPrintln("[OASIS] Continuous capture trimmed to trigger window.");
    } else {
      SerialPrintln("[OASIS] ERROR - Could not trim continuous capture to the trigger window.");
    }
  }

  ResetAdc();
  PrepareAdcControlIdle();
  if (EnsureAdcDataOut8Lines(false)) {
    SerialPrintln("[OASIS] SPI re-init done.");
  } else {
    SerialPrintln("[OASIS] WARN - ADC re-init incomplete.");
  }

  const int samples_saved =
      (g_sample_count > g_n_sample) ? g_n_sample : g_sample_count;
  WriteSampleMetafile(g_sample_filename, g_t_sample, g_f_sample, g_trigger_level,
                      static_cast<uint8_t>(g_sync_mode), samples_saved, g_voltage_range_to_set,
                      g_oversampling_factor);

  if (g_busy_spurious_count > 0 || g_missed_fill_count > 0) {
    SerialPrintf("[OASIS] WARN - Ignored %u spurious ADC BUSY edge(s) during sampling.\r\n",
                 static_cast<unsigned>(g_busy_spurious_count));
    const uint32_t cycles_per_us = esp_rom_get_cpu_ticks_per_us();
    SerialPrintf(
        "[OASIS] BUSY stats: level_rej=%u gate_rej=%u gate_rej_min_gap=%uus "
        "accept_gap_min=%uus accept_gap_max=%uus filled=%u conversions=%u\r\n",
        static_cast<unsigned>(g_busy_rej_level_count),
        static_cast<unsigned>(g_busy_rej_gate_count),
        static_cast<unsigned>(g_busy_rej_gate_gap_min_cycles / cycles_per_us),
        static_cast<unsigned>(g_busy_accept_gap_min_cycles / cycles_per_us),
        static_cast<unsigned>(g_busy_accept_gap_max_cycles / cycles_per_us),
        static_cast<unsigned>(g_missed_fill_count),
        static_cast<unsigned>(g_conversion_count));
  }
  SerialPrintln("[OASIS] Sampling finished.");
  SerialPrintln();
  SetChannelLedsFromOverloadMask(g_channel_overload_mask);
  SetLedStateReady();
  restore_convst_idle();
}

void OASIS_LiveStream() {
  g_sample_count = 0;
  g_fault_isr = false;
  g_fault_sd = false;
  g_oasis_busy = false;
  g_adc_capture_active = false;
  g_live_cache_page = 1;
  g_live_cache_index = 0;
  g_live_packet_to_send = false;
  g_live_abort_requested = false;
  g_drop_first_sample_pending = true;
  g_channel_overload_mask = 0;

  SetConvstDriveMode();
  gpio_set_direction(static_cast<gpio_num_t>(ADC_SCLK), GPIO_MODE_OUTPUT);
  PrepareAdcControlIdle();
  if (!EnsureAdcDataOut8Lines(false)) {
    SetLedStateError();
    SoundMinorError();
    SerialPrintln("[OASIS] Live stream aborted: Could not configure ADC output format.");
    SerialPrintln();
    SetConvstListenMode();
    return;
  }

  g_live_stream_active = true;
  ArmBusyEdgeFilter(g_f_sample, false);
  g_adc_capture_active = true;
  if (xTaskCreatePinnedToCore(LiveSenderTask, "LiveSenderTask", 6144, nullptr, 4,
                              &g_live_sender_task, 0) != pdPASS) {
    SerialPrintln("[OASIS] Live sender task creation failed.");
    g_live_stream_active = false;
    g_adc_capture_active = false;
    SetConvstListenMode();
    return;
  }

  SerialPrintln("[OASIS] Starting live stream...");
  SerialPrintf("[OASIS] Streaming for %.3f second(s) with %.3fHz.\r\n", g_t_sample, g_f_sample);

  SetChannelLedsAllGreen();
  SetLedStateSampling();
  SoundSampleStart();
  if (!EnablePwm(g_f_sample)) {
    SetLedStateError();
    SoundMinorError();
    SerialPrintln("[OASIS] Live stream aborted: Could not enable PWM.");
    SerialPrintln();
    g_live_stream_active = false;
    g_adc_capture_active = false;
    SetConvstListenMode();
    return;
  }

  int n_sample_live = static_cast<int>(g_f_sample * g_t_sample);

  int live_last_count = g_sample_count;
  int64_t live_last_progress_us = esp_timer_get_time();
  while (true) {
    const int live_count = g_sample_count;
    const int64_t live_now_us = esp_timer_get_time();
    if (live_count != live_last_count) {
      live_last_count = live_count;
      live_last_progress_us = live_now_us;
    } else if ((live_now_us - live_last_progress_us) > kExternalConvstStallTimeoutUs) {
      DisablePwm();
      SerialPrintln("[OASIS] FATAL ERROR (ADC) - Live stream stalled: no conversions are completing.");
      SerialPrintln();
      SetLedStateError();
      SoundFatalError();
      break;
    }
    if (g_live_abort_requested) {
      DisablePwm();
      SerialPrintln("[OASIS] Live stream aborted by user.");
      break;
    }

    std::string line;
    if (g_uart_reader.Poll(&line, 0)) {
      oasis::core::SerialCommand cmd;
      if (oasis::core::ParseSerialCommand(line, &cmd) && cmd.name == "OASIS.Abort") {
        g_live_abort_requested = true;
        DisablePwm();
        SerialPrintln("[OASIS] Live stream aborted by user (serial).");
        break;
      }
    }

    if (g_fault_isr) {
      DisablePwm();
      SerialPrintln("[OASIS] FATAL ERROR (ISR) during live stream - too fast.");
      SerialPrintln();
      SetLedStateError();
      SoundFatalError();
      break;
    }

    if (g_sample_count >= n_sample_live) {
      break;
    }
  }

  g_adc_capture_active = false;
  g_oasis_busy = false;
  DisablePwm();
  SoundSampleEnd();

  gpio_set_level(static_cast<gpio_num_t>(ADC_CS), 0);
  gpio_set_level(static_cast<gpio_num_t>(ADC_SCLK), 0);

  while (g_live_packet_to_send) {
    vTaskDelay(pdMS_TO_TICKS(1));
  }

  g_live_stream_active = false;
  vTaskDelay(pdMS_TO_TICKS(5));

  ResetAdc();
  PrepareAdcControlIdle();
  if (EnsureAdcDataOut8Lines(false)) {
    SerialPrintln("[OASIS] SPI re-init done.");
  } else {
    SerialPrintln("[OASIS] WARN - ADC re-init incomplete.");
  }
  if (g_busy_spurious_count > 0) {
    SerialPrintf("[OASIS] WARN - Ignored %u spurious ADC BUSY edge(s) during live stream.\r\n",
                 static_cast<unsigned>(g_busy_spurious_count));
  }
  SerialPrintln("[OASIS] Live stream finished.");
  SerialPrintln("<>");
  SerialPrintln();
  SetChannelLedsFromOverloadMask(g_channel_overload_mask);
  SetLedStateReady();
  SetConvstListenMode();
}

void ApplySamplingParamsToRuntime(const SamplingParams& params) {
  g_t_sample = params.t_sample;
  g_f_sample = params.f_sample;
  g_trigger_mode = params.trigger_mode;
  g_trigger_level = params.trigger_level;
  g_sync_mode = params.sync_mode;
  g_oversampling_factor = params.oversampling_factor;
  g_n_sample = static_cast<int>(g_f_sample * g_t_sample);

  for (std::size_t i = 0; i < oasis::core::kChannels; ++i) {
    g_voltage_range_to_set[i] = params.voltage_ranges[i];
  }
}

bool PerformDistributedMasterSampleFromRuntime(const std::string& requested_filename,
                                               std::string* error) {
  if (g_t_sample <= 0.0f || g_f_sample <= 0.0f) {
    if (error != nullptr) {
      *error = "t_sample and f_sample must be > 0";
    }
    return false;
  }

  g_n_sample = static_cast<int>(std::llround(g_t_sample * g_f_sample));
  if (g_n_sample <= 0) {
    g_n_sample = 1;
  }

  g_sample_filename = EnsureUniqueFilenameBase(requested_filename);
  g_continuous_capture = false;
  SetAdcVoltageRanges(g_voltage_range_to_set);
  SetOversamplingFactor(g_oversampling_factor);

  std::vector<uint8_t> frame;
  if (!BuildDistributedAcquireFrame(g_t_sample, g_f_sample, g_trigger_mode, g_trigger_level,
                                    g_sample_filename, &frame)) {
    if (error != nullptr) {
      *error = "could not build one-wire frame";
    }
    SerialPrintln("[OASIS] Distributed acquire aborted: could not build one-wire frame.");
    SetLedStateError();
    SoundMinorError();
    return false;
  }

  SendOneWireFrame(frame);
  // Give peers enough time to configure ADC + SD writer before the first CONVST pulse.
  vTaskDelay(pdMS_TO_TICKS(50));
  OASIS_Sample(true);
  return true;
}

void PerformSample(const std::string& prefix, int* counter, bool drive_convst_pwm) {
  ApplySamplingParamsToRuntime(g_sampling_params);
  g_continuous_capture = false;

  g_sample_filename = NextAvailableFilename(prefix, *counter);

  if (drive_convst_pwm) {
    PerformDistributedMasterSampleFromRuntime(g_sample_filename, nullptr);
    return;
  }

  SetAdcVoltageRanges(g_voltage_range_to_set);
  SetOversamplingFactor(g_oversampling_factor);
  OASIS_Sample(false);
}

bool PrepareDistributedSampleRuntime(float t_sample,
                                     float f_sample,
                                     const std::string& requested_filename,
                                     bool drive_convst_pwm) {
  ApplySamplingParamsToRuntime(g_sampling_params);

  g_t_sample = t_sample > 0.0f ? t_sample : g_t_sample;
  g_f_sample = f_sample > 0.0f ? f_sample : g_f_sample;
  g_n_sample = static_cast<int>(std::llround(g_t_sample * g_f_sample));
  if (g_n_sample <= 0) {
    g_n_sample = 1;
  }

  if (drive_convst_pwm) {
    // Master board can stay trigger-driven based on configured sampling params.
    g_trigger_mode = g_sampling_params.trigger_mode;
    g_trigger_level = g_trigger_mode ? g_sampling_params.trigger_level : 0.0f;
  } else {
    // Slave boards must follow external CONVST and not run local trigger
    // detection: the trigger is evaluated on the master board only.
    g_trigger_mode = false;
    g_trigger_level = 0.0f;
  }
  g_sample_filename = EnsureUniqueFilenameBase(requested_filename);

  SetAdcVoltageRanges(g_voltage_range_to_set);
  SetOversamplingFactor(g_oversampling_factor);
  return true;
}

void PerformDistributedSlaveSample(const OneWireDistributedAcquireCommand& command) {
  if (!PrepareDistributedSampleRuntime(command.t_sample, command.f_sample, command.filename,
                                       false)) {
    SerialPrintln("[OASIS] ERROR - Could not prepare distributed sample on SD card.");
    return;
  }
  // When the master samples in trigger mode, record the whole CONVST stream
  // and trim to the trailing trigger window once the stream ends. The level
  // is kept for the metafile so hosts load the _PRE data like the master's.
  g_continuous_capture = command.trigger_mode;
  if (command.trigger_mode) {
    g_trigger_level = command.trigger_level;
  }
  OASIS_Sample(false);
  if (command.trigger_mode) {
    // Postpone this board's USB storage refresh until the sibling slaves
    // have finished their SD tails too (see kSlaveRefreshSettleMs).
    vTaskDelay(pdMS_TO_TICKS(kSlaveRefreshSettleMs));
  }
}

bool AcquireSamplingMutex() {
  if (g_sampling_mutex == nullptr) {
    return true;
  }
  return xSemaphoreTake(g_sampling_mutex, 0) == pdTRUE;
}

void ReleaseSamplingMutex() {
  if (g_sampling_mutex != nullptr) {
    xSemaphoreGive(g_sampling_mutex);
  }
}
