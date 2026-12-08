#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace oasis::core {

constexpr std::size_t kChannels = 8;
constexpr std::size_t kVoltageRangeCount = 5;
constexpr std::array<float, kVoltageRangeCount> kVoltageRangeIdMap = {2.5f, 5.0f, 6.25f, 10.0f, 12.5f};
constexpr std::array<int, 9> kOversamplingIdMap = {1, 2, 4, 8, 16, 32, 64, 128, 256};

struct SamplingParams {
  float t_sample;
  float f_sample;
  bool trigger_mode;
  float trigger_level;
  int sync_mode;
  uint8_t oversampling_factor;
  std::array<uint8_t, kChannels> voltage_ranges;
};

struct SerialCommand {
  std::string name;
  std::vector<std::string> args;
};

struct TcpSampleRequest {
  SamplingParams params;
  bool has_filename;
  std::string filename;
};

SamplingParams DefaultSamplingParams();

uint8_t NormalizeRangeIndex(int raw_value);
int UserRangeIdFromIndex(uint8_t range_index);

std::string Trim(const std::string& value);
std::vector<std::string> SplitCsv(const std::string& value);

bool ParseSerialCommand(const std::string& line, SerialCommand* out);

bool ParseTcpSampleQuery(const std::string& param_string,
                         const SamplingParams& defaults,
                         TcpSampleRequest* out,
                         std::string* error);

std::string NextAvailableFilename(const std::string& prefix,
                                  int& counter,
                                  const std::function<bool(const std::string&)>& exists);

}  // namespace oasis::core
