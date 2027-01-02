// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace bluetooth::aacp {
using Bytes = std::span<const uint8_t>;
using Packet = std::vector<uint8_t>;
constexpr size_t kMtu = 512;
constexpr std::array<uint8_t, 4> kHeader{4, 0, 4, 0};

inline bool opcode(Bytes p, uint8_t op) {
  return p.size() >= 6 && std::equal(kHeader.begin(), kHeader.end(), p.begin()) && p[4] == op &&
         p[5] == 0;
}

using Command = std::array<uint8_t, 27>;
struct Motion {
  Command stop;
  Command start;
};

inline bool setting(Bytes p, uint8_t service, bool start) {
  if (p.size() != Command{}.size() || p[13] == 0 || p[13] > 127) {
    return false;
  }
  // The only variable is the sequence. Interval is 40,000 us (little endian) or zero.
  Command expected{4, 0, 4, 0, 0x17, 0, 0, 0, 0x10, 0, 15, 0, 8, p[13],
                   0x42, 11, 8, service, 0x10, 2, 0x1a, 5, 1, 0, 0, 0, 0};
  if (start) {
    expected[23] = 0x40;
    expected[24] = 0x9c;
  }
  return std::equal(expected.begin(), expected.end(), p.begin());
}

// Recognize only complete owner stops. Never pass these variants to subscribe().
inline bool owner_stop(Bytes p) {
  if (p.size() < 27 || p.size() > 33 || !opcode(p, 0x17) || p[6] || p[7] || p[8] != 0x10 ||
      p[9] || p[10] != p.size() - 12 || p[11] || p[12] != 8) {
    return false;
  }
  // Non-zero canonical uint32 sequence, optionally followed by the legacy 10 02 field.
  size_t i = 13;
  while (i < 17 && (p[i] & 0x80)) ++i;
  if (!p[i] || (i == 17 && p[i] > 15)) return false;
  ++i;
  if (p[i] == 0x10 && p[i + 1] == 2) i += 2;
  if (p.size() - i != 13) return false;
  const uint8_t service = p[i + 3];
  if (service != 0x10 && service != 0x4e && service != 0x0e && service != 0x4f) return false;
  const std::array<uint8_t, 13> stop{0x42, 11, 8, service, 0x10, 2, 0x1a, 5, 1, 0, 0, 0, 0};
  return std::equal(stop.begin(), stop.end(), p.begin() + i);
}

constexpr size_t kSubscribeSize = 3 + 2 * Command{}.size();

inline bool subscribe(Bytes p, std::optional<Motion>& request) {
  if (p.size() == 2 && p[0] == 0 && p[1] == 1) {
    request.reset();
    return true;
  }
  if (p.size() != kSubscribeSize || p[0] != 1 || p[1] != 1 || p[2] != Command{}.size()) {
    return false;
  }
  auto stop = p.subspan(3, p[2]);
  auto start = p.last(p[2]);
  const auto service = start[17];
  if ((service != 0x0e && service != 0x10 && service != 0x4f) ||
      !setting(start, service, true) || !setting(stop, service == 0x0e ? 0x4e : service, false)) {
    return false;
  }
  Motion& pair = request.emplace();
  std::copy(stop.begin(), stop.end(), pair.stop.begin());
  std::copy(start.begin(), start.end(), pair.start.begin());
  return true;
}

inline Packet battery(Bytes p) {
  if (!opcode(p, 4) || p.size() < 7 || p[6] < 1 || p[6] > 3 || p.size() != 7u + p[6] * 5u) {
    return {};
  }
  Packet out{4, 0, 4, 0, 4, 0, p[6]};
  int seen = 0;
  bool has_reading = false;
  for (size_t i = 7; i < p.size(); i += 5) {
    const uint8_t part = p[i], level = p[i + 2], state = p[i + 3];
    if ((part != 1 && part != 2 && part != 4 && part != 8) || (seen & part) ||
        (part == 1 && p[6] != 1) || (level > 100 && level != 0xff) || state > 5) {
      return {};
    }
    seen |= part;
    if (state == 4) {
      out.insert(out.end(), {part, 1, 0xff, 4, 1});
    } else if (level == 0xff || state == 0 || state == 3) {
      out.insert(out.end(), {part, 1, 0xff, 0, 1});
      continue;
    } else {
      out.insert(out.end(), {part, 1, level, state, 1});
    }
    has_reading = true;
  }
  if (!has_reading) return {};
  return out;
}

inline bool digit(uint8_t c) { return c >= '0' && c <= '9'; }

inline bool firmware(Bytes s) {
  if (s.empty() || s.size() > 24 || s.front() == '0' || !digit(s.front())) {
    return false;
  }
  size_t i = 1;
  while (i < s.size() && digit(s[i])) ++i;
  if (i == s.size()) return i <= 2;
  if (s[i] >= 'A' && s[i] <= 'Z') {
    if (++i == s.size() || !digit(s[i])) return false;
    while (i < s.size() && digit(s[i])) ++i;
    return i == s.size() || (i + 1 == s.size() && s[i] >= 'a' && s[i] <= 'z');
  }
  for (; i < s.size(); ++i) {
    if (s[i] == '.' && i + 1 < s.size() && digit(s[i + 1])) continue;
    if (!digit(s[i])) return false;
  }
  return true;
}

inline Packet information(Bytes p) {
  if (!opcode(p, 0x1d) || p.size() <= 9 || p.size() > kMtu ||
      static_cast<size_t>(p[7] | (p[8] << 8)) != p.size() - 9) {
    return {};
  }
  // Only the 02 / 04 00 envelope allows an opaque tail after terminated field 10.
  const bool documented = p.size() >= 11 && p[6] == 2 && p[9] == 4 && p[10] == 0;
  if (!documented && p.back() != 0) return {};
  // Skip the 04 00 service or its legacy name, then the display name.
  p = p.subspan(9);
  for (int i = 0; i < 2; ++i) {
    auto end = std::find(p.begin(), p.end(), 0);
    if (end == p.end()) return {};
    p = p.subspan(end - p.begin() + 1);
  }
  if (p.size() < 6 || p[0] != 'A' || p[5] != 0 ||
      !std::all_of(p.begin() + 1, p.begin() + 5, digit)) {
    return {};
  }
  Packet out{4, 0, 4, 0, 0x1d, 0, 0, 0, 0, 0, 0};
  out.insert(out.end(), p.begin(), p.begin() + 6);
  p = p.subspan(6);
  // Local tap ABI: all reserved bytes zero, model at 11, optional version3 at 25.
  // Empty fields count. Never substitute a later identifier for version3.
  out.resize(25);
  for (int index = 2; index <= 10 && !p.empty(); ++index) {
    auto end = std::find(p.begin(), p.end(), 0);
    if (end == p.end()) return {};
    auto field = p.first(end - p.begin());
    if (index == 10 && firmware(field)) {
      out.insert(out.end(), field.begin(), field.end());
    }
    p = p.subspan(field.size() + 1);
  }
  out.push_back(0);
  return out;
}

// Sensor reports contain one or more length-delimited events. Check the inner lengths too,
// so a short event or another AACP packet cannot be copied as a sensor tail.
inline bool varint(Bytes& p, uint64_t& value) {
  value = 0;
  for (int shift = 0; shift <= 63 && !p.empty(); shift += 7) {
    uint8_t byte = p.front();
    p = p.subspan(1);
    if (shift == 63 && byte > 1) {
      return false;
    }
    value |= uint64_t(byte & 127) << shift;
    if (byte < 128) {
      return true;
    }
  }
  return false;
}

inline bool fields(Bytes p, bool event) {
  bool payload = false;
  bool service = false;
  while (!p.empty()) {
    uint64_t tag, value;
    if (!varint(p, tag) || tag < 8 || tag > UINT32_MAX) {
      return false;
    }
    switch (tag & 7) {
      case 0:
        if (!varint(p, value)) {
          return false;
        }
        if (event && tag == 8) {
          if (service || (value != 14 && value != 15 && value != 16 && value != 79)) {
            return false;
          }
          service = true;
        }
        break;
      case 1:
      case 5: {
        const size_t size = (tag & 7) == 1 ? 8 : 4;
        if (p.size() < size) {
          return false;
        }
        p = p.subspan(size);
        break;
      }
      case 2:
        if (!varint(p, value) || value > p.size()) {
          return false;
        }
        if (event) {
          if (tag != 0x1a || payload || value != 58) {
            return false;
          }
        } else if ((tag != 0x1a && tag != 0x3a) || !fields(p.first(value), true)) {
          return false;
        }
        payload = true;
        p = p.subspan(value);
        break;
      default:
        return false;
    }
  }
  return payload && (!event || service);
}

inline bool motion(Bytes p) {
  return opcode(p, 0x17) && p.size() >= 70 && p.size() <= 256 && p[6] == 0 && p[7] == 0 &&
         p[8] == 0x10 && p[9] == 0 && p[10] == p.size() - 12 && p[11] == 0 &&
         fields(p.subspan(12), false);
}
}  // namespace bluetooth::aacp
