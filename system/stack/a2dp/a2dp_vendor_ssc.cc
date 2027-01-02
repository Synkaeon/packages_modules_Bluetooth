/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

/******************************************************************************
 *
 *  Utility functions to help build and parse the SSC Codec Information
 *  Element and Media Payload.
 *
 ******************************************************************************/

#define LOG_TAG "bluetooth-a2dp"

#include "stack/include/a2dp_vendor_ssc.h"

#include <bluetooth/log.h>
#include <string.h>

#include <cstdint>
#include <mutex>
#include <sstream>
#include <string>

#include "hardware/bt_av.h"
#include "internal_include/bt_trace.h"
#include "stack/include/a2dp_api.h"
#include "stack/include/a2dp_codec_api.h"
#include "stack/include/a2dp_constants.h"
#include "stack/include/a2dp_vendor_ssc_constants.h"
#include "stack/include/a2dp_vendor_ssc_encoder.h"
#include "stack/include/avdt_api.h"
#include "stack/include/bt_hdr.h"

using namespace bluetooth;

// data type for the SSC Codec Information Element
typedef struct {
  uint32_t vendorId;
  uint16_t codecId; /* Codec ID for SSC */
  uint8_t flags;    /* A2DP_SSC_FLAG_* */
} tA2DP_SSC_CIE;

/* SSC Source codec capabilities */
static const tA2DP_SSC_CIE a2dp_ssc_source_caps = {
        A2DP_SSC_VENDOR_ID,  // vendorId
        A2DP_SSC_CODEC_ID,   // codecId
        // flags
        (A2DP_SSC_FLAG_44100 | A2DP_SSC_FLAG_48000 | A2DP_SSC_FLAG_UNLIMITED_BITRATE |
         A2DP_SSC_FLAG_HIFI | A2DP_SSC_FLAG_UHQ_V2)};

static const tA2DP_ENCODER_INTERFACE a2dp_encoder_interface_ssc = {
        a2dp_vendor_ssc_encoder_init,
        a2dp_vendor_ssc_encoder_cleanup,
        a2dp_vendor_ssc_feeding_reset,
        a2dp_vendor_ssc_feeding_flush,
        a2dp_vendor_ssc_get_encoder_interval_ms,
        a2dp_vendor_ssc_get_effective_frame_size,
        a2dp_vendor_ssc_send_frames,
        a2dp_vendor_ssc_set_transmit_queue_length};

// Builds the SSC Media Codec Capabilities byte sequence beginning from the
// LOSC octet. |media_type| is the media type |AVDT_MEDIA_TYPE_*|.
// |p_ie| is a pointer to the SSC Codec Information Element information.
// The result is stored in |p_result|. Returns true on success, otherwise
// false.
static bool A2DP_BuildInfoSsc(uint8_t media_type, const tA2DP_SSC_CIE* p_ie, uint8_t* p_result) {
  if (p_ie == NULL || p_result == NULL) {
    log::error("invalid information element");
    return false;
  }

  if ((p_ie->flags & A2DP_SSC_CONFIG_MODE_MASK) == 0) {
    log::error("no supported mode in flags 0x{:x}", p_ie->flags);
    return false;
  }

  *p_result++ = A2DP_SSC_CODEC_LEN;
  *p_result++ = (media_type << 4);
  *p_result++ = A2DP_MEDIA_CT_NON_A2DP;

  // Vendor ID and Codec ID
  *p_result++ = (uint8_t)(p_ie->vendorId & 0x000000FF);
  *p_result++ = (uint8_t)((p_ie->vendorId & 0x0000FF00) >> 8);
  *p_result++ = (uint8_t)((p_ie->vendorId & 0x00FF0000) >> 16);
  *p_result++ = (uint8_t)((p_ie->vendorId & 0xFF000000) >> 24);
  *p_result++ = (uint8_t)(p_ie->codecId & 0x00FF);
  *p_result++ = (uint8_t)((p_ie->codecId & 0xFF00) >> 8);

  *p_result = p_ie->flags;

  return true;
}

// Parses the SSC Media Codec Capabilities byte sequence beginning from the
// LOSC octet. The result is stored in |p_ie|. The byte sequence to parse is
// |p_codec_info|. If |is_capability| is true, the byte sequence is
// codec capabilities, otherwise is codec configuration.
// Reads at most A2DP_SSC_CODEC_LEN + 1 octets, and only after the LOSC octet
// has confirmed that length.
// Returns A2DP_SUCCESS on success, otherwise the corresponding A2DP error
// status code.
static tA2DP_STATUS A2DP_ParseInfoSsc(tA2DP_SSC_CIE* p_ie, const uint8_t* p_codec_info,
                                      bool is_capability) {
  if (p_ie == NULL || p_codec_info == NULL) {
    log::error("unable to parse information element");
    return AVDTP_UNSUPPORTED_CONFIGURATION;
  }

  // Check the codec capability length
  uint8_t losc = p_codec_info[0];
  if (losc != A2DP_SSC_CODEC_LEN) {
    log::error("invalid codec ie length {}", losc);
    return AVDTP_UNSUPPORTED_CONFIGURATION;
  }

  tA2DP_CODEC_TYPE codec_type = static_cast<tA2DP_CODEC_TYPE>(p_codec_info[2]);
  // Check the Media Type and Media Codec Type
  if (p_codec_info[1] != (AVDT_MEDIA_TYPE_AUDIO << 4) || codec_type != A2DP_MEDIA_CT_NON_A2DP) {
    log::error("invalid codec");
    return AVDTP_UNSUPPORTED_CONFIGURATION;
  }

  // Check the Vendor ID and Codec ID
  p_ie->vendorId = static_cast<uint32_t>(p_codec_info[3]) |
                   (static_cast<uint32_t>(p_codec_info[4]) << 8) |
                   (static_cast<uint32_t>(p_codec_info[5]) << 16) |
                   (static_cast<uint32_t>(p_codec_info[6]) << 24);
  p_ie->codecId = static_cast<uint16_t>(p_codec_info[7] | (p_codec_info[8] << 8));
  if (p_ie->vendorId != A2DP_SSC_VENDOR_ID || p_ie->codecId != A2DP_SSC_CODEC_ID) {
    log::error("wrong vendor or codec id");
    return AVDTP_UNSUPPORTED_CONFIGURATION;
  }

  p_ie->flags = p_codec_info[9];

  if (is_capability) {
    // A capability may combine any bits, but it is usable only with a mode
    // (UHQ v2, HiFi, 44.1 or 48 kHz) this source can configure. Every valid
    // configuration is also a valid capability.
    uint8_t modes = p_ie->flags & A2DP_SSC_CONFIG_MODE_MASK;
    if (p_ie->flags & A2DP_SSC_FLAG_NO_UHQ_V2) {
      modes &= ~A2DP_SSC_FLAG_UHQ_V2;
    }
    if (modes == 0) {
      log::error("no supported mode in capability flags 0x{:x}", p_ie->flags);
      return A2DP_NOT_SUPPORTED_SAMPLING_FREQUENCY;
    }
    return A2DP_SUCCESS;
  }

  // A configuration carries exactly one mode (UHQ v2, HiFi, 44.1 or 48 kHz),
  // optionally the unlimited-bitrate bit, and only bits this source offers.
  if ((p_ie->flags & (A2DP_SSC_FLAG_96000_LEGACY | A2DP_SSC_FLAG_32000)) != 0) {
    log::error("unsupported sampling frequency in configuration flags 0x{:x}", p_ie->flags);
    return A2DP_NOT_SUPPORTED_SAMPLING_FREQUENCY;
  }
  if (A2DP_BitsSet(p_ie->flags & A2DP_SSC_CONFIG_MODE_MASK) != A2DP_SET_ONE_BIT) {
    log::error("not exactly one mode in configuration flags 0x{:x}", p_ie->flags);
    return A2DP_INVALID_SAMPLING_FREQUENCY;
  }
  if ((p_ie->flags & A2DP_SSC_CONFIG_FORBIDDEN_MASK) != 0 ||
      (p_ie->flags & ~a2dp_ssc_source_caps.flags) != 0) {
    log::error("unsupported mode in configuration flags 0x{:x}", p_ie->flags);
    return A2DP_NOT_SUPPORTED_CODEC_PARAMETER;
  }

  return A2DP_SUCCESS;
}

bool A2DP_IsCodecValidSsc(const uint8_t* p_codec_info) {
  tA2DP_SSC_CIE cfg_cie;

  // A valid configuration is also a valid capability
  return A2DP_ParseInfoSsc(&cfg_cie, p_codec_info, true) == A2DP_SUCCESS;
}

bool A2DP_VendorUsesRtpHeaderSsc(bool /* content_protection_enabled */,
                                 const uint8_t* /* p_codec_info */) {
  return true;
}

bool A2DP_VendorCodecTypeEqualsSsc(const uint8_t* p_codec_info_a, const uint8_t* p_codec_info_b) {
  tA2DP_SSC_CIE ssc_cie_a;
  tA2DP_SSC_CIE ssc_cie_b;

  // Check whether the codec info contains valid data
  tA2DP_STATUS a2dp_status = A2DP_ParseInfoSsc(&ssc_cie_a, p_codec_info_a, true);
  if (a2dp_status != A2DP_SUCCESS) {
    log::error("cannot decode codec information: {}", a2dp_status);
    return false;
  }
  a2dp_status = A2DP_ParseInfoSsc(&ssc_cie_b, p_codec_info_b, true);
  if (a2dp_status != A2DP_SUCCESS) {
    log::error("cannot decode codec information: {}", a2dp_status);
    return false;
  }

  return true;
}

bool A2DP_VendorCodecEqualsSsc(const uint8_t* p_codec_info_a, const uint8_t* p_codec_info_b) {
  tA2DP_SSC_CIE ssc_cie_a;
  tA2DP_SSC_CIE ssc_cie_b;

  // Check whether the codec info contains valid data
  tA2DP_STATUS a2dp_status = A2DP_ParseInfoSsc(&ssc_cie_a, p_codec_info_a, true);
  if (a2dp_status != A2DP_SUCCESS) {
    log::error("cannot decode codec information: {}", a2dp_status);
    return false;
  }
  a2dp_status = A2DP_ParseInfoSsc(&ssc_cie_b, p_codec_info_b, true);
  if (a2dp_status != A2DP_SUCCESS) {
    log::error("cannot decode codec information: {}", a2dp_status);
    return false;
  }

  return ssc_cie_a.flags == ssc_cie_b.flags;
}

int A2DP_VendorGetTrackSampleRateSsc(const uint8_t* p_codec_info) {
  tA2DP_SSC_CIE ssc_cie;

  // Check whether the codec info contains a valid configuration
  tA2DP_STATUS a2dp_status = A2DP_ParseInfoSsc(&ssc_cie, p_codec_info, false);
  if (a2dp_status != A2DP_SUCCESS) {
    log::error("cannot decode codec information: {}", a2dp_status);
    return -1;
  }

  if (ssc_cie.flags & A2DP_SSC_FLAG_UHQ_V2) {
    return A2DP_SSC_UHQ_SAMPLE_RATE;
  }
  if (ssc_cie.flags & A2DP_SSC_FLAG_HIFI) {
    return A2DP_SSC_HIFI_SAMPLE_RATE;
  }
  if (ssc_cie.flags & A2DP_SSC_FLAG_44100) {
    return 44100;
  }
  if (ssc_cie.flags & A2DP_SSC_FLAG_48000) {
    return 48000;
  }

  return -1;
}

int A2DP_VendorGetTrackBitsPerSampleSsc(const uint8_t* p_codec_info) {
  tA2DP_SSC_CIE ssc_cie;

  // Check whether the codec info contains a valid configuration
  tA2DP_STATUS a2dp_status = A2DP_ParseInfoSsc(&ssc_cie, p_codec_info, false);
  if (a2dp_status != A2DP_SUCCESS) {
    log::error("cannot decode codec information: {}", a2dp_status);
    return -1;
  }

  if (ssc_cie.flags & A2DP_SSC_FLAG_UHQ_V2) {
    return A2DP_SSC_UHQ_BITS_PER_SAMPLE;
  }
  if (ssc_cie.flags & A2DP_SSC_FLAG_HIFI) {
    return A2DP_SSC_HIFI_BITS_PER_SAMPLE;
  }
  return A2DP_SSC_BITS_PER_SAMPLE;
}

int A2DP_VendorGetTrackChannelCountSsc(const uint8_t* p_codec_info) {
  tA2DP_SSC_CIE ssc_cie;

  // Check whether the codec info contains a valid configuration
  tA2DP_STATUS a2dp_status = A2DP_ParseInfoSsc(&ssc_cie, p_codec_info, false);
  if (a2dp_status != A2DP_SUCCESS) {
    log::error("cannot decode codec information: {}", a2dp_status);
    return -1;
  }

  return A2DP_SSC_CHANNEL_COUNT;
}

int A2DP_VendorGetBitRateSsc(const uint8_t* p_codec_info) {
  tA2DP_SSC_CIE ssc_cie;

  // Check whether the codec info contains a valid configuration
  tA2DP_STATUS a2dp_status = A2DP_ParseInfoSsc(&ssc_cie, p_codec_info, false);
  if (a2dp_status != A2DP_SUCCESS) {
    log::error("cannot decode codec information: {}", a2dp_status);
    return -1;
  }

  // UHQ v2 start bitrate; the encoder starts at a lower bitrate when the
  // packet of this one does not fit the MTU.
  if (ssc_cie.flags & A2DP_SSC_FLAG_UHQ_V2) {
    return A2DP_SSC_UHQ_BITRATE_HIGH;
  }
  if (ssc_cie.flags & A2DP_SSC_FLAG_UNLIMITED_BITRATE) {
    return A2DP_SSC_BITRATE_UNLIMITED;
  }
  return A2DP_SSC_BITRATE_LIMITED;
}

// The encoder stores the RTP timestamp, which advances by
// A2DP_SSC_SAMPLES_PER_FRAME per frame, in the first four octets of the
// packet data.
bool A2DP_VendorGetPacketTimestampSsc(const uint8_t* /* p_codec_info */, const uint8_t* p_data,
                                      uint32_t* p_timestamp) {
  if (p_data == nullptr || p_timestamp == nullptr) {
    log::error("nullptr input");
    return false;
  }

  memcpy(p_timestamp, p_data, sizeof(*p_timestamp));
  return true;
}

bool A2DP_VendorBuildCodecHeaderSsc(const uint8_t* /* p_codec_info */, BT_HDR* /* p_buf */,
                                    uint16_t /* frames_per_packet */) {
  // No media payload header
  return true;
}

std::string A2DP_VendorCodecInfoStringSsc(const uint8_t* p_codec_info) {
  std::stringstream res;
  std::string field;
  tA2DP_STATUS a2dp_status;
  tA2DP_SSC_CIE ssc_cie;

  a2dp_status = A2DP_ParseInfoSsc(&ssc_cie, p_codec_info, true);
  if (a2dp_status != A2DP_SUCCESS) {
    res << "A2DP_ParseInfoSsc fail: " << loghex(static_cast<uint8_t>(a2dp_status));
    return res.str();
  }

  res << "\tname: SSC\n";

  // Sample frequency
  field.clear();
  AppendField(&field, (ssc_cie.flags & A2DP_SSC_SAMPLE_RATE_MASK) == 0, "NONE");
  AppendField(&field, (ssc_cie.flags & A2DP_SSC_FLAG_96000_LEGACY), "96000 (legacy)");
  AppendField(&field, (ssc_cie.flags & A2DP_SSC_FLAG_32000), "32000");
  AppendField(&field, (ssc_cie.flags & A2DP_SSC_FLAG_44100), "44100");
  AppendField(&field, (ssc_cie.flags & A2DP_SSC_FLAG_48000), "48000");
  res << "\tsamp_freq: " << field << " (" << loghex(ssc_cie.flags) << ")\n";

  // Modes and bitrate
  field.clear();
  AppendField(&field, (ssc_cie.flags & A2DP_SSC_FLAG_UNLIMITED_BITRATE), "unlimited bitrate");
  AppendField(&field, (ssc_cie.flags & A2DP_SSC_FLAG_HIFI), "HiFi");
  AppendField(&field, (ssc_cie.flags & A2DP_SSC_FLAG_UHQ_V2), "UHQ v2");
  AppendField(&field, (ssc_cie.flags & A2DP_SSC_FLAG_NO_UHQ_V2), "no UHQ v2");
  res << "\tflags: " << field << "\n";

  return res.str();
}

const tA2DP_ENCODER_INTERFACE* A2DP_VendorGetEncoderInterfaceSsc(const uint8_t* p_codec_info) {
  if (!A2DP_IsCodecValidSsc(p_codec_info)) {
    return NULL;
  }

  return &a2dp_encoder_interface_ssc;
}

bool A2DP_VendorAdjustCodecSsc(uint8_t* p_codec_info) {
  tA2DP_SSC_CIE cfg_cie;

  // Nothing to do: just verify the codec info is valid
  if (A2DP_ParseInfoSsc(&cfg_cie, p_codec_info, true) != A2DP_SUCCESS) {
    return false;
  }

  return true;
}

bool A2DP_VendorInitCodecConfigSsc(AvdtpSepConfig* p_cfg) {
  return A2DP_BuildInfoSsc(AVDT_MEDIA_TYPE_AUDIO, &a2dp_ssc_source_caps, p_cfg->codec_info);
}

A2dpCodecConfigSscSource::A2dpCodecConfigSscSource(btav_a2dp_codec_priority_t codec_priority)
    : A2dpCodecConfig(BTAV_A2DP_CODEC_INDEX_SOURCE_SSC, bluetooth::a2dp::CodecId::SSC, "SSC",
                      codec_priority) {
  // Compute the local capability
  if (a2dp_ssc_source_caps.flags & A2DP_SSC_FLAG_44100) {
    codec_local_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_44100;
  }
  if (a2dp_ssc_source_caps.flags & (A2DP_SSC_FLAG_48000 | A2DP_SSC_FLAG_HIFI)) {
    codec_local_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_48000;
  }
  if (a2dp_ssc_source_caps.flags & A2DP_SSC_FLAG_UHQ_V2) {
    codec_local_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_96000;
  }
  codec_local_capability_.bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16;
  if (a2dp_ssc_source_caps.flags & A2DP_SSC_FLAG_HIFI) {
    codec_local_capability_.bits_per_sample |= BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24;
  }
  if (a2dp_ssc_source_caps.flags & A2DP_SSC_FLAG_UHQ_V2) {
    codec_local_capability_.bits_per_sample |= BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32;
  }
  codec_local_capability_.channel_mode = BTAV_A2DP_CODEC_CHANNEL_MODE_STEREO;
}

A2dpCodecConfigSscSource::~A2dpCodecConfigSscSource() {}

// The encoder library is linked statically: there is nothing to load.
bool A2dpCodecConfigSscSource::init() { return true; }

bool A2dpCodecConfigSscSource::useRtpHeaderMarkerBit() const { return false; }

// Returns true if the peer flags allow UHQ v2: the peer offers it and does not
// forbid it.
static bool ssc_uhq_allowed(uint8_t peer_flags) {
  return (a2dp_ssc_source_caps.flags & peer_flags & A2DP_SSC_FLAG_UHQ_V2) != 0 &&
         (peer_flags & A2DP_SSC_FLAG_NO_UHQ_V2) == 0;
}

// Computes the selectable capability from the modes both sides share.
// 96 kHz and 32-bit are offered only when the peer allows UHQ v2.
static void ssc_set_selectable_capability(uint8_t peer_flags,
                                          btav_a2dp_codec_config_t* p_selectable) {
  uint8_t shared = a2dp_ssc_source_caps.flags & peer_flags;
  p_selectable->sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_NONE;
  p_selectable->bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_NONE;
  if (shared & A2DP_SSC_FLAG_44100) {
    p_selectable->sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_44100;
  }
  if (shared & (A2DP_SSC_FLAG_48000 | A2DP_SSC_FLAG_HIFI)) {
    p_selectable->sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_48000;
  }
  if (shared & A2DP_SSC_SUPPORTED_SAMPLE_RATE_MASK) {
    p_selectable->bits_per_sample |= BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16;
  }
  if (shared & A2DP_SSC_FLAG_HIFI) {
    p_selectable->bits_per_sample |= BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24;
  }
  if (ssc_uhq_allowed(peer_flags)) {
    p_selectable->sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_96000;
    p_selectable->bits_per_sample |= BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32;
  }
  p_selectable->channel_mode = BTAV_A2DP_CODEC_CHANNEL_MODE_STEREO;
}

// Returns true if the user configuration asks for UHQ v2: codec_specific_1
// A2DP_SSC_UHQ_ON, or no UHQ preference and a 96 kHz sample rate.
// A2DP_SSC_UHQ_OFF asks for the default rule whatever the sample rate.
static bool ssc_uhq_requested(const btav_a2dp_codec_config_t& user_config) {
  if (user_config.codec_specific_1 == A2DP_SSC_UHQ_ON) {
    return true;
  }
  if (user_config.codec_specific_1 == A2DP_SSC_UHQ_OFF) {
    return false;
  }
  return user_config.sample_rate == BTAV_A2DP_CODEC_SAMPLE_RATE_96000;
}

// Selects the mode bit of the configuration against a peer capability with
// |peer_flags|: UHQ v2 when requested and allowed, else the user's 44.1 kHz,
// 48 kHz/16-bit or 48 kHz/24-bit (HiFi) choice when the peer offers it, else
// HiFi, else 44.1 kHz, else 48 kHz. Returns 0 if no mode is shared.
static uint8_t ssc_select_mode(uint8_t peer_flags, const btav_a2dp_codec_config_t& user_config) {
  uint8_t shared = a2dp_ssc_source_caps.flags & peer_flags;

  if (ssc_uhq_requested(user_config) && ssc_uhq_allowed(peer_flags)) {
    return A2DP_SSC_FLAG_UHQ_V2;
  }

  switch (user_config.sample_rate) {
    case BTAV_A2DP_CODEC_SAMPLE_RATE_44100:
      // 44.1 kHz exists only as 16-bit.
      if (shared & A2DP_SSC_FLAG_44100) {
        return A2DP_SSC_FLAG_44100;
      }
      break;
    case BTAV_A2DP_CODEC_SAMPLE_RATE_48000:
      if (user_config.bits_per_sample == BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16) {
        if (shared & A2DP_SSC_FLAG_48000) {
          return A2DP_SSC_FLAG_48000;
        }
        break;
      }
      if (shared & A2DP_SSC_FLAG_HIFI) {
        return A2DP_SSC_FLAG_HIFI;
      }
      if (shared & A2DP_SSC_FLAG_48000) {
        return A2DP_SSC_FLAG_48000;
      }
      break;
    default:
      break;
  }

  if (shared & A2DP_SSC_FLAG_HIFI) {
    return A2DP_SSC_FLAG_HIFI;
  }
  if (shared & A2DP_SSC_FLAG_44100) {
    return A2DP_SSC_FLAG_44100;
  }
  if (shared & A2DP_SSC_FLAG_48000) {
    return A2DP_SSC_FLAG_48000;
  }
  return 0;
}

tA2DP_STATUS A2dpCodecConfigSscSource::setCodecConfig(const uint8_t* p_peer_codec_info,
                                                      bool is_capability,
                                                      uint8_t* p_result_codec_config) {
  std::lock_guard<std::recursive_mutex> lock(codec_mutex_);
  tA2DP_SSC_CIE peer_info_cie;
  tA2DP_SSC_CIE result_config_cie;
  uint8_t mode;
  uint8_t selectable_flags;
  tA2DP_SSC_CIE cached_capability_cie;
  bool peer_info_built;

  // Save the internal state
  btav_a2dp_codec_config_t saved_codec_config = codec_config_;
  btav_a2dp_codec_config_t saved_codec_selectable_capability = codec_selectable_capability_;
  btav_a2dp_codec_config_t saved_codec_user_config = codec_user_config_;
  btav_a2dp_codec_config_t saved_codec_audio_config = codec_audio_config_;
  bluetooth::a2dp::MediaCodecCapabilities saved_ota_codec_config = ota_codec_config_;
  bluetooth::a2dp::MediaCodecCapabilities saved_ota_codec_peer_capability =
          ota_codec_peer_capability_;
  bluetooth::a2dp::MediaCodecCapabilities saved_ota_codec_peer_config = ota_codec_peer_config_;

  tA2DP_STATUS status = A2DP_ParseInfoSsc(&peer_info_cie, p_peer_codec_info, is_capability);
  if (status != A2DP_SUCCESS) {
    log::error("can't parse peer's capabilities: error = {}", status);
    goto fail;
  }

  //
  // Build the preferred configuration
  //
  memset(&result_config_cie, 0, sizeof(result_config_cie));
  result_config_cie.vendorId = a2dp_ssc_source_caps.vendorId;
  result_config_cie.codecId = a2dp_ssc_source_caps.codecId;

  //
  // Select the mode: from a capability per ssc_select_mode(); a peer
  // configuration, already validated, keeps its mode.
  //
  if (is_capability) {
    mode = ssc_select_mode(peer_info_cie.flags, codec_user_config_);
  } else {
    mode = peer_info_cie.flags & A2DP_SSC_CONFIG_MODE_MASK;
  }
  //
  // The selectable capability comes from the peer capability. A peer
  // configuration holds one mode: it rebuilds the selectable capability only
  // when no capability is cached.
  //
  selectable_flags = peer_info_cie.flags;
  if (!is_capability && ota_codec_peer_capability_.length() == A2DP_SSC_CODEC_LEN) {
    if (A2DP_ParseInfoSsc(&cached_capability_cie, ota_codec_peer_capability_.data(), true) ==
        A2DP_SUCCESS) {
      selectable_flags = cached_capability_cie.flags;
      if ((peer_info_cie.flags & ~selectable_flags) != 0 ||
          (mode == A2DP_SSC_FLAG_UHQ_V2 && !ssc_uhq_allowed(selectable_flags))) {
        status = AVDTP_UNSUPPORTED_CONFIGURATION;
        goto fail;
      }
    }
  }
  ssc_set_selectable_capability(selectable_flags, &codec_selectable_capability_);
  codec_config_.codec_specific_1 = A2DP_SSC_UHQ_OFF;
  switch (mode) {
    case A2DP_SSC_FLAG_UHQ_V2:
      codec_config_.sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_96000;
      codec_config_.bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32;
      codec_config_.codec_specific_1 = A2DP_SSC_UHQ_ON;
      break;
    case A2DP_SSC_FLAG_HIFI:
      codec_config_.sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_48000;
      codec_config_.bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24;
      break;
    case A2DP_SSC_FLAG_44100:
      codec_config_.sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_44100;
      codec_config_.bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16;
      break;
    case A2DP_SSC_FLAG_48000:
      codec_config_.sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_48000;
      codec_config_.bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16;
      break;
    default:
      log::error("cannot match a mode: local caps = 0x{:x} peer info = 0x{:x}",
                 a2dp_ssc_source_caps.flags, peer_info_cie.flags);
      status = A2DP_NOT_SUPPORTED_SAMPLING_FREQUENCY;
      goto fail;
  }
  result_config_cie.flags = mode;

  //
  // Select the bitrate: follow the peer's unlimited-bitrate bit.
  //
  result_config_cie.flags |=
          a2dp_ssc_source_caps.flags & peer_info_cie.flags & A2DP_SSC_FLAG_UNLIMITED_BITRATE;

  //
  // The channel mode is fixed: stereo. Sample rate and bit depth follow the
  // mode; neither is part of the SSC element sent OTA.
  //
  codec_config_.channel_mode = BTAV_A2DP_CODEC_CHANNEL_MODE_STEREO;

  if (!A2DP_BuildInfoSsc(AVDT_MEDIA_TYPE_AUDIO, &result_config_cie, p_result_codec_config)) {
    log::error("failed to BuildInfoSsc for result_config_cie");
    status = AVDTP_UNSUPPORTED_CONFIGURATION;
    goto fail;
  }

  // Create a local copy of the peer codec capability or configuration, and
  // the result codec config.
  if (is_capability) {
    peer_info_built = A2DP_BuildInfoSsc(AVDT_MEDIA_TYPE_AUDIO, &peer_info_cie,
                                        ota_codec_peer_capability_.data());
  } else {
    peer_info_built = A2DP_BuildInfoSsc(AVDT_MEDIA_TYPE_AUDIO, &peer_info_cie,
                                        ota_codec_peer_config_.data());
  }
  if (!peer_info_built ||
      !A2DP_BuildInfoSsc(AVDT_MEDIA_TYPE_AUDIO, &result_config_cie, ota_codec_config_.data())) {
    log::error("failed to build media codec capabilities");
    status = AVDTP_UNSUPPORTED_CONFIGURATION;
    goto fail;
  }
  return A2DP_SUCCESS;

fail:
  // Restore the internal state
  codec_config_ = saved_codec_config;
  codec_selectable_capability_ = saved_codec_selectable_capability;
  codec_user_config_ = saved_codec_user_config;
  codec_audio_config_ = saved_codec_audio_config;
  ota_codec_config_ = saved_ota_codec_config;
  ota_codec_peer_capability_ = saved_ota_codec_peer_capability;
  ota_codec_peer_config_ = saved_ota_codec_peer_config;
  return status;
}

bool A2dpCodecConfigSscSource::setPeerCodecCapabilities(
        const uint8_t* p_peer_codec_capabilities) {
  std::lock_guard<std::recursive_mutex> lock(codec_mutex_);
  tA2DP_SSC_CIE peer_info_cie;

  tA2DP_STATUS status = A2DP_ParseInfoSsc(&peer_info_cie, p_peer_codec_capabilities, true);
  if (status != A2DP_SUCCESS) {
    log::error("can't parse peer's capabilities: error = {}", status);
    return false;
  }

  bluetooth::a2dp::MediaCodecCapabilities peer_capability;
  if (!A2DP_BuildInfoSsc(AVDT_MEDIA_TYPE_AUDIO, &peer_info_cie, peer_capability.data())) {
    log::error("failed to build media codec capabilities");
    return false;
  }

  ssc_set_selectable_capability(peer_info_cie.flags, &codec_selectable_capability_);
  ota_codec_peer_capability_ = peer_capability;
  return true;
}

int A2dpCodecConfigSscSource::getTrackBitRate() const {
  return A2DP_VendorGetBitRateSsc(ota_codec_config_.data());
}
