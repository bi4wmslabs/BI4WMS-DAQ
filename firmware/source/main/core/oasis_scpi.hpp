#pragma once

#include <cstdint>
#include <string>

namespace oasis::core {

constexpr uint8_t kScpiProtocolVersion = 1;

struct ScpiFrame {
  uint8_t version = 0;
  std::string command;
};

uint16_t Crc16Ccitt(const std::string& data);

std::string BuildScpiFrame(uint8_t version, const std::string& payload);

bool LooksLikeScpiFrame(const std::string& line);

bool ParseScpiFrame(const std::string& line, ScpiFrame* out, std::string* error);

}  // namespace oasis::core
