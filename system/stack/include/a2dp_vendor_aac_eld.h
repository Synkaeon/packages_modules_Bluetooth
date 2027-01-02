/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef A2DP_VENDOR_AAC_ELD_H
#define A2DP_VENDOR_AAC_ELD_H

#include <cstdint>
#include <string>

#include "stack/include/a2dp_codec_api.h"
#include "stack/include/avdt_api.h"
#include "stack/include/bt_hdr.h"

class A2dpCodecConfigAacEldSource : public A2dpCodecConfig {
public:
  explicit A2dpCodecConfigAacEldSource(btav_a2dp_codec_priority_t codec_priority);

  bool init() override;
  tA2DP_STATUS setCodecConfig(const uint8_t* peer_codec_info, bool is_capability,
                              uint8_t* result_codec_config) override;
  bool setPeerCodecCapabilities(const uint8_t* peer_codec_capabilities) override;
  int getTrackBitRate() const override;
  bool useRtpHeaderMarkerBit() const override;
};

bool A2DP_IsCodecValidAacEld(const uint8_t* codec_info);
bool A2DP_VendorUsesRtpHeaderAacEld(bool content_protection_enabled, const uint8_t* codec_info);
bool A2DP_VendorCodecTypeEqualsAacEld(const uint8_t* codec_info_a, const uint8_t* codec_info_b);
bool A2DP_VendorCodecEqualsAacEld(const uint8_t* codec_info_a, const uint8_t* codec_info_b);

int A2DP_VendorGetTrackBitRateAacEld(const uint8_t* codec_info, bool& vbr);
int A2DP_VendorGetTrackSampleRateAacEld(const uint8_t* codec_info);
int A2DP_VendorGetTrackBitsPerSampleAacEld(const uint8_t* codec_info);
int A2DP_VendorGetTrackChannelCountAacEld(const uint8_t* codec_info);
bool A2DP_VendorGetPacketTimestampAacEld(const uint8_t* codec_info, const uint8_t* data,
                                         uint32_t* timestamp);
bool A2DP_VendorBuildCodecHeaderAacEld(const uint8_t* codec_info, BT_HDR* buf,
                                       uint16_t frames_per_packet);
std::string A2DP_VendorCodecInfoStringAacEld(const uint8_t* codec_info);
const tA2DP_ENCODER_INTERFACE* A2DP_VendorGetEncoderInterfaceAacEld(const uint8_t* codec_info);
bool A2DP_VendorAdjustCodecAacEld(uint8_t* codec_info);
bool A2DP_VendorInitCodecConfigAacEld(AvdtpSepConfig* cfg);

#endif  // A2DP_VENDOR_AAC_ELD_H
