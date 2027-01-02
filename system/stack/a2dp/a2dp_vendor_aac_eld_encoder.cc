/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "bluetooth-a2dp"

#include "stack/include/a2dp_vendor_aac_eld_encoder.h"

#include <aacenc_lib.h>
#include <bluetooth/log.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>

#include "internal_include/bt_target.h"
#include "osi/include/allocator.h"
#include "stack/include/a2dp_vendor_aac_eld.h"
#include "stack/include/avdt_api.h"
#include "stack/include/bt_hdr.h"

namespace {

namespace log = bluetooth::log;

constexpr int kSampleRate = 48000;
constexpr int kChannels = 2;
constexpr int kSamplesPerAu = 480;
constexpr int kPcmSamplesPerAu = kChannels * kSamplesPerAu;
constexpr uint32_t kPcmSampleBytes = kChannels * sizeof(int16_t);
constexpr uint32_t kPcmBytesPerAu = kPcmSamplesPerAu * sizeof(int16_t);
constexpr uint64_t kIntervalMs = kSamplesPerAu * 1000 / kSampleRate;
constexpr uint64_t kAuUs = kIntervalMs * 1000;
constexpr uint64_t kMaxOwedUs = 8 * kAuUs;
constexpr uint32_t kBitratePerAuByte = 8 * kSampleRate / kSamplesPerAu;
constexpr uint16_t kSequenceMask = 0xfff;
constexpr size_t kAuHeaderBytes = 4;
constexpr size_t kMaxAuBytes = 0x7ff;
constexpr size_t kMaxAusPerPacket = 3;
// Allocate FDK's SBR module so the library honors the explicit SBR-off
// setting instead of automatically selecting SBR at lower bitrates.
constexpr unsigned kEncoderModules = 0x03;

// The stack can prepend an SCMS-T byte, then add the RTP and lower-layer headers.
constexpr size_t kContentProtectionBytes = 1;
constexpr uint16_t kPacketOffset = AVDT_MEDIA_OFFSET + kContentProtectionBytes;
static_assert(kPacketOffset - kContentProtectionBytes >= sizeof(uint32_t));
static_assert(BT_DEFAULT_BUFFER_SIZE > sizeof(BT_HDR) + kPacketOffset);
constexpr size_t kBufferPayloadCapacity = BT_DEFAULT_BUFFER_SIZE - sizeof(BT_HDR) - kPacketOffset;

// The source media worker serializes the encoder callbacks.
struct EncoderState {
  HANDLE_AACENCODER handle = nullptr;
  a2dp_source_read_callback_t read = nullptr;
  a2dp_source_enqueue_callback_t enqueue = nullptr;
  size_t mtu = 0;
  size_t max_au_bytes = 0;
  size_t aus_per_packet = 0;
  BT_HDR* packet = nullptr;
  uint32_t timestamp = 0;
  uint16_t sequence = 0;
  std::optional<uint64_t> last_tick_us;
  uint64_t owed_us = 0;
  uint64_t partial_pcm_since_us = 0;
  uint32_t pcm_fill = 0;
  uint32_t pcm_skip = 0;
  std::array<int16_t, kPcmSamplesPerAu> pcm;
};

EncoderState encoder;

void Cleanup() {
  if (encoder.packet != nullptr) {
    osi_free(encoder.packet);
  }
  if (encoder.handle != nullptr) {
    aacEncClose(&encoder.handle);
  }
  encoder = {};
}

void DiscardMedia() {
  if (encoder.packet != nullptr) {
    osi_free(encoder.packet);
    encoder.packet = nullptr;
  }
  encoder.pcm_fill = 0;
  encoder.pcm_skip = 0;
  encoder.owed_us = 0;

  if (encoder.handle != nullptr) {
    // Discard FDK's input and transform history as well as the stack's PCM and AU buffers.
    AACENC_ERROR error = aacEncoder_SetParam(encoder.handle, AACENC_CONTROL_STATE, AACENC_INIT_ALL);
    if (error == AACENC_OK) {
      error = aacEncEncode(encoder.handle, nullptr, nullptr, nullptr, nullptr);
    }
    if (error != AACENC_OK) {
      log::error("Cannot reset AAC-ELD encoder: 0x{:x}", static_cast<unsigned>(error));
      Cleanup();
    }
  }
}

void ResetFeeding() {
  encoder.last_tick_us.reset();
  // Keep the RTP clock and AU sequence continuous within the stream.
  DiscardMedia();
}

bool ConfigureFdk(bool vbr, unsigned peak_bitrate) {
  // FDK permits one byte above the rounded CBR average. VBR uses the selected
  // quality level to find its own average and uses PEAK_BITRATE to limit the AU.
  const unsigned cbr_bitrate = peak_bitrate - kBitratePerAuByte;
  AACENC_ERROR error = aacEncOpen(&encoder.handle, kEncoderModules, kChannels);
  if (error != AACENC_OK) {
    log::error("Cannot open AAC-ELD encoder: 0x{:x}", static_cast<unsigned>(error));
    return false;
  }

  const struct {
    AACENC_PARAM param;
    unsigned value;
  } settings[] = {
          {AACENC_AOT, AOT_ER_AAC_ELD},
          {AACENC_SAMPLERATE, kSampleRate},
          {AACENC_CHANNELMODE, MODE_2},
          {AACENC_GRANULE_LENGTH, kSamplesPerAu},
          {AACENC_TRANSMUX, TT_MP4_RAW},
          {AACENC_SBR_MODE, 0},
          {AACENC_AFTERBURNER, 0},
          {AACENC_BITRATEMODE, vbr ? 5u : 0u},
          {AACENC_PEAK_BITRATE, peak_bitrate},
  };
  for (const auto& [param, value] : settings) {
    error = aacEncoder_SetParam(encoder.handle, param, value);
    if (error != AACENC_OK) {
      log::error("Cannot set AAC-ELD parameter 0x{:x} to {}: 0x{:x}", static_cast<unsigned>(param),
                 value, static_cast<unsigned>(error));
      return false;
    }
  }

  if (!vbr) {
    error = aacEncoder_SetParam(encoder.handle, AACENC_BITRATE, cbr_bitrate);
    if (error != AACENC_OK) {
      log::error("Cannot set AAC-ELD CBR bitrate: 0x{:x}", static_cast<unsigned>(error));
      return false;
    }
  }

  error = aacEncEncode(encoder.handle, nullptr, nullptr, nullptr, nullptr);
  if (error != AACENC_OK) {
    log::error("Cannot initialize AAC-ELD encoder: 0x{:x}", static_cast<unsigned>(error));
    return false;
  }

  AACENC_InfoStruct info{};
  error = aacEncInfo(encoder.handle, &info);
  if (error != AACENC_OK || info.inputChannels != kChannels || info.frameLength != kSamplesPerAu ||
      info.maxOutBufBytes == 0 || info.maxOutBufBytes > kMaxAuBytes ||
      (aacEncoder_GetParam(encoder.handle, AACENC_BITRATEMODE) != 0) != vbr ||
      (!vbr && aacEncoder_GetParam(encoder.handle, AACENC_BITRATE) != cbr_bitrate) ||
      aacEncoder_GetParam(encoder.handle, AACENC_PEAK_BITRATE) != peak_bitrate ||
      aacEncoder_GetParam(encoder.handle, AACENC_SBR_MODE) != 0) {
    log::error("Invalid AAC-ELD encoder configuration for {} bps peak: 0x{:x}", peak_bitrate,
               static_cast<unsigned>(error));
    return false;
  }
  return true;
}

void Init(const tA2DP_ENCODER_INIT_PEER_PARAMS* peer, A2dpCodecConfig* config,
          a2dp_source_read_callback_t read, a2dp_source_enqueue_callback_t enqueue) {
  Cleanup();
  if (peer == nullptr || config == nullptr || read == nullptr || enqueue == nullptr) {
    log::error("Missing AAC-ELD encoder input");
    return;
  }
  std::array<uint8_t, AVDT_CODEC_SIZE> codec_info{};
  bool vbr = false;
  const int bitrate = config->copyOutOtaCodecConfig(codec_info.data())
                              ? A2DP_VendorGetTrackBitRateAacEld(codec_info.data(), vbr)
                              : 0;
  if (bitrate <= 0) {
    log::error("No valid AAC-ELD encoder configuration");
    return;
  }

  // The peer MTU already excludes RTP. Reserve SCMS-T in the MTU and in the buffer headroom.
  size_t mtu = std::min<size_t>(peer->peer_mtu, kBufferPayloadCapacity + kContentProtectionBytes);
  if (peer->is_peer_edr && !peer->peer_supports_3mbps) {
    mtu = std::min<size_t>(mtu, MAX_2MBPS_AVDTP_MTU);
  }
  const size_t max_au_bytes = static_cast<unsigned>(bitrate) / kBitratePerAuByte;
  if (max_au_bytes <= 1 || max_au_bytes > kMaxAuBytes ||
      mtu < kContentProtectionBytes + kAuHeaderBytes + max_au_bytes) {
    log::error("AAC-ELD bitrate {} bps does not fit MTU {}", bitrate, mtu);
    return;
  }

  const size_t payload_mtu = mtu - kContentProtectionBytes;
  // FDK rounds its peak budget up to a byte. Use the byte-aligned peak so even
  // a bitrate that is not an integral number of bytes per AU stays within the limit.
  if (!ConfigureFdk(vbr, max_au_bytes * kBitratePerAuByte)) {
    Cleanup();
    return;
  }

  encoder.read = read;
  encoder.enqueue = enqueue;
  encoder.mtu = mtu;
  encoder.max_au_bytes = max_au_bytes;
  encoder.aus_per_packet =
          std::min(kMaxAusPerPacket, payload_mtu / (kAuHeaderBytes + max_au_bytes));
}

bool EnqueuePacket() {
  BT_HDR* packet = encoder.packet;
  if (packet == nullptr) {
    return true;
  }
  encoder.packet = nullptr;
  const size_t aus = packet->layer_specific;
  // The callback owns the buffer even if the queue rejects it.
  if (!encoder.enqueue(packet, aus, aus * kPcmBytesPerAu)) {
    DiscardMedia();
    return false;
  }
  return true;
}

bool AppendAu(const uint8_t* au, size_t bytes, uint32_t timestamp) {
  const uint16_t sequence = encoder.sequence;
  encoder.sequence = (sequence + 1) & kSequenceMask;
  const size_t packet_bytes = kAuHeaderBytes + bytes;
  const size_t packet_fill = encoder.packet == nullptr ? 0 : encoder.packet->len;
  if (packet_fill + packet_bytes + kContentProtectionBytes > encoder.mtu) {
    log::error("AAC-ELD packet exceeds MTU {}", encoder.mtu);
    DiscardMedia();
    return false;
  }

  if (encoder.packet == nullptr) {
    encoder.packet = static_cast<BT_HDR*>(osi_calloc(BT_DEFAULT_BUFFER_SIZE));
    encoder.packet->offset = kPacketOffset;
    // The stack reads the first AU's timestamp from the scratch space before the payload.
    std::memcpy(encoder.packet->data, &timestamp, sizeof(timestamp));
  }

  BT_HDR* packet = encoder.packet;
  uint8_t* out = packet->data + packet->offset + packet->len;
  out[0] = 0xb0 | (sequence >> 8);
  out[1] = static_cast<uint8_t>(sequence);
  out[2] = 0x10 | (bytes >> 8);
  out[3] = static_cast<uint8_t>(bytes);
  std::memcpy(out + kAuHeaderBytes, au, bytes);
  packet->len += packet_bytes;
  ++packet->layer_specific;

  if (packet->layer_specific == encoder.aus_per_packet) {
    return EnqueuePacket();
  }
  return true;
}

uint32_t ReadBytes(uint8_t* buffer, uint32_t requested) {
  const uint32_t bytes = encoder.read(buffer, requested);
  if (bytes > requested) {
    log::error("AAC-ELD read returned {} bytes for a {} byte request", bytes, requested);
    return 0;
  }
  return bytes;
}

bool ReadPcm(uint64_t timestamp_us) {
  auto* buffer = reinterpret_cast<uint8_t*>(encoder.pcm.data());
  if (encoder.pcm_skip != 0) {
    encoder.pcm_skip -= ReadBytes(buffer, encoder.pcm_skip);
    if (encoder.pcm_skip != 0) {
      return false;
    }
  }

  const uint32_t remaining = kPcmBytesPerAu - encoder.pcm_fill;
  const uint32_t bytes = ReadBytes(buffer + encoder.pcm_fill, remaining);
  if (encoder.pcm_fill == 0 && bytes != 0) {
    encoder.partial_pcm_since_us = timestamp_us;
  }
  encoder.pcm_fill += bytes;
  return encoder.pcm_fill == kPcmBytesPerAu;
}

bool EncodeAu() {
  // Use a full FDK output buffer so an unexpected AU size can be checked before packetization.
  std::array<uint8_t, kMaxAuBytes> au;
  void* pcm_buffer = encoder.pcm.data();
  void* au_buffer = au.data();
  int pcm_id = IN_AUDIO_DATA;
  int au_id = OUT_BITSTREAM_DATA;
  int pcm_bytes = kPcmBytesPerAu;
  int au_bytes = au.size();
  int pcm_element_bytes = sizeof(int16_t);
  int au_element_bytes = sizeof(uint8_t);
  const AACENC_BufDesc input = {1, &pcm_buffer, &pcm_id, &pcm_bytes, &pcm_element_bytes};
  const AACENC_BufDesc output = {1, &au_buffer, &au_id, &au_bytes, &au_element_bytes};
  const AACENC_InArgs in_args = {.numInSamples = kPcmSamplesPerAu, .numAncBytes = 0};
  AACENC_OutArgs out_args{};
  const AACENC_ERROR error = aacEncEncode(encoder.handle, &input, &output, &in_args, &out_args);

  // One complete PCM interval was consumed even if the resulting AU has to be discarded.
  const uint32_t timestamp = encoder.timestamp;
  encoder.timestamp = (static_cast<uint64_t>(timestamp) + kSamplesPerAu) & UINT32_MAX;
  encoder.pcm_fill = 0;
  if (error != AACENC_OK || out_args.numInSamples != kPcmSamplesPerAu ||
      out_args.numOutBytes <= 0 || out_args.numOutBytes > au_bytes) {
    log::error("AAC-ELD encode failed: 0x{:x}, {} input samples, {} output bytes",
               static_cast<unsigned>(error), out_args.numInSamples, out_args.numOutBytes);
    DiscardMedia();
    return false;
  }
  if (static_cast<size_t>(out_args.numOutBytes) > encoder.max_au_bytes) {
    log::error("AAC-ELD AU of {} bytes exceeds the {} byte bitrate limit", out_args.numOutBytes,
               encoder.max_au_bytes);
    DiscardMedia();
    return false;
  }
  return AppendAu(au.data(), out_args.numOutBytes, timestamp);
}

void SendFrames(uint64_t timestamp_us) {
  if (encoder.handle == nullptr) {
    return;
  }

  uint64_t elapsed_us = kAuUs;
  if (encoder.last_tick_us.has_value()) {
    elapsed_us = timestamp_us > *encoder.last_tick_us ? timestamp_us - *encoder.last_tick_us : 0;
  }
  encoder.last_tick_us = timestamp_us;
  const bool stale_pcm = encoder.pcm_fill != 0 && timestamp_us > encoder.partial_pcm_since_us &&
                         timestamp_us - encoder.partial_pcm_since_us >= kMaxOwedUs;
  if (elapsed_us > kMaxOwedUs || stale_pcm) {
    // Drop old media and consume any remaining bytes of its final stereo sample on the next read.
    const uint32_t pcm_skip =
            encoder.pcm_fill == 0
                    ? encoder.pcm_skip
                    : (kPcmSampleBytes - encoder.pcm_fill % kPcmSampleBytes) % kPcmSampleBytes;
    DiscardMedia();
    if (encoder.handle == nullptr) {
      return;
    }
    encoder.pcm_skip = pcm_skip;
  }
  encoder.owed_us = std::min(kMaxOwedUs, encoder.owed_us + std::min(elapsed_us, kMaxOwedUs));

  while (encoder.owed_us >= kAuUs) {
    if (!ReadPcm(timestamp_us)) {
      // Keep partial PCM and bounded debt, and release any AUs already encoded for this packet.
      EnqueuePacket();
      return;
    }
    encoder.owed_us -= kAuUs;
    if (!EncodeAu()) {
      return;
    }
  }
}

uint64_t GetEncoderIntervalMs() { return kIntervalMs; }

int GetEffectiveFrameSize() { return encoder.mtu; }

}  // namespace

const tA2DP_ENCODER_INTERFACE kAacEldEncoderInterface = {
        .encoder_init = Init,
        .encoder_cleanup = Cleanup,
        .feeding_reset = ResetFeeding,
        .feeding_flush = ResetFeeding,
        .get_encoder_interval_ms = GetEncoderIntervalMs,
        .get_effective_frame_size = GetEffectiveFrameSize,
        .send_frames = SendFrames,
        .set_transmit_queue_length = nullptr,
};
