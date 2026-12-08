#include "oasis_scpi.hpp"

#include <cctype>

namespace oasis::core {
namespace {

constexpr uint16_t kScpiCrcPoly = 0x1021;
constexpr uint16_t kScpiCrcInit = 0xFFFF;

char HexUpper(uint8_t nibble) {
  return static_cast<char>(nibble < 10 ? ('0' + nibble) : ('A' + (nibble - 10)));
}

bool ParseHexNibble(char c, uint8_t* out) {
  if (out == nullptr) {
    return false;
  }
  if (c >= '0' && c <= '9') {
    *out = static_cast<uint8_t>(c - '0');
    return true;
  }
  if (c >= 'a' && c <= 'f') {
    *out = static_cast<uint8_t>(10 + (c - 'a'));
    return true;
  }
  if (c >= 'A' && c <= 'F') {
    *out = static_cast<uint8_t>(10 + (c - 'A'));
    return true;
  }
  return false;
}

bool ParseHex16(const std::string& value, uint16_t* out) {
  if (out == nullptr || value.size() != 4) {
    return false;
  }
  uint16_t result = 0;
  for (char c : value) {
    uint8_t nibble = 0;
    if (!ParseHexNibble(c, &nibble)) {
      return false;
    }
    result = static_cast<uint16_t>((result << 4) | nibble);
  }
  *out = result;
  return true;
}

std::string ToDecimalString(uint8_t value) {
  if (value < 10) {
    return std::string(1, static_cast<char>('0' + value));
  }
  return std::to_string(static_cast<int>(value));
}

}  // namespace

uint16_t Crc16Ccitt(const std::string& data) {
  uint16_t crc = kScpiCrcInit;
  for (unsigned char ch : data) {
    crc ^= static_cast<uint16_t>(ch) << 8;
    for (int i = 0; i < 8; ++i) {
      if ((crc & 0x8000U) != 0U) {
        crc = static_cast<uint16_t>((crc << 1) ^ kScpiCrcPoly);
      } else {
        crc = static_cast<uint16_t>(crc << 1);
      }
    }
  }
  return crc;
}

std::string BuildScpiFrame(uint8_t version, const std::string& payload) {
  const std::string header = "PV" + ToDecimalString(version) + "|" + payload + "|";
  const uint16_t crc = Crc16Ccitt(header);
  std::string frame = header;
  frame.push_back(HexUpper(static_cast<uint8_t>((crc >> 12) & 0x0F)));
  frame.push_back(HexUpper(static_cast<uint8_t>((crc >> 8) & 0x0F)));
  frame.push_back(HexUpper(static_cast<uint8_t>((crc >> 4) & 0x0F)));
  frame.push_back(HexUpper(static_cast<uint8_t>(crc & 0x0F)));
  return frame;
}

bool LooksLikeScpiFrame(const std::string& line) {
  return line.rfind("PV", 0) == 0 && line.find('|') != std::string::npos;
}

bool ParseScpiFrame(const std::string& line, ScpiFrame* out, std::string* error) {
  if (out == nullptr) {
    if (error != nullptr) {
      *error = "internal parse error";
    }
    return false;
  }

  if (!LooksLikeScpiFrame(line)) {
    if (error != nullptr) {
      *error = "frame must start with 'PV<version>|'";
    }
    return false;
  }

  const std::size_t first_pipe = line.find('|');
  const std::size_t last_pipe = line.rfind('|');
  if (first_pipe == std::string::npos || last_pipe == std::string::npos || last_pipe <= first_pipe) {
    if (error != nullptr) {
      *error = "frame delimiter '|' missing";
    }
    return false;
  }

  const std::string version_text = line.substr(2, first_pipe - 2);
  if (version_text.empty()) {
    if (error != nullptr) {
      *error = "protocol version missing";
    }
    return false;
  }
  for (char c : version_text) {
    if (std::isdigit(static_cast<unsigned char>(c)) == 0) {
      if (error != nullptr) {
        *error = "protocol version must be decimal";
      }
      return false;
    }
  }
  const int version_value = std::stoi(version_text);
  if (version_value < 0 || version_value > 255) {
    if (error != nullptr) {
      *error = "protocol version out of range";
    }
    return false;
  }

  if (last_pipe + 5 != line.size()) {
    if (error != nullptr) {
      *error = "CRC16 must be 4 hex digits";
    }
    return false;
  }

  const std::string payload = line.substr(first_pipe + 1, last_pipe - first_pipe - 1);
  const std::string crc_text = line.substr(last_pipe + 1);

  uint16_t received_crc = 0;
  if (!ParseHex16(crc_text, &received_crc)) {
    if (error != nullptr) {
      *error = "CRC16 contains non-hex characters";
    }
    return false;
  }

  const uint16_t computed_crc = Crc16Ccitt(line.substr(0, last_pipe + 1));
  if (computed_crc != received_crc) {
    if (error != nullptr) {
      *error = "CRC16 mismatch";
    }
    return false;
  }

  out->version = static_cast<uint8_t>(version_value);
  out->command = payload;
  return true;
}

}  // namespace oasis::core
