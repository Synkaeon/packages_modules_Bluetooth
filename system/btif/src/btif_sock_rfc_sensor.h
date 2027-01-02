// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace bluetooth::rfcomm_sensor {

inline constexpr uint8_t kStart = 0xfd;
inline constexpr uint8_t kEnd = 0xdd;
inline constexpr uint8_t kStatus = 0x60;
inline constexpr uint8_t kExtendedStatus = 0x61;
inline constexpr uint8_t kEvent = 0xc2;
inline constexpr uint8_t kControl = 0xc3;
inline constexpr uint8_t kPose = 0x20;
inline constexpr uint8_t kAttach = 0x00;
inline constexpr uint8_t kDetach = 0x01;
inline constexpr uint8_t kKeepAlive = 0x04;
inline constexpr size_t kLengthMask = 0x3ff;
inline constexpr size_t kEnvelopeSize = 4;
inline constexpr size_t kCommandSize = 8;
inline constexpr uint16_t kResponseFlag = 0x1000;
inline constexpr uint16_t kFragmentFlag = 0x2000;

// Local socket commands. These bytes never reach the RFCOMM port.
inline constexpr uint8_t kPoseOff = 0;
inline constexpr uint8_t kPoseOn = 1;

constexpr uint16_t Checksum(std::span<const uint8_t> payload) {
  uint16_t crc = 0;
  for (uint8_t byte : payload) {
    crc ^= byte << 8;
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
    }
  }
  return crc;
}

constexpr std::array<uint8_t, kCommandSize> Command(uint8_t operation) {
  std::array<uint8_t, kCommandSize> bytes{kStart, 4, 0, kControl, operation, 0, 0, kEnd};
  const uint16_t crc = Checksum(std::span(bytes).subspan(3, 2));
  bytes[5] = static_cast<uint8_t>(crc);
  bytes[6] = static_cast<uint8_t>(crc >> 8);
  return bytes;
}

class FrameDecoder {
public:
  bool AtFrameBoundary() const { return used_ == 0 && synchronized_; }
  void Reset() {
    used_ = 0;
    synchronized_ = true;
  }

  template <bool incoming = true, typename Callback>
  void Append(std::span<const uint8_t> input, Callback callback) {
    while (!input.empty()) {
      const size_t copied = std::min(input.size(), buffer_.size() - used_);
      std::memcpy(buffer_.data() + used_, input.data(), copied);
      used_ += copied;
      input = input.subspan(copied);

      size_t offset = 0;
      while (offset < used_) {
        if (buffer_[offset] != kStart) {
          synchronized_ = false;
          ++offset;
          continue;
        }
        if (used_ - offset < 4) {
          break;
        }
        const uint16_t header = Read16(offset + 1);
        const size_t length = header & kLengthMask;
        // Incoming sensor events rotate sequence bits outside the ten-bit length.
        constexpr uint16_t kEventSequence = 0xc400;
        const bool event = incoming && buffer_[offset + 3] == kEvent && (header & kResponseFlag);
        const uint16_t allowed = kLengthMask | kResponseFlag | kFragmentFlag |
                                 (event ? kEventSequence : 0);
        if (length < 3 || (header & ~allowed) != 0) {
          synchronized_ = false;
          ++offset;
          continue;
        }
        const size_t end = offset + length + kEnvelopeSize;
        if (end > used_) {
          // A complete packet inside an incomplete payload is not a new frame.
          break;
        }
        const auto frame = std::span<const uint8_t>(buffer_).subspan(offset, end - offset);
        if (!ValidFrame(offset, end)) {
          synchronized_ = false;
          ++offset;
          continue;
        }
        // Fragmented and response frames still count when locating a write boundary.
        synchronized_ = (header & kFragmentFlag) == 0;
        callback(frame, header);
        offset = end;
      }
      if (offset != 0) {
        used_ -= offset;
        std::memmove(buffer_.data(), buffer_.data() + offset, used_);
      }
    }
  }

private:
  uint16_t Read16(size_t offset) const { return buffer_[offset] | (buffer_[offset + 1] << 8); }

  bool ValidFrame(size_t first, size_t end) const {
    const auto data = std::span<const uint8_t>(buffer_).subspan(first + 3, end - first - 6);
    return buffer_[end - 1] == kEnd && Checksum(data) == Read16(end - 3);
  }

  bool synchronized_ = true;
  std::array<uint8_t, kLengthMask + kEnvelopeSize> buffer_{};
  size_t used_ = 0;
};

inline bool IsPose(std::span<const uint8_t> frame) {
  if (frame.size() < 17 || frame[3] != kEvent || frame[4] != kPose) {
    return false;
  }
  const size_t payload_size = frame.size() - 7;
  return payload_size == 10 || payload_size == 38 ||
         (frame[5] != 0 && payload_size == 3u + 8u * frame[5]);
}

struct Stream {
  using Clock = std::chrono::steady_clock;
  static constexpr auto kKeepAliveInterval = std::chrono::seconds(2);
  static constexpr auto kReportTimeout = std::chrono::seconds(3);
  static constexpr auto kOwnerTimeout = std::chrono::seconds(5);

  FrameDecoder rx;
  FrameDecoder tx;
  bool demand = false;
  bool started = false;
  bool tick_pending = false;
  Clock::time_point owner_until{};
  Clock::time_point next_write{};
  Clock::time_point last_report{};
  Clock::time_point detach_deadline{};

  void ObserveOwner(std::span<const uint8_t> bytes, Clock::time_point now) {
    tx.Append</*incoming=*/false>(bytes, [&](std::span<const uint8_t> frame, uint16_t header) {
      if (header != 4 || frame[3] != kControl) {
        return;
      }
      if (frame[4] == kAttach || frame[4] == kKeepAlive) {
        owner_until = now + kOwnerTimeout;
        started = false;
      } else if (frame[4] == kDetach) {
        owner_until = {};
        next_write = now;
      }
    });
  }

  template <typename Write>
  void Update(Clock::time_point now, Write write) {
    if (!demand) {
      if (!started || now < owner_until || now >= detach_deadline ||
          (tx.AtFrameBoundary() && write(kDetach))) {
        started = false;
      }
      return;
    }
    const bool attach = !started || now - last_report >= kReportTimeout;
    if (now >= owner_until && (attach || now >= next_write) && tx.AtFrameBoundary() &&
        write(attach ? kAttach : kKeepAlive)) {
      started = true;
      next_write = now + kKeepAliveInterval;
      if (attach) {
        last_report = now;
      }
    }
  }
};

}  // namespace bluetooth::rfcomm_sensor
