#include "oasis_core.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace oasis::core {

SamplingParams DefaultSamplingParams() {
  SamplingParams params{};
  params.t_sample = 1.0f;
  params.f_sample = 1000.0f;
  params.trigger_mode = false;
  params.trigger_level = 0.0f;
  params.sync_mode = 0;
  params.oversampling_factor = 0;
  params.voltage_ranges.fill(2);
  return params;
}

uint8_t NormalizeRangeIndex(int raw_value) {
  if (raw_value >= 1 && raw_value <= 5) {
    return static_cast<uint8_t>(raw_value - 1);
  }
  if (raw_value >= 0 && raw_value <= 4) {
    return static_cast<uint8_t>(raw_value);
  }
  return 0;
}

int UserRangeIdFromIndex(uint8_t range_index) {
  return static_cast<int>(range_index) + 1;
}

std::string Trim(const std::string& value) {
  if (value.empty()) {
    return value;
  }
  std::size_t start = 0;
  while (start < value.size() && std::isspace(static_cast<unsigned char>(value[start])) != 0) {
    ++start;
  }
  if (start == value.size()) {
    return "";
  }
  std::size_t end = value.size() - 1;
  while (end > start && std::isspace(static_cast<unsigned char>(value[end])) != 0) {
    --end;
  }
  return value.substr(start, end - start + 1);
}

std::vector<std::string> SplitCsv(const std::string& value) {
  std::vector<std::string> tokens;
  std::size_t start = 0;
  while (start <= value.size()) {
    std::size_t comma = value.find(',', start);
    if (comma == std::string::npos) {
      tokens.emplace_back(Trim(value.substr(start)));
      break;
    }
    tokens.emplace_back(Trim(value.substr(start, comma - start)));
    start = comma + 1;
  }
  return tokens;
}

bool ParseSerialCommand(const std::string& line, SerialCommand* out) {
  if (out == nullptr) {
    return false;
  }

  const std::string trimmed = Trim(line);
  if (trimmed.empty()) {
    return false;
  }

  std::size_t command_end = trimmed.find('(');
  std::size_t args_start = std::string::npos;
  std::size_t args_end = std::string::npos;

  if (command_end != std::string::npos) {
    args_start = command_end + 1;
    args_end = trimmed.rfind(')');
    if (args_end == std::string::npos || args_end < args_start) {
      args_end = trimmed.size();
    }
  } else {
    command_end = trimmed.find(' ');
    if (command_end != std::string::npos) {
      args_start = command_end + 1;
      args_end = trimmed.size();
    }
  }

  out->name = Trim(trimmed.substr(0, command_end));
  out->args.clear();

  if (args_start != std::string::npos && args_start < trimmed.size()) {
    std::string args = Trim(trimmed.substr(args_start, args_end - args_start));
    if (!args.empty()) {
      out->args = SplitCsv(args);
    }
  }

  return !out->name.empty();
}

bool ParseTcpSampleQuery(const std::string& param_string,
                         const SamplingParams& defaults,
                         TcpSampleRequest* out,
                         std::string* error) {
  if (out == nullptr) {
    return false;
  }

  out->params = defaults;
  out->has_filename = false;
  out->filename.clear();

  const std::string trimmed = Trim(param_string);
  if (trimmed.empty()) {
    out->params.trigger_mode = out->params.trigger_level > 0.0f;
    return true;
  }

  const std::vector<std::string> tokens = SplitCsv(trimmed);

  auto to_float = [&](std::size_t idx, float fallback) -> float {
    if (idx >= tokens.size() || tokens[idx].empty()) {
      return fallback;
    }
    return std::strtof(tokens[idx].c_str(), nullptr);
  };

  // Newer GUI (oasis-api > 4.3.2) sends "ACQ:SAMPLE:EVERY:<n>,<f>,<v0..v7>"
  // after the "EVERY:" prefix is stripped: 10 tokens =
  //   [0] sample count OR duration, [1] f_sample, [2..9] 8 voltage-range IDs.
  // The stock 4.3.2 format is 13/14 tokens =
  //   [0] t_sample, [1] f_sample, [2] trigger, [3] sync, [4..11] ranges,
  //   [12] oversampling, [13] optional filename.
  if (tokens.size() == 10) {
    const float first = to_float(0, 0.0f);
    const float fs = to_float(1, defaults.f_sample);
    out->params.f_sample = fs > 0.0f ? fs : defaults.f_sample;

    // 10000 @ 1000 Hz -> 10 s. Treat the first value as a sample count when
    // it is large (> 6000, i.e. beyond the GUI's max duration), else seconds.
    if (first > 6000.0f && out->params.f_sample > 0.0f) {
      out->params.t_sample = first / out->params.f_sample;
    } else if (first > 0.0f) {
      out->params.t_sample = first;
    } else {
      out->params.t_sample = defaults.t_sample;
    }

    for (std::size_t i = 0; i < kChannels; ++i) {
      const int raw = static_cast<int>(to_float(2 + i, static_cast<float>(defaults.voltage_ranges[i])));
      out->params.voltage_ranges[i] = NormalizeRangeIndex(raw);
    }
    out->params.trigger_level = 0.0f;
    out->params.sync_mode = 0;
    out->params.oversampling_factor = defaults.oversampling_factor;
    out->params.trigger_mode = false;
    return true;
  }

  if (tokens.size() != 13 && tokens.size() != 14) {
    if (error != nullptr) {
      *error = "expected 10, 13 or 14 comma separated parameters";
    }
    return false;
  }

  out->params.t_sample = to_float(0, defaults.t_sample);
  out->params.f_sample = to_float(1, defaults.f_sample);
  out->params.trigger_level = to_float(2, defaults.trigger_level);
  out->params.sync_mode = static_cast<int>(to_float(3, static_cast<float>(defaults.sync_mode)));

  for (std::size_t i = 0; i < kChannels; ++i) {
    int raw = static_cast<int>(to_float(4 + i, static_cast<float>(defaults.voltage_ranges[i])));
    out->params.voltage_ranges[i] = static_cast<uint8_t>(raw);
  }

  const int oversampling = static_cast<int>(to_float(12, defaults.oversampling_factor));
  if (oversampling < 0 || oversampling > 8) {
    if (error != nullptr) {
      *error = "oversampling must be 0..8";
    }
    return false;
  }
  out->params.oversampling_factor = static_cast<uint8_t>(oversampling);

  if (tokens.size() == 14) {
    out->filename = Trim(tokens[13]);
    out->has_filename = !out->filename.empty();
  }

  out->params.trigger_mode = out->params.trigger_level > 0.0f;
  return true;
}

std::string NextAvailableFilename(const std::string& prefix,
                                  int& counter,
                                  const std::function<bool(const std::string&)>& exists) {
  std::string candidate;
  do {
    char suffix[24] = {0};
    std::snprintf(suffix, sizeof(suffix), "%d", counter++);
    candidate = prefix + suffix;
  } while (exists(candidate));
  return candidate;
}

}  // namespace oasis::core
