/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "bluetooth-a2dp"

#include "stack/include/a2dp_vendor_aac_eld.h"

#include <bluetooth/log.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <string>

#include "hardware/bt_av.h"
#include "stack/include/a2dp_constants.h"
#include "stack/include/a2dp_vendor_aac_eld_constants.h"
#include "stack/include/a2dp_vendor_aac_eld_encoder.h"

namespace {

using bluetooth::a2dp::MediaCodecCapabilities;

constexpr size_t kCodecInfoSize = A2DP_AAC_ELD_CODEC_LEN + 1;
static_assert(kCodecInfoSize <= AVDT_CODEC_SIZE);

constexpr uint16_t kObjectType = 0x0080;
constexpr uint8_t kMediaType = AVDT_MEDIA_TYPE_AUDIO << 4;
constexpr std::array<uint8_t, 11> kCodecPrefix = {
        A2DP_AAC_ELD_CODEC_LEN,
        kMediaType,
        A2DP_MEDIA_CT_NON_A2DP,
        static_cast<uint8_t>(A2DP_AAC_ELD_VENDOR_ID),
        A2DP_AAC_ELD_VENDOR_ID >> 8,
        A2DP_AAC_ELD_VENDOR_ID >> 16,
        A2DP_AAC_ELD_VENDOR_ID >> 24,
        static_cast<uint8_t>(A2DP_AAC_ELD_CODEC_ID),
        A2DP_AAC_ELD_CODEC_ID >> 8,
        kObjectType >> 8,
        static_cast<uint8_t>(kObjectType),
};

constexpr uint16_t kSamplingFrequencyMask = 0xfff0;
constexpr uint16_t kSamplingFrequency48000 = 0x0080;
constexpr uint16_t kChannelMask = 0x000f;
constexpr uint16_t kStereo = 0x0004;
constexpr uint16_t kMono = 0x0008;

constexpr size_t kFrequencyAndChannelsOffset = 11;
constexpr size_t kReservedOffset = 13;
constexpr size_t kBitrateOffset = 14;
constexpr uint32_t kVbrFlag = 0x800000;
constexpr uint32_t kBitrateMask = 0x7fffff;

// FDK budgets at least 288 bits per stereo frame. Leave room for the
// additional byte allowed by its CBR quantizer.
constexpr int kMinBitrate = 29600;
// FDK can reduce VBR quality to fit a peak of at least 20 kbps per stereo channel.
constexpr int kMinVbrBitrate = 40000;

struct CodecInfo {
  uint16_t channels;
  bool vbr;
  int bitrate;
};

tA2DP_STATUS ParseInfoAacEld(const uint8_t* codec_info, bool is_capability, CodecInfo& info) {
  // The stack supplies an AVDT_CODEC_SIZE buffer. Check LOSC before reading the IE body.
  if (codec_info == nullptr || codec_info[0] != A2DP_AAC_ELD_CODEC_LEN ||
      !std::equal(kCodecPrefix.begin(), kCodecPrefix.end(), codec_info) ||
      codec_info[kReservedOffset] != 0) {
    return AVDTP_UNSUPPORTED_CONFIGURATION;
  }

  const uint16_t frequency_and_channels = (codec_info[kFrequencyAndChannelsOffset] << 8) |
                                          codec_info[kFrequencyAndChannelsOffset + 1];
  const uint16_t frequencies = frequency_and_channels & kSamplingFrequencyMask;
  if ((frequencies & kSamplingFrequency48000) == 0 ||
      (!is_capability && frequencies != kSamplingFrequency48000)) {
    return A2DP_NOT_SUPPORTED_SAMPLING_FREQUENCY;
  }
  const uint16_t channels = frequency_and_channels & kChannelMask;
  if (channels != kStereo && (!is_capability || channels != (kStereo | kMono))) {
    return A2DP_NOT_SUPPORTED_CHANNELS;
  }

  const uint32_t bitrate_field = (static_cast<uint32_t>(codec_info[kBitrateOffset]) << 16) |
                                 (codec_info[kBitrateOffset + 1] << 8) |
                                 codec_info[kBitrateOffset + 2];
  const bool vbr = (bitrate_field & kVbrFlag) != 0;
  const int bitrate = bitrate_field & kBitrateMask;
  const int config_max = vbr ? A2DP_AAC_ELD_MAX_BITRATE : A2DP_AAC_ELD_CBR_BITRATE;
  if (bitrate < kMinBitrate ||
      (!is_capability && (bitrate > config_max || (vbr && bitrate < kMinVbrBitrate)))) {
    return A2DP_NOT_SUPPORTED_BIT_RATE;
  }

  info = {channels, vbr, bitrate};
  return A2DP_SUCCESS;
}

void BuildInfoAacEld(int bitrate, bool vbr, uint8_t* codec_info) {
  std::copy(kCodecPrefix.begin(), kCodecPrefix.end(), codec_info);
  constexpr uint16_t kStereo48000 = kSamplingFrequency48000 | kStereo;
  codec_info[kFrequencyAndChannelsOffset] = kStereo48000 >> 8;
  codec_info[kFrequencyAndChannelsOffset + 1] = static_cast<uint8_t>(kStereo48000);
  codec_info[kReservedOffset] = 0;
  codec_info[kBitrateOffset] = (bitrate | (vbr ? kVbrFlag : 0)) >> 16;
  codec_info[kBitrateOffset + 1] = static_cast<uint8_t>(bitrate >> 8);
  codec_info[kBitrateOffset + 2] = static_cast<uint8_t>(bitrate);
}

bool IsConfigurationAacEld(const uint8_t* codec_info) {
  CodecInfo info;
  return ParseInfoAacEld(codec_info, false, info) == A2DP_SUCCESS;
}

void SetPcmFormat(btav_a2dp_codec_config_t& config) {
  config.sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_48000;
  config.bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16;
  config.channel_mode = BTAV_A2DP_CODEC_CHANNEL_MODE_STEREO;
}

}  // namespace

bool A2DP_IsCodecValidAacEld(const uint8_t* codec_info) {
  CodecInfo info;
  return ParseInfoAacEld(codec_info, true, info) == A2DP_SUCCESS;
}

bool A2DP_VendorUsesRtpHeaderAacEld(bool /* content_protection_enabled */,
                                    const uint8_t* codec_info) {
  return A2DP_IsCodecValidAacEld(codec_info);
}

bool A2DP_VendorCodecTypeEqualsAacEld(const uint8_t* codec_info_a, const uint8_t* codec_info_b) {
  return A2DP_IsCodecValidAacEld(codec_info_a) && A2DP_IsCodecValidAacEld(codec_info_b);
}

bool A2DP_VendorCodecEqualsAacEld(const uint8_t* codec_info_a, const uint8_t* codec_info_b) {
  return A2DP_VendorCodecTypeEqualsAacEld(codec_info_a, codec_info_b) &&
         std::memcmp(codec_info_a, codec_info_b, kCodecInfoSize) == 0;
}

int A2DP_VendorGetTrackSampleRateAacEld(const uint8_t* codec_info) {
  return IsConfigurationAacEld(codec_info) ? A2DP_AAC_ELD_SAMPLE_RATE : -1;
}

int A2DP_VendorGetTrackBitsPerSampleAacEld(const uint8_t* codec_info) {
  return IsConfigurationAacEld(codec_info) ? A2DP_AAC_ELD_BITS_PER_SAMPLE : -1;
}

int A2DP_VendorGetTrackChannelCountAacEld(const uint8_t* codec_info) {
  return IsConfigurationAacEld(codec_info) ? A2DP_AAC_ELD_CHANNEL_COUNT : -1;
}

bool A2DP_VendorGetPacketTimestampAacEld(const uint8_t* /* codec_info */, const uint8_t* data,
                                         uint32_t* timestamp) {
  if (data == nullptr || timestamp == nullptr) {
    return false;
  }

  // The encoder writes the timestamp in host byte order at the start of the BT_HDR data area.
  std::memcpy(timestamp, data, sizeof(*timestamp));
  return true;
}

bool A2DP_VendorBuildCodecHeaderAacEld(const uint8_t* /* codec_info */, BT_HDR* buf,
                                       uint16_t /* frames_per_packet */) {
  // The encoder serializes each AU header as part of the payload.
  return buf != nullptr;
}

std::string A2DP_VendorCodecInfoStringAacEld(const uint8_t* codec_info) {
  CodecInfo info;
  if (ParseInfoAacEld(codec_info, true, info) != A2DP_SUCCESS) {
    return "Invalid AAC-ELD codec information";
  }
  return "\tname: AAC-ELD\n\tsamp_freq: 48000\n\tchannels: " +
         std::string(info.channels == kStereo ? "stereo" : "mono | stereo") +
         "\n\tbitrate ceiling: " + std::to_string(info.bitrate) +
         (info.vbr ? " (VBR supported)\n" : "\n");
}

const tA2DP_ENCODER_INTERFACE* A2DP_VendorGetEncoderInterfaceAacEld(const uint8_t* codec_info) {
  return IsConfigurationAacEld(codec_info) ? &kAacEldEncoderInterface : nullptr;
}

bool A2DP_VendorAdjustCodecAacEld(uint8_t* codec_info) { return IsConfigurationAacEld(codec_info); }

bool A2DP_VendorInitCodecConfigAacEld(AvdtpSepConfig* cfg) {
  if (cfg == nullptr) {
    return false;
  }
  MediaCodecCapabilities capability{};
  BuildInfoAacEld(A2DP_AAC_ELD_MAX_BITRATE, true, capability.data());
  std::copy_n(capability.data(), AVDT_CODEC_SIZE, cfg->codec_info);
  return true;
}

A2dpCodecConfigAacEldSource::A2dpCodecConfigAacEldSource(btav_a2dp_codec_priority_t codec_priority)
    : A2dpCodecConfig(BTAV_A2DP_CODEC_INDEX_SOURCE_AAC_ELD, bluetooth::a2dp::CodecId::AAC_ELD,
                      "AAC-ELD", codec_priority) {
  SetPcmFormat(codec_local_capability_);
}

bool A2dpCodecConfigAacEldSource::init() { return true; }

bool A2dpCodecConfigAacEldSource::useRtpHeaderMarkerBit() const { return false; }

tA2DP_STATUS A2dpCodecConfigAacEldSource::setCodecConfig(const uint8_t* peer_codec_info,
                                                         bool is_capability,
                                                         uint8_t* result_codec_config) {
  std::lock_guard<std::recursive_mutex> lock(codec_mutex_);
  if (result_codec_config == nullptr) {
    return AVDTP_UNSUPPORTED_CONFIGURATION;
  }

  CodecInfo peer;
  const tA2DP_STATUS status = ParseInfoAacEld(peer_codec_info, is_capability, peer);
  if (status != A2DP_SUCCESS) {
    bluetooth::log::debug("invalid AAC-ELD peer information: {}", status);
    return status;
  }

  MediaCodecCapabilities peer_info{};
  std::copy_n(peer_codec_info, kCodecInfoSize, peer_info.data());
  MediaCodecCapabilities result{};
  if (is_capability) {
    const bool vbr = peer.vbr && peer.bitrate >= kMinVbrBitrate;
    const int max_bitrate = vbr ? A2DP_AAC_ELD_MAX_BITRATE : A2DP_AAC_ELD_CBR_BITRATE;
    BuildInfoAacEld(std::min(peer.bitrate, max_bitrate), vbr, result.data());
    ota_codec_peer_capability_ = peer_info;
  } else {
    // An accepted peer configuration must match the actual encoder settings.
    result = peer_info;
    ota_codec_peer_config_ = peer_info;
  }

  SetPcmFormat(codec_config_);
  SetPcmFormat(codec_selectable_capability_);
  ota_codec_config_ = result;
  std::copy_n(result.data(), AVDT_CODEC_SIZE, result_codec_config);
  return A2DP_SUCCESS;
}

bool A2dpCodecConfigAacEldSource::setPeerCodecCapabilities(const uint8_t* peer_codec_capabilities) {
  std::lock_guard<std::recursive_mutex> lock(codec_mutex_);
  if (!A2DP_IsCodecValidAacEld(peer_codec_capabilities)) {
    return false;
  }

  MediaCodecCapabilities peer_info{};
  std::copy_n(peer_codec_capabilities, kCodecInfoSize, peer_info.data());
  ota_codec_peer_capability_ = peer_info;
  SetPcmFormat(codec_selectable_capability_);
  return true;
}

int A2dpCodecConfigAacEldSource::getTrackBitRate() const {
  std::lock_guard<std::recursive_mutex> lock(codec_mutex_);
  bool vbr;
  return A2DP_VendorGetTrackBitRateAacEld(ota_codec_config_.data(), vbr);
}

int A2DP_VendorGetTrackBitRateAacEld(const uint8_t* codec_info, bool& vbr) {
  CodecInfo info;
  if (ParseInfoAacEld(codec_info, false, info) != A2DP_SUCCESS) {
    return 0;
  }
  vbr = info.vbr;
  return info.bitrate;
}
