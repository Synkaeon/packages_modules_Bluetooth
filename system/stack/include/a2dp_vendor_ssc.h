/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

//
// A2DP Codec API for SSC
//

#ifndef A2DP_VENDOR_SSC_H
#define A2DP_VENDOR_SSC_H

#include <cstdint>
#include <string>

#include "stack/include/a2dp_codec_api.h"
#include "stack/include/a2dp_vendor_ssc_constants.h"
#include "stack/include/avdt_api.h"
#include "stack/include/bt_hdr.h"

class A2dpCodecConfigSscSource : public A2dpCodecConfig {
public:
  A2dpCodecConfigSscSource(btav_a2dp_codec_priority_t codec_priority);
  virtual ~A2dpCodecConfigSscSource();

  bool init() override;
  tA2DP_STATUS setCodecConfig(const uint8_t* p_peer_codec_info, bool is_capability,
                              uint8_t* p_result_codec_config) override;
  bool setPeerCodecCapabilities(const uint8_t* p_peer_codec_capabilities) override;
  // Returns the encoder bitrate of the current configuration, see
  // A2DP_VendorGetBitRateSsc().
  int getTrackBitRate() const override;

private:
  bool useRtpHeaderMarkerBit() const override;
  void debug_codec_dump(int fd) override;
};

// Checks whether the codec capabilities contain a valid A2DP SSC codec.
// Returns true if |p_codec_info| is an SSC element of the expected length
// that offers UHQ v2, HiFi, 44.1 kHz or 48 kHz, otherwise false.
bool A2DP_IsCodecValidSsc(const uint8_t* p_codec_info);

// Checks whether the A2DP data packets should contain RTP header.
// |content_protection_enabled| is true if Content Protection is
// enabled. |p_codec_info| contains information about the codec capabilities.
// Returns true if the A2DP data packets should contain RTP header, otherwise
// false.
bool A2DP_VendorUsesRtpHeaderSsc(bool content_protection_enabled, const uint8_t* p_codec_info);

// Checks whether two A2DP SSC codecs |p_codec_info_a| and |p_codec_info_b|
// have the same type.
// Returns true if the two codecs have the same type, otherwise false.
bool A2DP_VendorCodecTypeEqualsSsc(const uint8_t* p_codec_info_a, const uint8_t* p_codec_info_b);

// Checks whether two A2DP SSC codecs |p_codec_info_a| and |p_codec_info_b|
// are exactly the same.
// Returns true if the two codecs are exactly the same, otherwise false.
// If the codec type is not SSC, the return value is false.
bool A2DP_VendorCodecEqualsSsc(const uint8_t* p_codec_info_a, const uint8_t* p_codec_info_b);

// Gets the track sample rate value for the A2DP SSC codec configuration
// |p_codec_info|.
// Returns 96000 for UHQ v2, 48000 for HiFi, 44100 or 48000 otherwise, or -1
// if |p_codec_info| is not a valid configuration.
int A2DP_VendorGetTrackSampleRateSsc(const uint8_t* p_codec_info);

// Gets the track bits per sample value for the A2DP SSC codec configuration
// |p_codec_info|.
// Returns 32 (the PCM container) for UHQ v2, 24 for HiFi, 16 otherwise, or
// -1 if |p_codec_info| is not a valid configuration.
int A2DP_VendorGetTrackBitsPerSampleSsc(const uint8_t* p_codec_info);

// Gets the channel count for the A2DP SSC codec configuration |p_codec_info|.
// Returns 2 on success, or -1 if |p_codec_info| is not a valid configuration.
int A2DP_VendorGetTrackChannelCountSsc(const uint8_t* p_codec_info);

// Gets the encoder bitrate (in bps) for the A2DP SSC codec configuration
// |p_codec_info|: A2DP_SSC_UHQ_BITRATE_HIGH for UHQ v2 (the encoder starts at
// a lower bitrate when the packet of this one does not fit the peer MTU),
// otherwise A2DP_SSC_BITRATE_UNLIMITED
// when the configuration carries A2DP_SSC_FLAG_UNLIMITED_BITRATE, otherwise
// A2DP_SSC_BITRATE_LIMITED.
// Returns -1 if |p_codec_info| is not a valid configuration.
int A2DP_VendorGetBitRateSsc(const uint8_t* p_codec_info);

// Gets the A2DP SSC audio data timestamp from an audio packet.
// |p_codec_info| contains the codec information.
// |p_data| contains the audio data.
// The timestamp is stored in |p_timestamp|.
// Returns true on success, otherwise false.
bool A2DP_VendorGetPacketTimestampSsc(const uint8_t* p_codec_info, const uint8_t* p_data,
                                      uint32_t* p_timestamp);

// Builds A2DP SSC codec header for audio data. SSC media packets have no
// codec header, so the buffer is left unchanged.
// |p_codec_info| contains the codec information.
// |p_buf| contains the audio data.
// |frames_per_packet| is the number of frames in this packet.
// Returns true on success, otherwise false.
bool A2DP_VendorBuildCodecHeaderSsc(const uint8_t* p_codec_info, BT_HDR* p_buf,
                                    uint16_t frames_per_packet);

// Decodes A2DP SSC codec info into a human readable string.
// |p_codec_info| is a pointer to the SSC codec_info to decode.
// Returns a string describing the codec information.
std::string A2DP_VendorCodecInfoStringSsc(const uint8_t* p_codec_info);

// Gets the A2DP SSC encoder interface that can be used to encode and prepare
// A2DP packets for transmission - see |tA2DP_ENCODER_INTERFACE|.
// |p_codec_info| contains the codec information.
// Returns the A2DP SSC encoder interface if the |p_codec_info| is valid and
// supported, otherwise NULL.
const tA2DP_ENCODER_INTERFACE* A2DP_VendorGetEncoderInterfaceSsc(const uint8_t* p_codec_info);

// Adjusts the A2DP SSC codec, based on local support and Bluetooth
// specification.
// |p_codec_info| contains the codec information to adjust.
// Returns true if |p_codec_info| is valid and supported, otherwise false.
bool A2DP_VendorAdjustCodecSsc(uint8_t* p_codec_info);

// Initializes A2DP SSC Source codec information into |AvdtpSepConfig|
// configuration entry pointed by |p_cfg|.
bool A2DP_VendorInitCodecConfigSsc(AvdtpSepConfig* p_cfg);

#endif  // A2DP_VENDOR_SSC_H
