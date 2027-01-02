/******************************************************************************
 *
 *  Copyright 2016 The Android Open Source Project
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at:
 *
 *  http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 *
 ******************************************************************************/

#include <bluetooth/sysprop.h>
#include <dlfcn.h>
#include <gtest/gtest.h>

#include <array>
#include <cstring>
#include <set>
#include <vector>

#include "stack/include/a2dp_aac.h"
#include "stack/include/a2dp_api.h"
#include "stack/include/a2dp_codec_api.h"
#include "stack/include/a2dp_sbc.h"
#include "stack/include/a2dp_vendor.h"
#include "stack/include/a2dp_vendor_aac_eld.h"
#include "stack/include/a2dp_vendor_aptx_adaptive.h"
#include "stack/include/a2dp_vendor_opus_constants.h"
#include "stack/include/a2dp_vendor_ssc.h"
#include "stack/include/bt_hdr.h"

namespace {
const uint8_t codec_info_sbc[AVDT_CODEC_SIZE] = {
        6,                   // Length (A2DP_SBC_INFO_LEN)
        0,                   // Media Type: AVDT_MEDIA_TYPE_AUDIO
        0,                   // Media Codec Type: A2DP_MEDIA_CT_SBC
        0x20 | 0x01,         // Sample Frequency: A2DP_SBC_IE_SAMP_FREQ_44 |
                             // Channel Mode: A2DP_SBC_IE_CH_MD_JOINT
        0x10 | 0x04 | 0x01,  // Block Length: A2DP_SBC_IE_BLOCKS_16 |
                             // Subbands: A2DP_SBC_IE_SUBBAND_8 |
                             // Allocation Method: A2DP_SBC_IE_ALLOC_MD_L
        2,                   // MinimumBitpool Value: A2DP_SBC_IE_MIN_BITPOOL
        53,                  // Maximum Bitpool Value: A2DP_SBC_MAX_BITPOOL
        7,                   // Fake
        8,                   // Fake
        9                    // Fake
};

const uint8_t codec_info_sbc_capability[AVDT_CODEC_SIZE] = {
        6,                           // Length (A2DP_SBC_INFO_LEN)
        0,                           // Media Type: AVDT_MEDIA_TYPE_AUDIO
        0,                           // Media Codec Type: A2DP_MEDIA_CT_SBC
        0x20 |                       // Sample Frequency: A2DP_SBC_IE_SAMP_FREQ_44 |
                0x08 | 0x01,         // Channel Mode: A2DP_SBC_IE_CH_MD_MONO |
                                     // A2DP_SBC_IE_CH_MD_JOINT
        0x80 | 0x40 | 0x20 | 0x10 |  // Block Length: A2DP_SBC_IE_BLOCKS_4 |
                                     // A2DP_SBC_IE_BLOCKS_8 |
                                     // A2DP_SBC_IE_BLOCKS_12 |
                                     // A2DP_SBC_IE_BLOCKS_16 |
                0x04 |               // Subbands: A2DP_SBC_IE_SUBBAND_8 |
                0x01,                // Allocation Method: A2DP_SBC_IE_ALLOC_MD_L
        2,                           // MinimumBitpool Value: A2DP_SBC_IE_MIN_BITPOOL
        53,                          // Maximum Bitpool Value: A2DP_SBC_MAX_BITPOOL
        7,                           // Fake
        8,                           // Fake
        9                            // Fake
};

const uint8_t codec_info_sbc_sink_capability[AVDT_CODEC_SIZE] = {
        6,                                  // Length (A2DP_SBC_INFO_LEN)
        0,                                  // Media Type: AVDT_MEDIA_TYPE_AUDIO
        0,                                  // Media Codec Type: A2DP_MEDIA_CT_SBC
        0x20 | 0x10 |                       // Sample Frequency: A2DP_SBC_IE_SAMP_FREQ_44 |
                                            // A2DP_SBC_IE_SAMP_FREQ_48 |
                0x08 | 0x04 | 0x02 | 0x01,  // Channel Mode: A2DP_SBC_IE_CH_MD_MONO |
                                            // A2DP_SBC_IE_CH_MD_DUAL |
                                            // A2DP_SBC_IE_CH_MD_STEREO |
                                            // A2DP_SBC_IE_CH_MD_JOINT
        0x80 | 0x40 | 0x20 | 0x10 |         // Block Length: A2DP_SBC_IE_BLOCKS_4 |
                                            // A2DP_SBC_IE_BLOCKS_8 |
                                            // A2DP_SBC_IE_BLOCKS_12 |
                                            // A2DP_SBC_IE_BLOCKS_16 |
                0x08 | 0x04 |               // Subbands: A2DP_SBC_IE_SUBBAND_4 |
                                            // A2DP_SBC_IE_SUBBAND_8 |
                0x02 | 0x01,                // Allocation Method: A2DP_SBC_IE_ALLOC_MD_S |
                                            // A2DP_SBC_IE_ALLOC_MD_L
        2,                                  // MinimumBitpool Value: A2DP_SBC_IE_MIN_BITPOOL
        53,                                 // Maximum Bitpool Value: A2DP_SBC_MAX_BITPOOL
        7,                                  // Fake
        8,                                  // Fake
        9                                   // Fake
};

const uint8_t codec_info_aac[AVDT_CODEC_SIZE] = {
        8,           // Length (A2DP_AAC_INFO_LEN)
        0,           // Media Type: AVDT_MEDIA_TYPE_AUDIO
        2,           // Media Codec Type: A2DP_MEDIA_CT_AAC
        0x80,        // Object Type: A2DP_AAC_OBJECT_TYPE_MPEG2_LC
        0x01,        // Sampling Frequency: A2DP_AAC_SAMPLING_FREQ_44100
        0x04,        // Channels: A2DP_AAC_CHANNEL_MODE_STEREO
        0x00 | 0x4,  // Variable Bit Rate:
                     // A2DP_AAC_VARIABLE_BIT_RATE_DISABLED
                     // Bit Rate: 320000 = 0x4e200
        0xe2,        // Bit Rate: 320000 = 0x4e200
        0x00,        // Bit Rate: 320000 = 0x4e200
        7,           // Unused
        8,           // Unused
        9            // Unused
};

const uint8_t codec_info_aac_vbr[AVDT_CODEC_SIZE] = {
        8,           // Length (A2DP_AAC_INFO_LEN)
        0,           // Media Type: AVDT_MEDIA_TYPE_AUDIO
        2,           // Media Codec Type: A2DP_MEDIA_CT_AAC
        0x80,        // Object Type: A2DP_AAC_OBJECT_TYPE_MPEG2_LC
        0x01,        // Sampling Frequency: A2DP_AAC_SAMPLING_FREQ_44100
        0x04,        // Channels: A2DP_AAC_CHANNEL_MODE_STEREO
        0x80 | 0x4,  // Variable Bit Rate:
                     // A2DP_AAC_VARIABLE_BIT_RATE_ENABLED
                     // Bit Rate: 320000 = 0x4e200
        0xe2,        // Bit Rate: 320000 = 0x4e200
        0x00,        // Bit Rate: 320000 = 0x4e200
        7,           // Unused
        8,           // Unused
        9            // Unused
};

const uint8_t codec_info_aac_capability[AVDT_CODEC_SIZE] = {
        8,     // Length (A2DP_AAC_INFO_LEN)
        0,     // Media Type: AVDT_MEDIA_TYPE_AUDIO
        2,     // Media Codec Type: A2DP_MEDIA_CT_AAC
        0x80,  // Object Type: A2DP_AAC_OBJECT_TYPE_MPEG2_LC
        0x01,  // Sampling Frequency: A2DP_AAC_SAMPLING_FREQ_44100
        // TODO: AAC 48.0kHz sampling rate should be added back - see b/62301376
        0x04,        // Channels: A2DP_AAC_CHANNEL_MODE_STEREO
        0x00 | 0x4,  // Variable Bit Rate:
                     // A2DP_AAC_VARIABLE_BIT_RATE_DISABLED
                     // Bit Rate: 320000 = 0x4e200
        0xe2,        // Bit Rate: 320000 = 0x4e200
        0x00,        // Bit Rate: 320000 = 0x4e200
        7,           // Unused
        8,           // Unused
        9            // Unused
};

const uint8_t codec_info_aac_vbr_capability[AVDT_CODEC_SIZE] = {
        8,     // Length (A2DP_AAC_INFO_LEN)
        0,     // Media Type: AVDT_MEDIA_TYPE_AUDIO
        2,     // Media Codec Type: A2DP_MEDIA_CT_AAC
        0x80,  // Object Type: A2DP_AAC_OBJECT_TYPE_MPEG2_LC
        0x01,  // Sampling Frequency: A2DP_AAC_SAMPLING_FREQ_44100
        // TODO: AAC 48.0kHz sampling rate should be added back - see b/62301376
        0x04,        // Channels: A2DP_AAC_CHANNEL_MODE_STEREO
        0x80 | 0x4,  // Variable Bit Rate:
                     // A2DP_AAC_VARIABLE_BIT_RATE_ENABLED
                     // Bit Rate: 320000 = 0x4e200
        0xe2,        // Bit Rate: 320000 = 0x4e200
        0x00,        // Bit Rate: 320000 = 0x4e200
        7,           // Unused
        8,           // Unused
        9            // Unused
};

const uint8_t codec_info_aac_sink_capability[AVDT_CODEC_SIZE] = {
        8,                                 // Length (A2DP_AAC_INFO_LEN)
        0,                                 // Media Type: AVDT_MEDIA_TYPE_AUDIO
        2,                                 // Media Codec Type: A2DP_MEDIA_CT_AAC
        0x80 | 0x40 | 0x20 | 0x10,         // Object Type: A2DP_AAC_OBJECT_TYPE_MPEG2_LC |
                                           // A2DP_AAC_OBJECT_TYPE_MPEG4_LC
                                           // A2DP_AAC_OBJECT_TYPE_MPEG4_LTP
                                           // A2DP_AAC_OBJECT_TYPE_MPEG4_SCALABLE
        0x01,                              // Sampling Frequency: A2DP_AAC_SAMPLING_FREQ_44100
        0x80 | 0x20 | 0x10 | 0x08 | 0x04,  // Sampling Frequency:
                                           // A2DP_AAC_SAMPLING_FREQ_48000 |
                                           // A2DP_AAC_SAMPLING_FREQ_88200 |
                                           // A2DP_AAC_SAMPLING_FREQ_96000 |
                                           // Channels:
                                           // A2DP_AAC_CHANNEL_MODE_MONO |
                                           // A2DP_AAC_CHANNEL_MODE_STEREO
        0x80 | 0x4,                        // Variable Bit Rate:
                                           // A2DP_AAC_VARIABLE_BIT_RATE_ENABLED
                                           // Bit Rate: 320000 = 0x4e200
        0xe2,                              // Bit Rate: 320000 = 0x4e200
        0x00,                              // Bit Rate: 320000 = 0x4e200
        7,                                 // Fake
        8,                                 // Fake
        9                                  // Fake
};

const uint8_t codec_info_opus[AVDT_CODEC_SIZE] = {
        A2DP_OPUS_CODEC_LEN,         // Length
        AVDT_MEDIA_TYPE_AUDIO << 4,  // Media Type
        A2DP_MEDIA_CT_NON_A2DP,      // Media Codec Type Vendor
        (A2DP_OPUS_VENDOR_ID & 0x000000FF),
        (A2DP_OPUS_VENDOR_ID & 0x0000FF00) >> 8,
        (A2DP_OPUS_VENDOR_ID & 0x00FF0000) >> 16,
        (A2DP_OPUS_VENDOR_ID & 0xFF000000) >> 24,
        (A2DP_OPUS_CODEC_ID & 0x00FF),
        (A2DP_OPUS_CODEC_ID & 0xFF00) >> 8,
        A2DP_OPUS_CHANNEL_MODE_STEREO | A2DP_OPUS_20MS_FRAMESIZE | A2DP_OPUS_SAMPLING_FREQ_48000};

const uint8_t codec_info_opus_capability[AVDT_CODEC_SIZE] = {
        A2DP_OPUS_CODEC_LEN,         // Length
        AVDT_MEDIA_TYPE_AUDIO << 4,  // Media Type
        A2DP_MEDIA_CT_NON_A2DP,      // Media Codec Type Vendor
        (A2DP_OPUS_VENDOR_ID & 0x000000FF),
        (A2DP_OPUS_VENDOR_ID & 0x0000FF00) >> 8,
        (A2DP_OPUS_VENDOR_ID & 0x00FF0000) >> 16,
        (A2DP_OPUS_VENDOR_ID & 0xFF000000) >> 24,
        (A2DP_OPUS_CODEC_ID & 0x00FF),
        (A2DP_OPUS_CODEC_ID & 0xFF00) >> 8,
        A2DP_OPUS_CHANNEL_MODE_MONO | A2DP_OPUS_CHANNEL_MODE_STEREO | A2DP_OPUS_10MS_FRAMESIZE |
                A2DP_OPUS_20MS_FRAMESIZE | A2DP_OPUS_SAMPLING_FREQ_48000};

const uint8_t codec_info_opus_sink_capability[AVDT_CODEC_SIZE] = {
        A2DP_OPUS_CODEC_LEN,         // Length
        AVDT_MEDIA_TYPE_AUDIO << 4,  // Media Type
        A2DP_MEDIA_CT_NON_A2DP,      // Media Codec Type Vendor
        (A2DP_OPUS_VENDOR_ID & 0x000000FF),
        (A2DP_OPUS_VENDOR_ID & 0x0000FF00) >> 8,
        (A2DP_OPUS_VENDOR_ID & 0x00FF0000) >> 16,
        (A2DP_OPUS_VENDOR_ID & 0xFF000000) >> 24,
        (A2DP_OPUS_CODEC_ID & 0x00FF),
        (A2DP_OPUS_CODEC_ID & 0xFF00) >> 8,
        A2DP_OPUS_CHANNEL_MODE_MONO | A2DP_OPUS_CHANNEL_MODE_STEREO | A2DP_OPUS_10MS_FRAMESIZE |
                A2DP_OPUS_20MS_FRAMESIZE | A2DP_OPUS_SAMPLING_FREQ_48000};

const uint8_t codec_info_non_a2dp[AVDT_CODEC_SIZE] = {
        8,              // Length
        0,              // Media Type: AVDT_MEDIA_TYPE_AUDIO
        0xFF,           // Media Codec Type: A2DP_MEDIA_CT_NON_A2DP
        3,    4, 0, 0,  // Vendor ID: LSB first, upper two octets should be 0
        7,    8,        // Codec ID: LSB first
        9               // Fake
};

const uint8_t codec_info_non_a2dp_fake[AVDT_CODEC_SIZE] = {
        8,              // Length
        0,              // Media Type: AVDT_MEDIA_TYPE_AUDIO
        0xFF,           // Media Codec Type: A2DP_MEDIA_CT_NON_A2DP
        3,    4, 0, 0,  // Vendor ID: LSB first, upper two octets should be 0
        7,    8,        // Codec ID: LSB first
        10              // Unused
};

}  // namespace

class StackA2dpTest : public ::testing::Test {
protected:
  StackA2dpTest() {
    // Create the set with all supported codecs
    for (int i = BTAV_A2DP_CODEC_INDEX_MIN; i < BTAV_A2DP_CODEC_INDEX_MAX; i++) {
      btav_a2dp_codec_index_t codec_index = static_cast<btav_a2dp_codec_index_t>(i);

      bool supported = false;
      switch (codec_index) {
        case BTAV_A2DP_CODEC_INDEX_SOURCE_SBC:
        case BTAV_A2DP_CODEC_INDEX_SOURCE_AAC:
        case BTAV_A2DP_CODEC_INDEX_SOURCE_APTX:
        case BTAV_A2DP_CODEC_INDEX_SOURCE_APTX_HD:
        case BTAV_A2DP_CODEC_INDEX_SOURCE_LDAC:
        case BTAV_A2DP_CODEC_INDEX_SOURCE_OPUS:
          supported = true;
          break;
        case BTAV_A2DP_CODEC_INDEX_SOURCE_LHDCV5:
        case BTAV_A2DP_CODEC_INDEX_SOURCE_LHDCV3:
          supported = true;
          break;
        case BTAV_A2DP_CODEC_INDEX_SOURCE_AAC_ELD:
        case BTAV_A2DP_CODEC_INDEX_SOURCE_APTX_ADAPTIVE:
        case BTAV_A2DP_CODEC_INDEX_SOURCE_SSC:
          supported = true;
          break;
        case BTAV_A2DP_CODEC_INDEX_SINK_SBC:
        case BTAV_A2DP_CODEC_INDEX_SINK_AAC:
        case BTAV_A2DP_CODEC_INDEX_SINK_OPUS:
          supported = true;
          break;
        case BTAV_A2DP_CODEC_INDEX_MAX:
        case BTAV_A2DP_CODEC_INDEX_SOURCE_MAX:
        case BTAV_A2DP_CODEC_INDEX_SINK_MAX:
        case BTAV_A2DP_CODEC_INDEX_SOURCE_LC3:
          // Needed to avoid using "default:" case so we can capture when
          // a new codec is added, and it can be included here.
          break;
      }

      if (supported) {
        supported_codecs_.insert(codec_index);
      }
    }
  }

  bool has_codec_support(btav_a2dp_codec_index_t codec_index) {
    return supported_codecs_.find(codec_index) != supported_codecs_.end();
  }

private:
  std::set<btav_a2dp_codec_index_t> supported_codecs_;
};

class A2dpCodecConfigTest : public StackA2dpTest {};

TEST_F(StackA2dpTest, test_a2dp_bits_set) {
  EXPECT_TRUE(A2DP_BitsSet(0x0) == A2DP_SET_ZERO_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0x1) == A2DP_SET_ONE_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0x2) == A2DP_SET_ONE_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0x3) == A2DP_SET_MULTL_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0x7f) == A2DP_SET_MULTL_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0x80) == A2DP_SET_ONE_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0x81) == A2DP_SET_MULTL_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0xc0) == A2DP_SET_MULTL_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0xff) == A2DP_SET_MULTL_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0x8000) == A2DP_SET_ONE_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0x8001) == A2DP_SET_MULTL_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0xc000) == A2DP_SET_MULTL_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0xffff) == A2DP_SET_MULTL_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0x80000) == A2DP_SET_ONE_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0x80001) == A2DP_SET_MULTL_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0xc0000) == A2DP_SET_MULTL_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0xfffff) == A2DP_SET_MULTL_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0x80000000) == A2DP_SET_ONE_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0x80000001) == A2DP_SET_MULTL_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0xc0000000) == A2DP_SET_MULTL_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0xffffffff) == A2DP_SET_MULTL_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0x8000000000000000) == A2DP_SET_ONE_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0x8000000000000001) == A2DP_SET_MULTL_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0xc000000000000000) == A2DP_SET_MULTL_BIT);
  EXPECT_TRUE(A2DP_BitsSet(0xffffffffffffffff) == A2DP_SET_MULTL_BIT);
}

TEST_F(StackA2dpTest, test_a2dp_is_codec_valid_sbc) {
  EXPECT_TRUE(A2DP_IsSourceCodecValid(codec_info_sbc));
  EXPECT_TRUE(A2DP_IsSourceCodecValid(codec_info_sbc_capability));
  EXPECT_TRUE(A2DP_IsPeerSourceCodecValid(codec_info_sbc));
  EXPECT_TRUE(A2DP_IsPeerSourceCodecValid(codec_info_sbc_capability));

  EXPECT_TRUE(A2DP_IsPeerSinkCodecValid(codec_info_sbc_sink_capability));

  EXPECT_FALSE(A2DP_IsSourceCodecValid(codec_info_non_a2dp));
  EXPECT_FALSE(A2DP_IsPeerSourceCodecValid(codec_info_non_a2dp));
  EXPECT_FALSE(A2DP_IsPeerSinkCodecValid(codec_info_non_a2dp));

  // Test with invalid SBC codecs
  uint8_t codec_info_sbc_invalid[AVDT_CODEC_SIZE];
  memset(codec_info_sbc_invalid, 0, sizeof(codec_info_sbc_invalid));
  EXPECT_FALSE(A2DP_IsSourceCodecValid(codec_info_sbc_invalid));
  EXPECT_FALSE(A2DP_IsPeerSourceCodecValid(codec_info_sbc_invalid));
  EXPECT_FALSE(A2DP_IsPeerSinkCodecValid(codec_info_sbc_invalid));

  memcpy(codec_info_sbc_invalid, codec_info_sbc, sizeof(codec_info_sbc));
  codec_info_sbc_invalid[0] = 0;  // Corrupt the Length field
  EXPECT_FALSE(A2DP_IsSourceCodecValid(codec_info_sbc_invalid));
  EXPECT_FALSE(A2DP_IsPeerSourceCodecValid(codec_info_sbc_invalid));
  EXPECT_FALSE(A2DP_IsPeerSinkCodecValid(codec_info_sbc_invalid));

  memcpy(codec_info_sbc_invalid, codec_info_sbc, sizeof(codec_info_sbc));
  codec_info_sbc_invalid[1] = 0xff;  // Corrupt the Media Type field
  EXPECT_FALSE(A2DP_IsSourceCodecValid(codec_info_sbc_invalid));
  EXPECT_FALSE(A2DP_IsPeerSourceCodecValid(codec_info_sbc_invalid));
  EXPECT_FALSE(A2DP_IsPeerSinkCodecValid(codec_info_sbc_invalid));
}

TEST_F(StackA2dpTest, test_a2dp_is_codec_valid_aac) {
  ASSERT_TRUE(A2DP_IsSourceCodecValid(codec_info_aac_vbr));
  ASSERT_TRUE(A2DP_IsSourceCodecValid(codec_info_aac_vbr_capability));
  ASSERT_TRUE(A2DP_IsPeerSourceCodecValid(codec_info_aac_vbr));
  ASSERT_TRUE(A2DP_IsPeerSourceCodecValid(codec_info_aac_vbr_capability));
  EXPECT_TRUE(A2DP_IsSourceCodecValid(codec_info_aac));
  EXPECT_TRUE(A2DP_IsSourceCodecValid(codec_info_aac_capability));
  EXPECT_TRUE(A2DP_IsPeerSourceCodecValid(codec_info_aac));
  EXPECT_TRUE(A2DP_IsPeerSourceCodecValid(codec_info_aac_capability));

  EXPECT_TRUE(A2DP_IsPeerSinkCodecValid(codec_info_aac_sink_capability));

  // Test with invalid AAC codecs
  uint8_t codec_info_aac_invalid[AVDT_CODEC_SIZE];
  memcpy(codec_info_aac_invalid, codec_info_aac, sizeof(codec_info_aac));
  codec_info_aac_invalid[0] = 0;  // Corrupt the Length field
  EXPECT_FALSE(A2DP_IsSourceCodecValid(codec_info_aac_invalid));
  EXPECT_FALSE(A2DP_IsPeerSourceCodecValid(codec_info_aac_invalid));
  EXPECT_FALSE(A2DP_IsPeerSinkCodecValid(codec_info_aac_invalid));

  memcpy(codec_info_aac_invalid, codec_info_aac, sizeof(codec_info_aac));
  codec_info_aac_invalid[1] = 0xff;  // Corrupt the Media Type field
  EXPECT_FALSE(A2DP_IsSourceCodecValid(codec_info_aac_invalid));
  EXPECT_FALSE(A2DP_IsPeerSourceCodecValid(codec_info_aac_invalid));
  EXPECT_FALSE(A2DP_IsPeerSinkCodecValid(codec_info_aac_invalid));
}

TEST_F(StackA2dpTest, test_a2dp_is_codec_valid_opus) {
  ASSERT_TRUE(A2DP_IsVendorSourceCodecValid(codec_info_opus));
  ASSERT_TRUE(A2DP_IsVendorSourceCodecValid(codec_info_opus_capability));
  ASSERT_TRUE(A2DP_IsVendorPeerSourceCodecValid(codec_info_opus));
  ASSERT_TRUE(A2DP_IsVendorPeerSourceCodecValid(codec_info_opus_capability));

  ASSERT_TRUE(A2DP_IsVendorPeerSinkCodecValid(codec_info_opus_sink_capability));

  // Test with invalid Opus configuration
  uint8_t codec_info_opus_invalid[AVDT_CODEC_SIZE];
  memcpy(codec_info_opus_invalid, codec_info_opus, sizeof(codec_info_opus));
  codec_info_opus_invalid[0] = 0;  // Corrupt the Length field
  ASSERT_FALSE(A2DP_IsVendorSourceCodecValid(codec_info_opus_invalid));
  ASSERT_FALSE(A2DP_IsVendorPeerSourceCodecValid(codec_info_opus_invalid));
  ASSERT_FALSE(A2DP_IsVendorPeerSinkCodecValid(codec_info_opus_invalid));

  memcpy(codec_info_opus_invalid, codec_info_opus, sizeof(codec_info_opus));
  codec_info_opus_invalid[1] = 0xff;  // Corrupt the Media Type field
  ASSERT_FALSE(A2DP_IsVendorSourceCodecValid(codec_info_opus_invalid));
  ASSERT_FALSE(A2DP_IsVendorPeerSourceCodecValid(codec_info_opus_invalid));
  ASSERT_FALSE(A2DP_IsVendorPeerSinkCodecValid(codec_info_opus_invalid));
}

TEST_F(StackA2dpTest, test_a2dp_get_codec_type) {
  tA2DP_CODEC_TYPE codec_type = A2DP_GetCodecType(codec_info_sbc);
  EXPECT_EQ(codec_type, A2DP_MEDIA_CT_SBC);

  codec_type = A2DP_GetCodecType(codec_info_aac);
  EXPECT_EQ(codec_type, A2DP_MEDIA_CT_AAC);

  codec_type = A2DP_GetCodecType(codec_info_opus);
  ASSERT_EQ(codec_type, A2DP_MEDIA_CT_NON_A2DP);

  codec_type = A2DP_GetCodecType(codec_info_non_a2dp);
  EXPECT_EQ(codec_type, A2DP_MEDIA_CT_NON_A2DP);
}

TEST_F(StackA2dpTest, test_a2dp_is_sink_codec_supported) {
  EXPECT_EQ(A2DP_IsSinkCodecSupported(codec_info_sbc), A2DP_SUCCESS);
  EXPECT_NE(A2DP_IsSinkCodecSupported(codec_info_sbc_capability), A2DP_SUCCESS);
  EXPECT_NE(A2DP_IsSinkCodecSupported(codec_info_sbc_sink_capability), A2DP_SUCCESS);

  EXPECT_EQ(A2DP_IsSinkCodecSupported(codec_info_aac), A2DP_SUCCESS);
  // NOTE: The test below should be EXPECT_FALSE.
  // However, codec_info_aac_capability is practically same as codec_info_aac,
  // therefore we cannot differentiate it as a capability.
  EXPECT_EQ(A2DP_IsSinkCodecSupported(codec_info_aac_capability), A2DP_SUCCESS);
  EXPECT_NE(A2DP_IsSinkCodecSupported(codec_info_aac_sink_capability), A2DP_SUCCESS);

  EXPECT_NE(A2DP_IsSinkCodecSupported(codec_info_non_a2dp), A2DP_SUCCESS);
}

TEST_F(StackA2dpTest, test_init_default_codec) {
  uint8_t codec_info_result[AVDT_CODEC_SIZE];

  memset(codec_info_result, 0, sizeof(codec_info_result));
  A2DP_InitDefaultCodec(codec_info_result);

  // Compare the result codec with the local test codec info
  for (size_t i = 0; i < codec_info_sbc[0] + 1; i++) {
    EXPECT_EQ(codec_info_result[i], codec_info_sbc[i]);
  }
}

TEST_F(StackA2dpTest, test_a2dp_uses_rtp_header) {
  EXPECT_TRUE(A2DP_UsesRtpHeader(true, codec_info_sbc));
  EXPECT_TRUE(A2DP_UsesRtpHeader(false, codec_info_sbc));

  EXPECT_TRUE(A2DP_UsesRtpHeader(true, codec_info_aac));
  EXPECT_TRUE(A2DP_UsesRtpHeader(false, codec_info_aac));

  ASSERT_TRUE(A2DP_VendorUsesRtpHeader(true, codec_info_opus));
  ASSERT_TRUE(A2DP_VendorUsesRtpHeader(false, codec_info_opus));

  EXPECT_TRUE(A2DP_UsesRtpHeader(true, codec_info_non_a2dp));
  EXPECT_TRUE(A2DP_UsesRtpHeader(false, codec_info_non_a2dp));
}

TEST_F(StackA2dpTest, test_a2dp_get_media_type) {
  uint8_t codec_info_test[AVDT_CODEC_SIZE];

  EXPECT_EQ(A2DP_GetMediaType(codec_info_sbc), AVDT_MEDIA_TYPE_AUDIO);
  EXPECT_EQ(A2DP_GetMediaType(codec_info_aac), AVDT_MEDIA_TYPE_AUDIO);
  EXPECT_EQ(A2DP_GetMediaType(codec_info_non_a2dp), AVDT_MEDIA_TYPE_AUDIO);

  // Prepare fake codec info for video and for multimedia
  memset(codec_info_test, 0, sizeof(codec_info_test));
  codec_info_test[0] = sizeof(codec_info_test);
  codec_info_test[1] = 0x01 << 4;
  EXPECT_EQ(A2DP_GetMediaType(codec_info_test), AVDT_MEDIA_TYPE_VIDEO);
  codec_info_test[1] = 0x02 << 4;
  EXPECT_EQ(A2DP_GetMediaType(codec_info_test), AVDT_MEDIA_TYPE_MULTI);
}

TEST_F(StackA2dpTest, test_a2dp_codec_name) {
  EXPECT_STREQ(A2DP_CodecName(codec_info_sbc), "SBC");
  EXPECT_STREQ(A2DP_CodecName(codec_info_sbc_capability), "SBC");
  EXPECT_STREQ(A2DP_CodecName(codec_info_sbc_sink_capability), "SBC");
  EXPECT_STREQ(A2DP_CodecName(codec_info_aac), "AAC");
  EXPECT_STREQ(A2DP_CodecName(codec_info_aac_capability), "AAC");
  EXPECT_STREQ(A2DP_CodecName(codec_info_aac_sink_capability), "AAC");
  ASSERT_STREQ(A2DP_CodecName(codec_info_opus), "Opus");
  ASSERT_STREQ(A2DP_CodecName(codec_info_opus_capability), "Opus");
  ASSERT_STREQ(A2DP_CodecName(codec_info_opus_sink_capability), "Opus");
}

TEST_F(StackA2dpTest, test_a2dp_vendor) {
  EXPECT_EQ(A2DP_VendorCodecGetVendorId(codec_info_non_a2dp), (uint32_t)0x00000403);
  EXPECT_EQ(A2DP_VendorCodecGetCodecId(codec_info_non_a2dp), (uint16_t)0x0807);
  EXPECT_TRUE(A2DP_VendorUsesRtpHeader(true, codec_info_non_a2dp));
  EXPECT_TRUE(A2DP_VendorUsesRtpHeader(false, codec_info_non_a2dp));
}

TEST_F(StackA2dpTest, test_a2dp_codec_type_equals) {
  EXPECT_TRUE(A2DP_CodecTypeEquals(codec_info_sbc, codec_info_sbc_capability));
  EXPECT_TRUE(A2DP_CodecTypeEquals(codec_info_sbc, codec_info_sbc_sink_capability));

  EXPECT_TRUE(A2DP_CodecTypeEquals(codec_info_aac, codec_info_aac_capability));
  EXPECT_TRUE(A2DP_CodecTypeEquals(codec_info_aac, codec_info_aac_sink_capability));

  ASSERT_TRUE(A2DP_VendorCodecTypeEquals(codec_info_opus, codec_info_opus_capability));
  ASSERT_TRUE(A2DP_VendorCodecTypeEquals(codec_info_opus, codec_info_opus_sink_capability));

  EXPECT_TRUE(A2DP_CodecTypeEquals(codec_info_non_a2dp, codec_info_non_a2dp_fake));

  EXPECT_FALSE(A2DP_CodecTypeEquals(codec_info_sbc, codec_info_non_a2dp));
  EXPECT_FALSE(A2DP_CodecTypeEquals(codec_info_aac, codec_info_non_a2dp));
  EXPECT_FALSE(A2DP_CodecTypeEquals(codec_info_sbc, codec_info_aac));
}

TEST_F(StackA2dpTest, test_a2dp_codec_equals) {
  uint8_t codec_info_sbc_test[AVDT_CODEC_SIZE];
  uint8_t codec_info_aac_test[AVDT_CODEC_SIZE];
  uint8_t codec_info_opus_test[AVDT_CODEC_SIZE];
  uint8_t codec_info_non_a2dp_test[AVDT_CODEC_SIZE];

  // Test two identical SBC codecs
  memset(codec_info_sbc_test, 0xAB, sizeof(codec_info_sbc_test));
  memcpy(codec_info_sbc_test, codec_info_sbc, sizeof(codec_info_sbc));
  EXPECT_TRUE(A2DP_CodecEquals(codec_info_sbc, codec_info_sbc_test));

  // Test two identical AAC codecs
  memset(codec_info_aac_test, 0xAB, sizeof(codec_info_aac_test));
  memcpy(codec_info_aac_test, codec_info_aac, sizeof(codec_info_aac));
  EXPECT_TRUE(A2DP_CodecEquals(codec_info_aac, codec_info_aac_test));

  // Test two identical Opus codecs
  memset(codec_info_opus_test, 0xAB, sizeof(codec_info_opus_test));
  memcpy(codec_info_opus_test, codec_info_opus, sizeof(codec_info_opus));
  ASSERT_TRUE(A2DP_CodecEquals(codec_info_opus, codec_info_opus_test));

  // Test two identical non-A2DP codecs that are not recognized
  memset(codec_info_non_a2dp_test, 0xAB, sizeof(codec_info_non_a2dp_test));
  memcpy(codec_info_non_a2dp_test, codec_info_non_a2dp, sizeof(codec_info_non_a2dp));
  EXPECT_FALSE(A2DP_CodecEquals(codec_info_non_a2dp, codec_info_non_a2dp_test));

  // Test two codecs that have different types
  EXPECT_FALSE(A2DP_CodecEquals(codec_info_sbc, codec_info_non_a2dp));
  ASSERT_FALSE(A2DP_CodecEquals(codec_info_sbc, codec_info_aac));
  ASSERT_FALSE(A2DP_CodecEquals(codec_info_sbc, codec_info_opus));

  // Test two SBC codecs that are slightly different
  memset(codec_info_sbc_test, 0xAB, sizeof(codec_info_sbc_test));
  memcpy(codec_info_sbc_test, codec_info_sbc, sizeof(codec_info_sbc));
  codec_info_sbc_test[5] = codec_info_sbc[5] + 1;
  EXPECT_FALSE(A2DP_CodecEquals(codec_info_sbc, codec_info_sbc_test));
  codec_info_sbc_test[5] = codec_info_sbc[5];
  codec_info_sbc_test[6] = codec_info_sbc[6] + 1;
  EXPECT_FALSE(A2DP_CodecEquals(codec_info_sbc, codec_info_sbc_test));

  // Test two AAC codecs that are slightly different
  memset(codec_info_aac_test, 0xAB, sizeof(codec_info_aac_test));
  memcpy(codec_info_aac_test, codec_info_aac, sizeof(codec_info_aac));
  codec_info_aac_test[7] = codec_info_aac[7] + 1;
  EXPECT_FALSE(A2DP_CodecEquals(codec_info_aac, codec_info_aac_test));
  codec_info_aac_test[7] = codec_info_aac[7];
  codec_info_aac_test[8] = codec_info_aac[8] + 1;
  EXPECT_FALSE(A2DP_CodecEquals(codec_info_aac, codec_info_aac_test));

  // Test two SBC codecs that are identical, but with different fake
  // trailer data.
  memset(codec_info_sbc_test, 0xAB, sizeof(codec_info_sbc_test));
  memcpy(codec_info_sbc_test, codec_info_sbc, sizeof(codec_info_sbc));
  codec_info_sbc_test[7] = codec_info_sbc[7] + 1;
  EXPECT_TRUE(A2DP_CodecEquals(codec_info_sbc, codec_info_sbc_test));

  // Test two AAC codecs that are identical, but with different fake
  // trailer data.
  memset(codec_info_aac_test, 0xAB, sizeof(codec_info_aac_test));
  memcpy(codec_info_aac_test, codec_info_aac, sizeof(codec_info_aac));
  codec_info_aac_test[9] = codec_info_aac[9] + 1;
  EXPECT_TRUE(A2DP_CodecEquals(codec_info_aac, codec_info_aac_test));
}

TEST_F(StackA2dpTest, test_a2dp_get_track_sample_rate) {
  EXPECT_EQ(A2DP_GetTrackSampleRate(codec_info_sbc), 44100);
  EXPECT_EQ(A2DP_GetTrackSampleRate(codec_info_aac), 44100);
  ASSERT_EQ(A2DP_GetTrackSampleRate(codec_info_opus), 48000);
  EXPECT_EQ(A2DP_GetTrackSampleRate(codec_info_non_a2dp), -1);
}

TEST_F(StackA2dpTest, test_a2dp_get_track_channel_count) {
  EXPECT_EQ(A2DP_GetTrackChannelCount(codec_info_sbc), 2);
  EXPECT_EQ(A2DP_GetTrackChannelCount(codec_info_aac), 2);
  ASSERT_EQ(A2DP_GetTrackChannelCount(codec_info_opus), 2);
  EXPECT_EQ(A2DP_GetTrackChannelCount(codec_info_non_a2dp), -1);
}

TEST_F(StackA2dpTest, test_a2dp_get_number_of_subbands_sbc) {
  EXPECT_EQ(A2DP_GetNumberOfSubbandsSbc(codec_info_sbc), 8);
  EXPECT_EQ(A2DP_GetNumberOfSubbandsSbc(codec_info_aac), -1);
  EXPECT_EQ(A2DP_GetNumberOfSubbandsSbc(codec_info_non_a2dp), -1);
}

TEST_F(StackA2dpTest, test_a2dp_get_number_of_blocks_sbc) {
  EXPECT_EQ(A2DP_GetNumberOfBlocksSbc(codec_info_sbc), 16);
  EXPECT_EQ(A2DP_GetNumberOfBlocksSbc(codec_info_aac), -1);
  EXPECT_EQ(A2DP_GetNumberOfBlocksSbc(codec_info_non_a2dp), -1);
}

TEST_F(StackA2dpTest, test_a2dp_get_allocation_method_code_sbc) {
  EXPECT_EQ(A2DP_GetAllocationMethodCodeSbc(codec_info_sbc), 0);
  EXPECT_EQ(A2DP_GetAllocationMethodCodeSbc(codec_info_aac), -1);
  EXPECT_EQ(A2DP_GetAllocationMethodCodeSbc(codec_info_non_a2dp), -1);
}

TEST_F(StackA2dpTest, test_a2dp_get_channel_mode_code_sbc) {
  EXPECT_EQ(A2DP_GetChannelModeCodeSbc(codec_info_sbc), 3);
  EXPECT_EQ(A2DP_GetChannelModeCodeSbc(codec_info_aac), -1);
  EXPECT_EQ(A2DP_GetChannelModeCodeSbc(codec_info_non_a2dp), -1);
}

TEST_F(StackA2dpTest, test_a2dp_get_sampling_frequency_code_sbc) {
  EXPECT_EQ(A2DP_GetSamplingFrequencyCodeSbc(codec_info_sbc), 2);
  EXPECT_EQ(A2DP_GetSamplingFrequencyCodeSbc(codec_info_aac), -1);
  EXPECT_EQ(A2DP_GetSamplingFrequencyCodeSbc(codec_info_non_a2dp), -1);
}

TEST_F(StackA2dpTest, test_a2dp_get_min_bitpool_sbc) {
  EXPECT_EQ(A2DP_GetMinBitpoolSbc(codec_info_sbc), 2);
  EXPECT_EQ(A2DP_GetMinBitpoolSbc(codec_info_sbc_capability), 2);
  EXPECT_EQ(A2DP_GetMinBitpoolSbc(codec_info_sbc_sink_capability), 2);
  EXPECT_EQ(A2DP_GetMinBitpoolSbc(codec_info_aac), -1);
  EXPECT_EQ(A2DP_GetMinBitpoolSbc(codec_info_non_a2dp), -1);
}

TEST_F(StackA2dpTest, test_a2dp_get_max_bitpool_sbc) {
  EXPECT_EQ(A2DP_GetMaxBitpoolSbc(codec_info_sbc), 53);
  EXPECT_EQ(A2DP_GetMaxBitpoolSbc(codec_info_sbc_capability), 53);
  EXPECT_EQ(A2DP_GetMaxBitpoolSbc(codec_info_sbc_sink_capability), 53);
  EXPECT_EQ(A2DP_GetMaxBitpoolSbc(codec_info_aac), -1);
  EXPECT_EQ(A2DP_GetMaxBitpoolSbc(codec_info_non_a2dp), -1);
}

TEST_F(StackA2dpTest, test_a2dp_get_sink_track_channel_type) {
  EXPECT_EQ(A2DP_GetSinkTrackChannelType(codec_info_sbc), 3);
  EXPECT_EQ(A2DP_GetSinkTrackChannelType(codec_info_aac), 3);
  ASSERT_EQ(A2DP_GetSinkTrackChannelType(codec_info_opus), 2);
  EXPECT_EQ(A2DP_GetSinkTrackChannelType(codec_info_non_a2dp), -1);
}

TEST_F(StackA2dpTest, test_a2dp_get_object_type_code_aac) {
  EXPECT_EQ(A2DP_GetObjectTypeCodeAac(codec_info_sbc), -1);
  EXPECT_EQ(A2DP_GetObjectTypeCodeAac(codec_info_aac), 0x80);
  EXPECT_EQ(A2DP_GetObjectTypeCodeAac(codec_info_non_a2dp), -1);
}

TEST_F(StackA2dpTest, test_a2dp_get_channel_mode_code_aac) {
  EXPECT_EQ(A2DP_GetChannelModeCodeAac(codec_info_sbc), -1);
  EXPECT_EQ(A2DP_GetChannelModeCodeAac(codec_info_aac), 0x04);
  EXPECT_EQ(A2DP_GetChannelModeCodeAac(codec_info_non_a2dp), -1);
}

TEST_F(StackA2dpTest, test_a2dp_get_variable_bit_rate_support_aac) {
  EXPECT_EQ(A2DP_GetVariableBitRateSupportAac(codec_info_sbc), -1);
  EXPECT_EQ(A2DP_GetVariableBitRateSupportAac(codec_info_aac), 0);
  EXPECT_EQ(A2DP_GetVariableBitRateSupportAac(codec_info_non_a2dp), -1);
}

TEST_F(StackA2dpTest, test_a2dp_get_bit_rate_aac) {
  EXPECT_EQ(A2DP_GetBitRateAac(codec_info_sbc), -1);
  EXPECT_EQ(A2DP_GetBitRateAac(codec_info_aac), 320000);
  EXPECT_EQ(A2DP_GetBitRateAac(codec_info_non_a2dp), -1);
}

TEST_F(StackA2dpTest, test_a2dp_get_packet_timestamp) {
  uint8_t a2dp_data[1000];
  uint32_t timestamp;
  uint32_t* p_ts = reinterpret_cast<uint32_t*>(a2dp_data);

  memset(a2dp_data, 0xAB, sizeof(a2dp_data));
  *p_ts = 0x12345678;
  timestamp = 0xFFFFFFFF;
  EXPECT_TRUE(A2DP_GetPacketTimestamp(codec_info_sbc, a2dp_data, &timestamp));
  EXPECT_EQ(timestamp, static_cast<uint32_t>(0x12345678));

  memset(a2dp_data, 0xAB, sizeof(a2dp_data));
  *p_ts = 0x12345678;
  timestamp = 0xFFFFFFFF;
  EXPECT_TRUE(A2DP_GetPacketTimestamp(codec_info_aac, a2dp_data, &timestamp));
  EXPECT_EQ(timestamp, static_cast<uint32_t>(0x12345678));

  memset(a2dp_data, 0xAB, sizeof(a2dp_data));
  *p_ts = 0x12345678;
  timestamp = 0xFFFFFFFF;
  ASSERT_TRUE(A2DP_GetPacketTimestamp(codec_info_opus, a2dp_data, &timestamp));
  ASSERT_EQ(timestamp, static_cast<uint32_t>(0x12345678));

  memset(a2dp_data, 0xAB, sizeof(a2dp_data));
  *p_ts = 0x12345678;
  timestamp = 0xFFFFFFFF;
  EXPECT_FALSE(A2DP_GetPacketTimestamp(codec_info_non_a2dp, a2dp_data, &timestamp));
}

TEST_F(StackA2dpTest, test_a2dp_build_codec_header) {
  uint8_t a2dp_data[1000];
  BT_HDR* p_buf = reinterpret_cast<BT_HDR*>(a2dp_data);
  const uint16_t BT_HDR_LEN = 500;
  const uint16_t BT_HDR_OFFSET = 50;
  const uint8_t FRAMES_PER_PACKET = 0xCD;

  memset(a2dp_data, 0xAB, sizeof(a2dp_data));
  p_buf->len = BT_HDR_LEN;
  p_buf->offset = BT_HDR_OFFSET;
  EXPECT_TRUE(A2DP_BuildCodecHeader(codec_info_sbc, p_buf, FRAMES_PER_PACKET));
  EXPECT_EQ(p_buf->offset + 1,
            BT_HDR_OFFSET);               // Modified by A2DP_SBC_MPL_HDR_LEN
  EXPECT_EQ(p_buf->len - 1, BT_HDR_LEN);  // Modified by A2DP_SBC_MPL_HDR_LEN
  const uint8_t* p = reinterpret_cast<const uint8_t*>(p_buf + 1) + p_buf->offset;
  EXPECT_EQ(*p, static_cast<uint8_t>(0x0D));  // 0xCD masked with A2DP_SBC_HDR_NUM_MSK

  memset(a2dp_data, 0xAB, sizeof(a2dp_data));
  p_buf->len = BT_HDR_LEN;
  p_buf->offset = BT_HDR_OFFSET;
  EXPECT_TRUE(A2DP_BuildCodecHeader(codec_info_aac, p_buf, FRAMES_PER_PACKET));

  memset(a2dp_data, 0xAB, sizeof(a2dp_data));
  p_buf->len = BT_HDR_LEN;
  p_buf->offset = BT_HDR_OFFSET;
  EXPECT_FALSE(A2DP_BuildCodecHeader(codec_info_non_a2dp, p_buf, FRAMES_PER_PACKET));
}

TEST_F(StackA2dpTest, test_a2dp_source_codec_index) {
  // Explicit tests for known Source codecs
  EXPECT_EQ(A2DP_SourceCodecIndex(codec_info_sbc), BTAV_A2DP_CODEC_INDEX_SOURCE_SBC);
  EXPECT_EQ(A2DP_SourceCodecIndex(codec_info_sbc_capability), BTAV_A2DP_CODEC_INDEX_SOURCE_SBC);
  EXPECT_EQ(A2DP_SourceCodecIndex(codec_info_sbc_sink_capability),
            BTAV_A2DP_CODEC_INDEX_SOURCE_SBC);
  EXPECT_EQ(A2DP_SourceCodecIndex(codec_info_aac), BTAV_A2DP_CODEC_INDEX_SOURCE_AAC);
  EXPECT_EQ(A2DP_SourceCodecIndex(codec_info_aac_capability), BTAV_A2DP_CODEC_INDEX_SOURCE_AAC);
  EXPECT_EQ(A2DP_SourceCodecIndex(codec_info_aac_sink_capability),
            BTAV_A2DP_CODEC_INDEX_SOURCE_AAC);
  ASSERT_EQ(A2DP_SourceCodecIndex(codec_info_opus), BTAV_A2DP_CODEC_INDEX_SOURCE_OPUS);
  ASSERT_EQ(A2DP_SourceCodecIndex(codec_info_opus_capability), BTAV_A2DP_CODEC_INDEX_SOURCE_OPUS);
  ASSERT_EQ(A2DP_SourceCodecIndex(codec_info_opus_sink_capability),
            BTAV_A2DP_CODEC_INDEX_SOURCE_OPUS);
  EXPECT_EQ(A2DP_SourceCodecIndex(codec_info_non_a2dp), BTAV_A2DP_CODEC_INDEX_MAX);
}

TEST_F(StackA2dpTest, test_a2dp_sink_codec_index) {
  // Explicit tests for known Sink codecs
  EXPECT_EQ(A2DP_SinkCodecIndex(codec_info_sbc), BTAV_A2DP_CODEC_INDEX_SINK_SBC);
  EXPECT_EQ(A2DP_SinkCodecIndex(codec_info_sbc_capability), BTAV_A2DP_CODEC_INDEX_SINK_SBC);
  EXPECT_EQ(A2DP_SinkCodecIndex(codec_info_sbc_sink_capability), BTAV_A2DP_CODEC_INDEX_SINK_SBC);
  EXPECT_EQ(A2DP_SinkCodecIndex(codec_info_aac), BTAV_A2DP_CODEC_INDEX_SINK_AAC);
  EXPECT_EQ(A2DP_SinkCodecIndex(codec_info_aac_capability), BTAV_A2DP_CODEC_INDEX_SINK_AAC);
  EXPECT_EQ(A2DP_SinkCodecIndex(codec_info_aac_sink_capability), BTAV_A2DP_CODEC_INDEX_SINK_AAC);
  ASSERT_EQ(A2DP_VendorSinkCodecIndex(codec_info_opus), BTAV_A2DP_CODEC_INDEX_SINK_OPUS);
  ASSERT_EQ(A2DP_VendorSinkCodecIndex(codec_info_opus_capability), BTAV_A2DP_CODEC_INDEX_SINK_OPUS);
  ASSERT_EQ(A2DP_VendorSinkCodecIndex(codec_info_opus_sink_capability),
            BTAV_A2DP_CODEC_INDEX_SINK_OPUS);
  EXPECT_EQ(A2DP_SinkCodecIndex(codec_info_non_a2dp), BTAV_A2DP_CODEC_INDEX_MAX);
}

TEST_F(StackA2dpTest, test_a2dp_codec_index_str) {
  // Explicit tests for known codecs
  EXPECT_EQ(A2DP_CodecIndexStr(BTAV_A2DP_CODEC_INDEX_SOURCE_SBC), "SBC");
  EXPECT_EQ(A2DP_CodecIndexStr(BTAV_A2DP_CODEC_INDEX_SINK_SBC), "SBC SINK");
  EXPECT_EQ(A2DP_CodecIndexStr(BTAV_A2DP_CODEC_INDEX_SOURCE_AAC), "AAC");
  EXPECT_EQ(A2DP_CodecIndexStr(BTAV_A2DP_CODEC_INDEX_SOURCE_OPUS), "Opus");
  EXPECT_EQ(A2DP_CodecIndexStr(BTAV_A2DP_CODEC_INDEX_SINK_OPUS), "Opus SINK");
  EXPECT_EQ(A2DP_CodecIndexStr(BTAV_A2DP_CODEC_INDEX_SOURCE_AAC_ELD), "AAC-ELD");
  EXPECT_EQ(A2DP_CodecIndexStr(BTAV_A2DP_CODEC_INDEX_SOURCE_APTX_ADAPTIVE), "aptX Adaptive");
  EXPECT_EQ(A2DP_CodecIndexStr(BTAV_A2DP_CODEC_INDEX_SOURCE_SSC), "SSC");

  // Test that the unknown codec string has not changed
  EXPECT_EQ(A2DP_CodecIndexStr(BTAV_A2DP_CODEC_INDEX_MAX), "UNKNOWN CODEC INDEX");

  // Test that each codec has a known string
  for (int i = BTAV_A2DP_CODEC_INDEX_MIN; i < BTAV_A2DP_CODEC_INDEX_MAX; i++) {
    if ((i >= BTAV_A2DP_CODEC_INDEX_SOURCE_EXT_MIN && i < BTAV_A2DP_CODEC_INDEX_SOURCE_EXT_MAX) ||
        (i >= BTAV_A2DP_CODEC_INDEX_SINK_EXT_MIN && i < BTAV_A2DP_CODEC_INDEX_SINK_EXT_MAX)) {
      continue;
    }
    btav_a2dp_codec_index_t codec_index = static_cast<btav_a2dp_codec_index_t>(i);
    EXPECT_NE(A2DP_CodecIndexStr(codec_index), "UNKNOWN CODEC INDEX");
  }
}

TEST_F(StackA2dpTest, test_a2dp_init_codec_config) {
  AvdtpSepConfig avdt_cfg;

  //
  // Test for SBC Source
  //
  memset(&avdt_cfg, 0, sizeof(avdt_cfg));
  EXPECT_TRUE(A2DP_InitCodecConfig(BTAV_A2DP_CODEC_INDEX_SOURCE_SBC, &avdt_cfg));
  // Compare the result codec with the local test codec info
  for (size_t i = 0; i < codec_info_sbc_capability[0] + 1; i++) {
    EXPECT_EQ(avdt_cfg.codec_info[i], codec_info_sbc_capability[i]);
  }

  //
  // Test for SBC Sink
  //
  memset(&avdt_cfg, 0, sizeof(avdt_cfg));
  EXPECT_TRUE(A2DP_InitCodecConfig(BTAV_A2DP_CODEC_INDEX_SINK_SBC, &avdt_cfg));
  // Compare the result codec with the local test codec info
  for (size_t i = 0; i < codec_info_sbc_sink_capability[0] + 1; i++) {
    EXPECT_EQ(avdt_cfg.codec_info[i], codec_info_sbc_sink_capability[i]);
  }

  //
  // Test for AAC Source
  //
  memset(&avdt_cfg, 0, sizeof(avdt_cfg));
  ASSERT_TRUE(A2DP_InitCodecConfig(BTAV_A2DP_CODEC_INDEX_SOURCE_AAC, &avdt_cfg));
  // Check the vbr mode status.
  bool aac_vbr_mode_enabled = avdt_cfg.codec_info[6] & A2DP_AAC_VARIABLE_BIT_RATE_MASK;
  // Compare the result codec with the local test codec info
  if (aac_vbr_mode_enabled) {
    for (size_t i = 0; i < codec_info_aac_vbr_capability[0] + 1; i++) {
      ASSERT_EQ(avdt_cfg.codec_info[i], codec_info_aac_vbr_capability[i]);
    }
  } else {
    for (size_t i = 0; i < codec_info_aac_capability[0] + 1; i++) {
      ASSERT_EQ(avdt_cfg.codec_info[i], codec_info_aac_capability[i]);
    }
  }
}

TEST_F(A2dpCodecConfigTest, createCodec) {
  for (int i = BTAV_A2DP_CODEC_INDEX_MIN; i < BTAV_A2DP_CODEC_INDEX_MAX; i++) {
    btav_a2dp_codec_index_t codec_index = static_cast<btav_a2dp_codec_index_t>(i);

    // Ignore codecs that are not supported on the device
    if (!has_codec_support(codec_index)) {
      continue;
    }

    A2dpCodecConfig* codec_config = A2dpCodecConfig::createCodec(codec_index);
    EXPECT_NE(codec_config, nullptr);
    EXPECT_EQ(codec_config->codecIndex(), codec_index);
    EXPECT_FALSE(codec_config->name().empty());
    EXPECT_NE(codec_config->codecPriority(), BTAV_A2DP_CODEC_PRIORITY_DISABLED);
    EXPECT_NE(codec_config->codecPriority(), BTAV_A2DP_CODEC_PRIORITY_DEFAULT);
    delete codec_config;
  }
}

TEST_F(A2dpCodecConfigTest, setCodecConfig) {
  uint8_t codec_info_result[AVDT_CODEC_SIZE];
  btav_a2dp_codec_index_t peer_codec_index;
  A2dpCodecs* a2dp_codecs = new A2dpCodecs(std::vector<btav_a2dp_codec_config_t>());
  A2dpCodecConfig* codec_config;

  EXPECT_TRUE(a2dp_codecs->init());

  // Create the codec capability - SBC
  memset(codec_info_result, 0, sizeof(codec_info_result));
  peer_codec_index = A2DP_SourceCodecIndex(codec_info_sbc_sink_capability);
  EXPECT_NE(peer_codec_index, BTAV_A2DP_CODEC_INDEX_MAX);
  codec_config = a2dp_codecs->findSourceCodecConfig(codec_info_sbc_sink_capability);
  EXPECT_NE(codec_config, nullptr);
  EXPECT_TRUE(a2dp_codecs->setCodecConfig(codec_info_sbc_sink_capability, true /* is_capability */,
                                          codec_info_result, true /* select_current_codec */));
  EXPECT_EQ(a2dp_codecs->getCurrentCodecConfig(), codec_config);
  // Compare the result codec with the local test codec info
  for (size_t i = 0; i < codec_info_sbc[0] + 1; i++) {
    EXPECT_EQ(codec_info_result[i], codec_info_sbc[i]);
  }
  EXPECT_EQ(codec_config->getAudioBitsPerSample(), 16);

  // Create the codec config - SBC
  memset(codec_info_result, 0, sizeof(codec_info_result));
  peer_codec_index = A2DP_SourceCodecIndex(codec_info_sbc);
  EXPECT_NE(peer_codec_index, BTAV_A2DP_CODEC_INDEX_MAX);
  codec_config = a2dp_codecs->findSourceCodecConfig(codec_info_sbc);
  EXPECT_NE(codec_config, nullptr);
  EXPECT_TRUE(a2dp_codecs->setCodecConfig(codec_info_sbc, false /* is_capability */,
                                          codec_info_result, true /* select_current_codec */));
  EXPECT_EQ(a2dp_codecs->getCurrentCodecConfig(), codec_config);
  // Compare the result codec with the local test codec info
  for (size_t i = 0; i < codec_info_sbc[0] + 1; i++) {
    EXPECT_EQ(codec_info_result[i], codec_info_sbc[i]);
  }
  EXPECT_FALSE(codec_config->useRtpHeaderMarkerBit());

  // Create the codec config - AAC
  memset(codec_info_result, 0, sizeof(codec_info_result));
  peer_codec_index = A2DP_SourceCodecIndex(codec_info_aac);
  EXPECT_NE(peer_codec_index, BTAV_A2DP_CODEC_INDEX_MAX);
  codec_config = a2dp_codecs->findSourceCodecConfig(codec_info_aac);
  EXPECT_NE(codec_config, nullptr);
  EXPECT_TRUE(a2dp_codecs->setCodecConfig(codec_info_aac, false /* is_capability */,
                                          codec_info_result, true /* select_current_codec */));
  EXPECT_EQ(a2dp_codecs->getCurrentCodecConfig(), codec_config);
  // Compare the result codec with the local test codec info
  for (size_t i = 0; i < codec_info_aac[0] + 1; i++) {
    EXPECT_EQ(codec_info_result[i], codec_info_aac[i]);
  }
  EXPECT_TRUE(codec_config->useRtpHeaderMarkerBit());

  // Create the codec capability - SBC Sink
  memset(codec_info_result, 0, sizeof(codec_info_result));
  peer_codec_index = A2DP_SinkCodecIndex(codec_info_sbc_capability);
  EXPECT_NE(peer_codec_index, BTAV_A2DP_CODEC_INDEX_MAX);
  codec_config = a2dp_codecs->findSinkCodecConfig(codec_info_sbc_capability);
  EXPECT_NE(codec_config, nullptr);
  EXPECT_TRUE(a2dp_codecs->setSinkCodecConfig(codec_info_sbc_capability, true /* is_capability */,
                                              codec_info_result, true /* select_current_codec */));
  EXPECT_EQ(a2dp_codecs->getCurrentCodecConfig(), codec_config);
  // Compare the result codec with the local test codec info
  for (size_t i = 0; i < codec_info_sbc[0] + 1; i++) {
    EXPECT_EQ(codec_info_result[i], codec_info_sbc[i]);
  }
  EXPECT_EQ(codec_config->getAudioBitsPerSample(), 16);

  // Create the codec capability - AAC Sink
  memset(codec_info_result, 0, sizeof(codec_info_result));
  peer_codec_index = A2DP_SinkCodecIndex(codec_info_aac_capability);
  EXPECT_NE(peer_codec_index, BTAV_A2DP_CODEC_INDEX_MAX);
  codec_config = a2dp_codecs->findSinkCodecConfig(codec_info_aac_capability);
  EXPECT_NE(codec_config, nullptr);
  EXPECT_TRUE(a2dp_codecs->setSinkCodecConfig(codec_info_aac_capability, true /* is_capability */,
                                              codec_info_result, true /* select_current_codec */));
  EXPECT_EQ(a2dp_codecs->getCurrentCodecConfig(), codec_config);
  // Compare the result codec with the local test codec info
  for (size_t i = 0; i < codec_info_aac[0] + 1; i++) {
    EXPECT_EQ(codec_info_result[i], codec_info_aac[i]);
  }
  EXPECT_EQ(codec_config->getAudioBitsPerSample(), 16);

  // Create the codec config - SBC Sink
  memset(codec_info_result, 0, sizeof(codec_info_result));
  peer_codec_index = A2DP_SinkCodecIndex(codec_info_sbc);
  EXPECT_NE(peer_codec_index, BTAV_A2DP_CODEC_INDEX_MAX);
  codec_config = a2dp_codecs->findSinkCodecConfig(codec_info_sbc);
  EXPECT_NE(codec_config, nullptr);
  EXPECT_TRUE(a2dp_codecs->setSinkCodecConfig(codec_info_sbc, false /* is_capability */,
                                              codec_info_result, true /* select_current_codec */));
  EXPECT_EQ(a2dp_codecs->getCurrentCodecConfig(), codec_config);
  // Compare the result codec with the local test codec info
  for (size_t i = 0; i < codec_info_sbc[0] + 1; i++) {
    EXPECT_EQ(codec_info_result[i], codec_info_sbc[i]);
  }
  EXPECT_EQ(codec_config->getAudioBitsPerSample(), 16);

  // Create the codec config - AAC Sink
  memset(codec_info_result, 0, sizeof(codec_info_result));
  peer_codec_index = A2DP_SinkCodecIndex(codec_info_aac);
  EXPECT_NE(peer_codec_index, BTAV_A2DP_CODEC_INDEX_MAX);
  codec_config = a2dp_codecs->findSinkCodecConfig(codec_info_aac);
  EXPECT_NE(codec_config, nullptr);
  EXPECT_TRUE(a2dp_codecs->setSinkCodecConfig(codec_info_aac, false /* is_capability */,
                                              codec_info_result, true /* select_current_codec */));
  EXPECT_EQ(a2dp_codecs->getCurrentCodecConfig(), codec_config);
  // Compare the result codec with the local test codec info
  for (size_t i = 0; i < codec_info_aac[0] + 1; i++) {
    EXPECT_EQ(codec_info_result[i], codec_info_aac[i]);
  }
  EXPECT_EQ(codec_config->getAudioBitsPerSample(), 16);

  // Test invalid codec info
  uint8_t codec_info_sbc_test1[AVDT_CODEC_SIZE];
  memset(codec_info_result, 0, sizeof(codec_info_result));
  memset(codec_info_sbc_test1, 0, sizeof(codec_info_sbc_test1));
  EXPECT_FALSE(a2dp_codecs->setCodecConfig(codec_info_sbc_test1, true /* is_capability */,
                                           codec_info_result, true /* select_current_codec */));

  AvdtpSepConfig avdt_cfg;
  memset(&avdt_cfg, 0, sizeof(avdt_cfg));
  ASSERT_TRUE(A2DP_InitCodecConfig(BTAV_A2DP_CODEC_INDEX_SOURCE_AAC, &avdt_cfg));
  bool aac_vbr_mode_enabled = avdt_cfg.codec_info[6] & A2DP_AAC_VARIABLE_BIT_RATE_MASK;

  // Create the codec capability - AAC
  memset(codec_info_result, 0, sizeof(codec_info_result));
  peer_codec_index = A2DP_SourceCodecIndex(codec_info_aac_sink_capability);
  ASSERT_NE(peer_codec_index, BTAV_A2DP_CODEC_INDEX_MAX);
  codec_config = a2dp_codecs->findSourceCodecConfig(codec_info_aac_sink_capability);
  ASSERT_NE(codec_config, nullptr);
  ASSERT_TRUE(a2dp_codecs->setCodecConfig(codec_info_aac_sink_capability, true /* is_capability */,
                                          codec_info_result, true /* select_current_codec */));
  ASSERT_EQ(a2dp_codecs->getCurrentCodecConfig(), codec_config);
  // Compare the result codec with the local test codec info
  if (aac_vbr_mode_enabled) {
    for (size_t i = 0; i < codec_info_aac_vbr[0] + 1; i++) {
      ASSERT_EQ(codec_info_result[i], codec_info_aac_vbr[i]);
    }
  } else {
    for (size_t i = 0; i < codec_info_aac[0] + 1; i++) {
      ASSERT_EQ(codec_info_result[i], codec_info_aac[i]);
    }
  }
  ASSERT_EQ(codec_config->getAudioBitsPerSample(), 16);

  // Create the codec config - AAC with vbr
  memset(codec_info_result, 0, sizeof(codec_info_result));
  peer_codec_index = A2DP_SourceCodecIndex(codec_info_aac_vbr);
  ASSERT_NE(peer_codec_index, BTAV_A2DP_CODEC_INDEX_MAX);
  codec_config = a2dp_codecs->findSourceCodecConfig(codec_info_aac_vbr);
  ASSERT_NE(codec_config, nullptr);
  if (aac_vbr_mode_enabled) {
    ASSERT_TRUE(a2dp_codecs->setCodecConfig(codec_info_aac_vbr, false /* is_capability */,
                                            codec_info_result, true /* select_current_codec */));
    ASSERT_EQ(a2dp_codecs->getCurrentCodecConfig(), codec_config);

    // Compare the result codec with the local test codec info
    for (size_t i = 0; i < codec_info_aac[0] + 1; i++) {
      ASSERT_EQ(codec_info_result[i], codec_info_aac_vbr[i]);
    }
  } else {
    ASSERT_FALSE(a2dp_codecs->setCodecConfig(codec_info_aac_vbr, false /* is_capability */,
                                             codec_info_result, true /* select_current_codec */));
  }
  ASSERT_TRUE(codec_config->useRtpHeaderMarkerBit());

  delete a2dp_codecs;
}

TEST_F(A2dpCodecConfigTest, init) {
  std::vector<btav_a2dp_codec_config_t> default_priorities;
  A2dpCodecs codecs(default_priorities);

  EXPECT_TRUE(codecs.init());

  const std::list<A2dpCodecConfig*> orderedSourceCodecs = codecs.orderedSourceCodecs();
  EXPECT_FALSE(orderedSourceCodecs.empty());

  const std::list<A2dpCodecConfig*> orderedSinkCodecs = codecs.orderedSinkCodecs();
  EXPECT_FALSE(orderedSinkCodecs.empty());
}

namespace {

// Captured sink capability: mono and stereo, VBR flag, 256000 bps ceiling.
constexpr std::array<uint8_t, AVDT_CODEC_SIZE> kAacEldSinkCapability = {
        0x10, 0x00, 0xff, 0x4c, 0x00, 0x00, 0x00, 0x01, 0x80,
        0x00, 0x80, 0x00, 0x8c, 0x00, 0x83, 0xe8, 0x00};

// Baseline configuration: stereo CBR at 192000 bps.
constexpr std::array<uint8_t, AVDT_CODEC_SIZE> kAacEldConfiguration = {
        0x10, 0x00, 0xff, 0x4c, 0x00, 0x00, 0x00, 0x01, 0x80,
        0x00, 0x80, 0x00, 0x84, 0x00, 0x02, 0xee, 0x00};

}  // namespace

TEST_F(A2dpCodecConfigTest, aac_eld_configuration) {
  constexpr auto kIndex = BTAV_A2DP_CODEC_INDEX_SOURCE_AAC_ELD;
  A2dpCodecs codecs(std::vector<btav_a2dp_codec_config_t>{});
  ASSERT_TRUE(codecs.init());

  AvdtpSepConfig sep{};
  std::memset(sep.codec_info, 0xff, sizeof(sep.codec_info));
  ASSERT_TRUE(A2DP_InitCodecConfig(kIndex, &sep));
  auto vbr_configuration = kAacEldSinkCapability;
  vbr_configuration[12] = 0x84;  // Stereo only.
  EXPECT_EQ(std::memcmp(sep.codec_info, vbr_configuration.data(), sizeof(sep.codec_info)), 0);
  EXPECT_TRUE(A2DP_IsSourceCodecValid(sep.codec_info));
  EXPECT_TRUE(A2DP_IsPeerSinkCodecValid(kAacEldSinkCapability.data()));
  EXPECT_FALSE(A2DP_IsPeerSourceCodecValid(kAacEldSinkCapability.data()));
  ASSERT_EQ(A2DP_SourceCodecIndex(kAacEldSinkCapability.data()), kIndex);
  EXPECT_STREQ(A2DP_CodecName(sep.codec_info), "AAC-ELD");
  EXPECT_TRUE(A2DP_CodecTypeEquals(sep.codec_info, kAacEldSinkCapability.data()));
  EXPECT_FALSE(A2DP_CodecEquals(sep.codec_info, kAacEldSinkCapability.data()));

  auto* codec = codecs.findSourceCodecConfig(kAacEldSinkCapability.data());
  ASSERT_NE(codec, nullptr);
  EXPECT_EQ(static_cast<uint64_t>(codec->codecId()), 0x8001004cffULL);
  ASSERT_TRUE(codecs.setPeerSinkCodecCapabilities(kAacEldSinkCapability.data()));
  const auto selectable = codec->getCodecSelectableCapability();
  EXPECT_EQ(selectable.sample_rate, BTAV_A2DP_CODEC_SAMPLE_RATE_48000);
  EXPECT_EQ(selectable.bits_per_sample, BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16);
  EXPECT_EQ(selectable.channel_mode, BTAV_A2DP_CODEC_CHANNEL_MODE_STEREO);

  std::array<uint8_t, AVDT_CODEC_SIZE> result;
  result.fill(0xff);
  ASSERT_TRUE(codecs.setCodecConfig(kAacEldSinkCapability.data(), true, result.data(), true));
  ASSERT_TRUE(A2DP_VendorAdjustCodecAacEld(result.data()));
  EXPECT_EQ(result, vbr_configuration);
  EXPECT_EQ(codec->getTrackBitRate(), 256000);
  EXPECT_EQ(A2DP_GetTrackSampleRate(result.data()), 48000);
  EXPECT_EQ(A2DP_GetTrackBitsPerSample(result.data()), 16);
  EXPECT_EQ(A2DP_GetTrackChannelCount(result.data()), 2);
  EXPECT_NE(A2DP_GetEncoderInterface(result.data()), nullptr);
  EXPECT_TRUE(A2DP_UsesRtpHeader(false, result.data()));
  EXPECT_FALSE(codec->useRtpHeaderMarkerBit());

  const uint32_t scratch_timestamp = 1440;
  uint8_t scratch[sizeof(scratch_timestamp)];
  std::memcpy(scratch, &scratch_timestamp, sizeof(scratch_timestamp));
  uint32_t timestamp = 0;
  ASSERT_TRUE(A2DP_GetPacketTimestamp(result.data(), scratch, &timestamp));
  EXPECT_EQ(timestamp, scratch_timestamp);
  BT_HDR packet{};
  packet.offset = 16;
  packet.len = 244;
  EXPECT_TRUE(A2DP_BuildCodecHeader(result.data(), &packet, 1));
  EXPECT_EQ(packet.offset, 16);
  EXPECT_EQ(packet.len, 244);

  auto cbr_capability = kAacEldSinkCapability;
  cbr_capability[14] &= 0x7f;
  ASSERT_TRUE(codecs.setCodecConfig(cbr_capability.data(), true, result.data(), true));
  EXPECT_EQ(result, kAacEldConfiguration);
  EXPECT_EQ(codec->getTrackBitRate(), 192000);

  auto limited_capability = kAacEldSinkCapability;
  limited_capability[14] = 0x81;
  limited_capability[15] = 0xf4;  // 128000 bps.
  ASSERT_TRUE(codecs.setCodecConfig(limited_capability.data(), true, result.data(), true));
  auto limited_configuration = vbr_configuration;
  limited_configuration[14] = 0x81;
  limited_configuration[15] = 0xf4;
  EXPECT_EQ(result, limited_configuration);
  EXPECT_EQ(codec->getTrackBitRate(), 128000);

  // A supported peer configuration keeps its chosen bitrate and ignores stack padding.
  limited_configuration[15] = 0x77;  // 96000 bps.
  auto padded_peer_configuration = limited_configuration;
  padded_peer_configuration.back() = 0xff;
  ASSERT_TRUE(codecs.setCodecConfig(padded_peer_configuration.data(), false, result.data(), true));
  EXPECT_TRUE(A2DP_CodecEquals(padded_peer_configuration.data(), result.data()));
  EXPECT_FALSE(A2DP_CodecEquals(kAacEldConfiguration.data(), result.data()));
  EXPECT_EQ(result, limited_configuration);
  EXPECT_EQ(codec->getTrackBitRate(), 96000);
}

TEST_F(A2dpCodecConfigTest, aac_eld_selects_48khz_from_multiple_frequencies) {
  A2dpCodecConfigAacEldSource codec(BTAV_A2DP_CODEC_PRIORITY_DEFAULT);
  auto capability = kAacEldSinkCapability;
  capability[11] = 0x01;  // A second sample rate in addition to 48 kHz.
  std::array<uint8_t, AVDT_CODEC_SIZE> result{};
  EXPECT_TRUE(codec.setPeerCodecCapabilities(capability.data()));
  ASSERT_EQ(codec.setCodecConfig(capability.data(), true, result.data()), A2DP_SUCCESS);
  EXPECT_EQ(result[11], 0x00);
  EXPECT_EQ(result[12], 0x84);  // 48 kHz stereo.

  result[11] = capability[11];
  std::array<uint8_t, AVDT_CODEC_SIZE> unused{};
  EXPECT_NE(codec.setCodecConfig(result.data(), false, unused.data()), A2DP_SUCCESS);
}

TEST_F(A2dpCodecConfigTest, aac_eld_rejects_unsupported_peer_info) {
  A2dpCodecConfigAacEldSource codec(BTAV_A2DP_CODEC_PRIORITY_DEFAULT);
  std::array<uint8_t, AVDT_CODEC_SIZE> result{};
  ASSERT_EQ(codec.setCodecConfig(kAacEldConfiguration.data(), false, result.data()), A2DP_SUCCESS);

  constexpr struct {
    size_t offset;
    uint8_t invalid_value;
  } kInvalidCapabilities[] = {
          {0, 0x0f}, {0, 0x11},  // Length must be 17 octets including LOSC.
          {1, 0x01}, {2, 0x02},  // Media type and codec type.
          {3, 0x4d}, {8, 0x00},  // Vendor and codec IDs.
          {10, 0x00}, {12, 0x4c}, {12, 0x88}, {12, 0x8d},  // Object, rate and channels.
          {13, 0x01},  // Reserved octet.
  };
  for (const auto& mutation : kInvalidCapabilities) {
    auto capability = kAacEldSinkCapability;
    capability[mutation.offset] = mutation.invalid_value;
    EXPECT_FALSE(codec.setPeerCodecCapabilities(capability.data())) << mutation.offset;
    EXPECT_NE(codec.setCodecConfig(capability.data(), true, result.data()), A2DP_SUCCESS)
            << mutation.offset;
  }
  auto unsupported = kAacEldSinkCapability;
  unsupported[14] = 0x80;
  unsupported[15] = 0x00;
  EXPECT_NE(codec.setCodecConfig(unsupported.data(), true, result.data()), A2DP_SUCCESS);

  unsupported = kAacEldConfiguration;
  unsupported[12] = 0x8c;
  EXPECT_NE(codec.setCodecConfig(unsupported.data(), false, result.data()), A2DP_SUCCESS);
  unsupported = kAacEldConfiguration;
  unsupported[14] = 0x84;  // VBR peak above 256000 bps.
  EXPECT_NE(codec.setCodecConfig(unsupported.data(), false, result.data()), A2DP_SUCCESS);
  unsupported[14] = 0x03;  // CBR above 192000 bps.
  EXPECT_NE(codec.setCodecConfig(unsupported.data(), false, result.data()), A2DP_SUCCESS);
  EXPECT_EQ(result, kAacEldConfiguration);
  EXPECT_EQ(codec.getTrackBitRate(), 192000);

  auto low = kAacEldConfiguration;
  low[14] = 0;
  low[15] = 29599 >> 8;
  low[16] = static_cast<uint8_t>(29599);
  EXPECT_NE(codec.setCodecConfig(low.data(), false, result.data()), A2DP_SUCCESS);
  low[16] = static_cast<uint8_t>(29600);
  EXPECT_EQ(codec.setCodecConfig(low.data(), false, result.data()), A2DP_SUCCESS);
  EXPECT_EQ(codec.getTrackBitRate(), 29600);

  low[14] = 0x80;
  EXPECT_NE(codec.setCodecConfig(low.data(), false, result.data()), A2DP_SUCCESS);
  low[15] = 40000 >> 8;
  low[16] = static_cast<uint8_t>(40000);
  EXPECT_EQ(codec.setCodecConfig(low.data(), false, result.data()), A2DP_SUCCESS);
  EXPECT_EQ(codec.getTrackBitRate(), 40000);
}

TEST_F(A2dpCodecConfigTest, aac_eld_priority) {
  A2dpCodecs codecs(std::vector<btav_a2dp_codec_config_t>{});
  ASSERT_TRUE(codecs.init());
  auto ordered = codecs.orderedSourceCodecs();
  ASSERT_FALSE(ordered.empty());
  const auto* eld = codecs.findSourceCodecConfig(kAacEldSinkCapability.data());
  const auto* aac = codecs.findSourceCodecConfig(codec_info_aac_sink_capability);
  ASSERT_NE(eld, nullptr);
  ASSERT_NE(aac, nullptr);
  EXPECT_EQ(eld->codecPriority(), static_cast<btav_a2dp_codec_priority_t>(10001));
  EXPECT_EQ(ordered.front(), eld);
  EXPECT_GT(eld->codecPriority(), aac->codecPriority());

  A2dpCodecConfigAacEldSource preferred(BTAV_A2DP_CODEC_PRIORITY_HIGHEST);
  EXPECT_EQ(preferred.codecPriority(), BTAV_A2DP_CODEC_PRIORITY_HIGHEST);
  A2dpCodecConfigAacEldSource disabled(BTAV_A2DP_CODEC_PRIORITY_DISABLED);
  EXPECT_EQ(disabled.codecPriority(), BTAV_A2DP_CODEC_PRIORITY_DISABLED);
}

TEST_F(A2dpCodecConfigTest, aptx_adaptive_local_capability) {
  const uint8_t expected[AVDT_CODEC_SIZE] = {
          0x2a, 0x00, 0xff, 0xd7, 0x00, 0x00, 0x00, 0xad, 0x00, 0xb0, 0x3e,
          0x50, 0x64, 0x64, 0x64, 0xff, 0xff, 0x00, 0x01, 0x03, 0x00, 0x00,
          0x0f, 0x02, 0x03, 0x03, 0x03, 0x00, 0xaa};

  // The constructor fills the file-static capability, so create the codec first.
  A2dpCodecConfig* codec_config =
          A2dpCodecConfig::createCodec(BTAV_A2DP_CODEC_INDEX_SOURCE_APTX_ADAPTIVE);
  ASSERT_NE(codec_config, nullptr);

  AvdtpSepConfig avdt_cfg;
  memset(&avdt_cfg, 0, sizeof(avdt_cfg));
  ASSERT_TRUE(A2DP_InitCodecConfig(BTAV_A2DP_CODEC_INDEX_SOURCE_APTX_ADAPTIVE, &avdt_cfg));
  for (size_t i = 0; i < 43; i++) {
    EXPECT_EQ(avdt_cfg.codec_info[i], expected[i]) << "byte " << i;
  }
  delete codec_config;
}

TEST_F(A2dpCodecConfigTest, aptx_adaptive_set_codec_config) {
  const uint8_t sink_capability[AVDT_CODEC_SIZE] = {
          0x2a, 0x00, 0xff, 0xd7, 0x00, 0x00, 0x00, 0xad, 0x00, 0xb0, 0x02,
          0x50, 0x64, 0x64, 0x64, 0xff, 0xff, 0x00, 0x01, 0x03, 0x00, 0x00,
          0x0f, 0x02, 0x03, 0x03, 0x03, 0x00, 0xaa};
  uint8_t codec_info_result[AVDT_CODEC_SIZE];
  memset(codec_info_result, 0, sizeof(codec_info_result));

  // A2dpCodecs::init() only creates this codec when the audio HAL reports an
  // offload path, which this test binary does not provide, so use the codec
  // object directly.
  A2dpCodecConfigAptxAdaptive codec_config(BTAV_A2DP_CODEC_PRIORITY_DEFAULT);

  ASSERT_EQ(A2DP_SourceCodecIndex(sink_capability), BTAV_A2DP_CODEC_INDEX_SOURCE_APTX_ADAPTIVE);
  ASSERT_EQ(codec_config.setCodecConfig(sink_capability, true /* is_capability */,
                                        codec_info_result),
            A2DP_SUCCESS);
  EXPECT_EQ(codec_info_result[9], 0x10);
  EXPECT_EQ(codec_info_result[10], 0x02);
  EXPECT_EQ(codec_info_result[27], 0x00);
  EXPECT_EQ(codec_info_result[28], 0xaa);
  EXPECT_EQ(A2DP_GetTrackSampleRate(codec_info_result), 48000);
  EXPECT_EQ(A2DP_SourceCodecIndex(codec_info_result), BTAV_A2DP_CODEC_INDEX_SOURCE_APTX_ADAPTIVE);
}

namespace {

constexpr char kAptxAdaptiveR2_2Property[] =
        "persist.vendor.qcom.bluetooth.aptxadaptiver2_2_support";

// Sink with 44.1 and 48 kHz whose features byte has the R2.2 decoder bit.
constexpr uint8_t kAptxAdaptiveR2_2Sink[AVDT_CODEC_SIZE] = {
        0x2a, 0x00, 0xff, 0xd7, 0x00, 0x00, 0x00, 0xad, 0x00, 0x51, 0x0a,
        0x37, 0x6a, 0xc8, 0x7d, 0x64, 0x7d, 0x00, 0x01, 0x87, 0x00, 0x00,
        0x0f, 0x02, 0x03, 0x03, 0x03, 0x00, 0xaa};

class AptxAdaptiveWithUserConfig : public A2dpCodecConfigAptxAdaptive {
public:
  AptxAdaptiveWithUserConfig() : A2dpCodecConfigAptxAdaptive(BTAV_A2DP_CODEC_PRIORITY_DEFAULT) {}

  tA2DP_STATUS Negotiate(const uint8_t* sink_capability, btav_a2dp_codec_sample_rate_t sample_rate,
                         uint8_t* p_result) {
    memset(p_result, 0, AVDT_CODEC_SIZE);
    codec_user_config_.sample_rate = sample_rate;
    return setCodecConfig(sink_capability, true /* is_capability */, p_result);
  }

  btav_a2dp_codec_sample_rate_t SelectableSampleRates(const uint8_t* sink_capability) {
    codec_selectable_capability_.sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_NONE;
    EXPECT_TRUE(setPeerCodecCapabilities(sink_capability));
    return codec_selectable_capability_.sample_rate;
  }
};

class AptxAdaptiveR2_2Test : public A2dpCodecConfigTest {
protected:
  void SetUp() override {
    A2dpCodecConfigTest::SetUp();
    ASSERT_TRUE(bluetooth::os::SetSystemProperty(kAptxAdaptiveR2_2Property, "true"));
  }
  void TearDown() override {
    bluetooth::os::SetSystemProperty(kAptxAdaptiveR2_2Property, "false");
    A2dpCodecConfigTest::TearDown();
  }
  uint8_t result_[AVDT_CODEC_SIZE];
};

}  // namespace

TEST_F(A2dpCodecConfigTest, aptx_adaptive_r2_2_sink_with_r2_2_off) {
  uint8_t result[AVDT_CODEC_SIZE];
  ASSERT_TRUE(bluetooth::os::SetSystemProperty(kAptxAdaptiveR2_2Property, "false"));
  AptxAdaptiveWithUserConfig codec_config;
  ASSERT_EQ(codec_config.Negotiate(kAptxAdaptiveR2_2Sink, BTAV_A2DP_CODEC_SAMPLE_RATE_NONE, result),
            A2DP_SUCCESS);
  EXPECT_EQ(A2DP_GetTrackSampleRate(result), 48000);
  EXPECT_EQ(result[19], 0x83);
  EXPECT_EQ(codec_config.SelectableSampleRates(kAptxAdaptiveR2_2Sink),
            BTAV_A2DP_CODEC_SAMPLE_RATE_48000);
}

TEST_F(AptxAdaptiveR2_2Test, prefers_44100) {
  AptxAdaptiveWithUserConfig codec_config;
  ASSERT_EQ(codec_config.Negotiate(kAptxAdaptiveR2_2Sink, BTAV_A2DP_CODEC_SAMPLE_RATE_NONE,
                                   result_),
            A2DP_SUCCESS);
  EXPECT_EQ(A2DP_GetTrackSampleRate(result_), 44100);
  EXPECT_EQ(result_[18], 0x01);
  EXPECT_EQ(result_[19], 0x97);
  EXPECT_EQ(codec_config.SelectableSampleRates(kAptxAdaptiveR2_2Sink),
            BTAV_A2DP_CODEC_SAMPLE_RATE_44100 | BTAV_A2DP_CODEC_SAMPLE_RATE_48000);
}

TEST_F(AptxAdaptiveR2_2Test, keeps_user_sample_rate) {
  AptxAdaptiveWithUserConfig codec_config;
  ASSERT_EQ(codec_config.Negotiate(kAptxAdaptiveR2_2Sink, BTAV_A2DP_CODEC_SAMPLE_RATE_48000,
                                   result_),
            A2DP_SUCCESS);
  EXPECT_EQ(A2DP_GetTrackSampleRate(result_), 48000);
}

TEST_F(AptxAdaptiveR2_2Test, older_sinks_do_not_use_44100) {
  uint8_t r2_1_sink[AVDT_CODEC_SIZE];
  memcpy(r2_1_sink, kAptxAdaptiveR2_2Sink, sizeof(r2_1_sink));
  r2_1_sink[19] = 0x03;
  uint8_t r1_sink[AVDT_CODEC_SIZE];
  memcpy(r1_sink, kAptxAdaptiveR2_2Sink, sizeof(r1_sink));
  r1_sink[18] = 0x00;
  r1_sink[19] = 0x00;

  for (const uint8_t* sink : {r2_1_sink, r1_sink}) {
    AptxAdaptiveWithUserConfig codec_config;
    // An R2.2 sink negotiated first must not leave its sample rate behind.
    ASSERT_EQ(codec_config.Negotiate(kAptxAdaptiveR2_2Sink, BTAV_A2DP_CODEC_SAMPLE_RATE_NONE,
                                     result_),
              A2DP_SUCCESS);
    ASSERT_EQ(codec_config.Negotiate(sink, BTAV_A2DP_CODEC_SAMPLE_RATE_NONE, result_),
              A2DP_SUCCESS);
    EXPECT_EQ(A2DP_GetTrackSampleRate(result_), 48000);
    EXPECT_EQ(codec_config.SelectableSampleRates(sink), BTAV_A2DP_CODEC_SAMPLE_RATE_48000);
  }
}

TEST_F(AptxAdaptiveR2_2Test, rejects_older_sink_without_common_sample_rate) {
  uint8_t sink[AVDT_CODEC_SIZE];
  memcpy(sink, kAptxAdaptiveR2_2Sink, sizeof(sink));
  sink[9] = 0x41;
  sink[19] = 0x03;
  AptxAdaptiveWithUserConfig codec_config;
  EXPECT_EQ(codec_config.Negotiate(sink, BTAV_A2DP_CODEC_SAMPLE_RATE_NONE, result_),
            A2DP_NOT_SUPPORTED_SAMPLING_FREQUENCY);
}

TEST_F(AptxAdaptiveR2_2Test, property_change_waits_for_the_next_codec) {
  AptxAdaptiveWithUserConfig codec_config;
  ASSERT_TRUE(bluetooth::os::SetSystemProperty(kAptxAdaptiveR2_2Property, "false"));
  // The advertised capability still has R2.2, so rate and features stay in step.
  ASSERT_EQ(codec_config.Negotiate(kAptxAdaptiveR2_2Sink, BTAV_A2DP_CODEC_SAMPLE_RATE_NONE,
                                   result_),
            A2DP_SUCCESS);
  EXPECT_EQ(A2DP_GetTrackSampleRate(result_), 44100);
  EXPECT_EQ(result_[19], 0x97);

  AptxAdaptiveWithUserConfig next_codec_config;
  ASSERT_EQ(next_codec_config.Negotiate(kAptxAdaptiveR2_2Sink, BTAV_A2DP_CODEC_SAMPLE_RATE_NONE,
                                        result_),
            A2DP_SUCCESS);
  EXPECT_EQ(A2DP_GetTrackSampleRate(result_), 48000);
  EXPECT_EQ(result_[19], 0x83);
}

namespace {

// SSC Codec Information Element: LOSC, media type, codec type, vendor ID
// 0x00000075 (LSB first), codec ID 0x0103 (LSB first), flags.
void FillSscInfo(uint8_t* codec_info, uint8_t flags) {
  memset(codec_info, 0, AVDT_CODEC_SIZE);
  const uint8_t element[] = {9, 0x00, 0xff, 0x75, 0x00, 0x00, 0x00, 0x03, 0x01, flags};
  memcpy(codec_info, element, sizeof(element));
}

// Negotiates SSC against a sink capability with a user codec configuration.
class SscSourceWithUserConfig : public A2dpCodecConfigSscSource {
public:
  SscSourceWithUserConfig() : A2dpCodecConfigSscSource(BTAV_A2DP_CODEC_PRIORITY_DEFAULT) {}

  tA2DP_STATUS Negotiate(uint8_t sink_flags, btav_a2dp_codec_sample_rate_t sample_rate,
                         btav_a2dp_codec_bits_per_sample_t bits_per_sample,
                         int64_t codec_specific_1, uint8_t* p_result) {
    uint8_t sink_capability[AVDT_CODEC_SIZE];
    FillSscInfo(sink_capability, sink_flags);
    memset(p_result, 0, AVDT_CODEC_SIZE);
    codec_user_config_.sample_rate = sample_rate;
    codec_user_config_.bits_per_sample = bits_per_sample;
    codec_user_config_.codec_specific_1 = codec_specific_1;
    return setCodecConfig(sink_capability, true /* is_capability */, p_result);
  }
};

}  // namespace

TEST_F(A2dpCodecConfigTest, ssc_local_capability) {
  EXPECT_EQ(BTAV_A2DP_CODEC_INDEX_SOURCE_AAC_ELD, 9);
  EXPECT_EQ(BTAV_A2DP_CODEC_INDEX_SOURCE_APTX_ADAPTIVE, 10);
  EXPECT_EQ(BTAV_A2DP_CODEC_INDEX_SOURCE_SSC, 11);
  EXPECT_EQ(BTAV_A2DP_CODEC_INDEX_SOURCE_EXT_MIN, 12);
  EXPECT_EQ(BTAV_A2DP_CODEC_INDEX_SOURCE_EXT_MAX, 16);
  EXPECT_GE(AVDT_NUM_SEPS, BTAV_A2DP_CODEC_INDEX_SOURCE_EXT_MAX);
  EXPECT_EQ(static_cast<uint64_t>(bluetooth::a2dp::CodecId::SSC), 0x01030075ffULL);

  // 44.1 kHz | 48 kHz | unlimited bitrate | HiFi | UHQ v2.
  const uint8_t expected[] = {9, 0x00, 0xff, 0x75, 0x00, 0x00, 0x00, 0x03, 0x01, 0x3e};

  A2dpCodecConfig* codec_config = A2dpCodecConfig::createCodec(BTAV_A2DP_CODEC_INDEX_SOURCE_SSC);
  ASSERT_NE(codec_config, nullptr);

  AvdtpSepConfig avdt_cfg;
  memset(&avdt_cfg, 0, sizeof(avdt_cfg));
  ASSERT_TRUE(A2DP_InitCodecConfig(BTAV_A2DP_CODEC_INDEX_SOURCE_SSC, &avdt_cfg));
  for (size_t i = 0; i < sizeof(expected); i++) {
    EXPECT_EQ(avdt_cfg.codec_info[i], expected[i]) << "byte " << i;
  }
  EXPECT_STREQ(A2DP_CodecName(avdt_cfg.codec_info), "SSC");
  EXPECT_EQ(A2DP_SourceCodecIndex(avdt_cfg.codec_info), BTAV_A2DP_CODEC_INDEX_SOURCE_SSC);
  EXPECT_TRUE(A2DP_IsVendorSourceCodecValid(avdt_cfg.codec_info));
  delete codec_config;
}

TEST_F(A2dpCodecConfigTest, ssc_requires_configured_priority) {
  uint8_t sink[AVDT_CODEC_SIZE];
  FillSscInfo(sink, 0x3c);
  uint8_t result[AVDT_CODEC_SIZE] = {};
  btav_a2dp_codec_config_t disabled{};
  disabled.codec_type = BTAV_A2DP_CODEC_INDEX_SOURCE_SSC;
  disabled.codec_priority = BTAV_A2DP_CODEC_PRIORITY_DISABLED;
  btav_a2dp_codec_config_t eld{};
  eld.codec_type = BTAV_A2DP_CODEC_INDEX_SOURCE_AAC_ELD;
  eld.codec_priority = static_cast<btav_a2dp_codec_priority_t>(10501);
  for (const auto& priorities :
       std::vector<std::vector<btav_a2dp_codec_config_t>>{{}, {eld}, {eld, disabled}}) {
    A2dpCodecs codecs(priorities);
    ASSERT_TRUE(codecs.init());
    EXPECT_EQ(codecs.findSourceCodecConfig(sink), nullptr);
    EXPECT_FALSE(codecs.setCodecConfig(sink, true, result, true));
    ASSERT_FALSE(codecs.orderedSourceCodecs().empty());
    EXPECT_EQ(codecs.orderedSourceCodecs().front()->codecIndex(),
              BTAV_A2DP_CODEC_INDEX_SOURCE_AAC_ELD);
  }

  for (int priority : {10501, 11001}) {
    btav_a2dp_codec_config_t ssc{};
    ssc.codec_type = BTAV_A2DP_CODEC_INDEX_SOURCE_SSC;
    ssc.codec_priority = static_cast<btav_a2dp_codec_priority_t>(priority);
    A2dpCodecs codecs(std::vector<btav_a2dp_codec_config_t>{eld, ssc});
    ASSERT_TRUE(codecs.init());
    auto* codec = codecs.findSourceCodecConfig(sink);
    ASSERT_NE(codec, nullptr);
    EXPECT_EQ(codec->codecPriority(), ssc.codec_priority);
    EXPECT_EQ(codecs.orderedSourceCodecs().front(), codec);
    ASSERT_TRUE(codecs.setCodecConfig(sink, true, result, true));
    EXPECT_EQ(result[9], 0x0c);
  }
}

TEST_F(A2dpCodecConfigTest, ssc_hifi_sink_cannot_negotiate_uhq) {
  for (uint8_t flags : {0x3c, 0x3f}) {
    SscSourceWithUserConfig codec;
    uint8_t result[AVDT_CODEC_SIZE];
    ASSERT_EQ(codec.Negotiate(flags, BTAV_A2DP_CODEC_SAMPLE_RATE_96000,
                              BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32, A2DP_SSC_UHQ_ON, result),
              A2DP_SUCCESS);
    EXPECT_EQ(result[9], 0x0c);
    EXPECT_EQ(A2DP_GetTrackSampleRate(result), 48000);
    EXPECT_EQ(A2DP_GetTrackBitsPerSample(result), 24);
    auto selectable = codec.getCodecSelectableCapability();
    EXPECT_FALSE(selectable.sample_rate & BTAV_A2DP_CODEC_SAMPLE_RATE_96000);
    EXPECT_FALSE(selectable.bits_per_sample & BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32);
    uint8_t peer[AVDT_CODEC_SIZE];
    FillSscInfo(peer, 0x0a);
    EXPECT_NE(codec.setCodecConfig(peer, false, result), A2DP_SUCCESS);
    EXPECT_EQ(codec.getCodecConfig().codec_specific_1, A2DP_SSC_UHQ_OFF);
    ASSERT_TRUE(codec.copyOutOtaCodecConfig(result));
    EXPECT_EQ(result[9], 0x0c);
  }
}

TEST_F(A2dpCodecConfigTest, ssc_set_codec_config_default_hifi) {
  // Capability advertised by a real sink: 44.1, 48, unlimited bitrate, HiFi
  // and UHQ v2.
  uint8_t sink_capability[AVDT_CODEC_SIZE];
  FillSscInfo(sink_capability, 0x3e);
  uint8_t codec_info_result[AVDT_CODEC_SIZE];
  memset(codec_info_result, 0, sizeof(codec_info_result));

  A2dpCodecConfigSscSource codec_config(BTAV_A2DP_CODEC_PRIORITY_DEFAULT);

  ASSERT_EQ(A2DP_SourceCodecIndex(sink_capability), BTAV_A2DP_CODEC_INDEX_SOURCE_SSC);
  ASSERT_TRUE(A2DP_IsVendorSourceCodecValid(sink_capability));
  ASSERT_EQ(codec_config.setCodecConfig(sink_capability, true /* is_capability */,
                                        codec_info_result),
            A2DP_SUCCESS);

  // HiFi with the unlimited-bitrate bit copied, nothing else set.
  const uint8_t expected[] = {9, 0x00, 0xff, 0x75, 0x00, 0x00, 0x00, 0x03, 0x01, 0x0c};
  for (size_t i = 0; i < sizeof(expected); i++) {
    EXPECT_EQ(codec_info_result[i], expected[i]) << "byte " << i;
  }
  EXPECT_EQ(A2DP_SourceCodecIndex(codec_info_result), BTAV_A2DP_CODEC_INDEX_SOURCE_SSC);
  EXPECT_EQ(A2DP_GetTrackSampleRate(codec_info_result), 48000);
  EXPECT_EQ(A2DP_GetTrackBitsPerSample(codec_info_result), 24);
  EXPECT_EQ(A2DP_GetTrackChannelCount(codec_info_result), 2);
  EXPECT_EQ(A2DP_VendorGetBitRateSsc(codec_info_result), 192000);
  EXPECT_EQ(codec_config.getTrackBitRate(), 192000);

  btav_a2dp_codec_config_t config = codec_config.getCodecConfig();
  EXPECT_EQ(config.sample_rate, BTAV_A2DP_CODEC_SAMPLE_RATE_48000);
  EXPECT_EQ(config.bits_per_sample, BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24);
  EXPECT_EQ(config.channel_mode, BTAV_A2DP_CODEC_CHANNEL_MODE_STEREO);
  EXPECT_EQ(config.codec_specific_1, A2DP_SSC_UHQ_OFF);
  EXPECT_EQ(codec_config.getAudioBitsPerSample(), 24);

  // The sink allows UHQ v2: 96 kHz and 32-bit are selectable.
  btav_a2dp_codec_config_t selectable = codec_config.getCodecSelectableCapability();
  EXPECT_EQ(static_cast<int>(selectable.sample_rate),
            static_cast<int>(BTAV_A2DP_CODEC_SAMPLE_RATE_44100 | BTAV_A2DP_CODEC_SAMPLE_RATE_48000 |
                             BTAV_A2DP_CODEC_SAMPLE_RATE_96000));
  EXPECT_EQ(
          static_cast<int>(selectable.bits_per_sample),
          static_cast<int>(BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16 | BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24 |
                           BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32));
}

TEST_F(A2dpCodecConfigTest, ssc_uhq_requested_by_codec_specific_1) {
  SscSourceWithUserConfig codec_config;
  uint8_t codec_info_result[AVDT_CODEC_SIZE];

  ASSERT_EQ(codec_config.Negotiate(0x3e, BTAV_A2DP_CODEC_SAMPLE_RATE_NONE,
                                   BTAV_A2DP_CODEC_BITS_PER_SAMPLE_NONE, A2DP_SSC_UHQ_ON,
                                   codec_info_result),
            A2DP_SUCCESS);
  EXPECT_EQ(codec_info_result[9], 0x0a);
  EXPECT_EQ(A2DP_GetTrackSampleRate(codec_info_result), 96000);
  EXPECT_EQ(A2DP_GetTrackBitsPerSample(codec_info_result), 32);
  EXPECT_EQ(A2DP_VendorGetBitRateSsc(codec_info_result), A2DP_SSC_UHQ_BITRATE_HIGH);
  EXPECT_EQ(codec_config.getTrackBitRate(), A2DP_SSC_UHQ_BITRATE_HIGH);

  btav_a2dp_codec_config_t config = codec_config.getCodecConfig();
  EXPECT_EQ(config.sample_rate, BTAV_A2DP_CODEC_SAMPLE_RATE_96000);
  EXPECT_EQ(config.bits_per_sample, BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32);
  EXPECT_EQ(config.codec_specific_1, A2DP_SSC_UHQ_ON);
  EXPECT_EQ(codec_config.getAudioBitsPerSample(), 32);
}

TEST_F(A2dpCodecConfigTest, ssc_uhq_requested_by_96khz) {
  SscSourceWithUserConfig codec_config;
  uint8_t codec_info_result[AVDT_CODEC_SIZE];

  ASSERT_EQ(codec_config.Negotiate(0x3e, BTAV_A2DP_CODEC_SAMPLE_RATE_96000,
                                   BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32, 0, codec_info_result),
            A2DP_SUCCESS);
  EXPECT_EQ(codec_info_result[9], 0x0a);
  EXPECT_EQ(A2DP_GetTrackSampleRate(codec_info_result), 96000);
  EXPECT_EQ(A2DP_GetTrackBitsPerSample(codec_info_result), 32);
  btav_a2dp_codec_config_t config = codec_config.getCodecConfig();
  EXPECT_EQ(config.sample_rate, BTAV_A2DP_CODEC_SAMPLE_RATE_96000);
  EXPECT_EQ(config.bits_per_sample, BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32);
  EXPECT_EQ(config.codec_specific_1, A2DP_SSC_UHQ_ON);

  // Without the unlimited-bitrate bit UHQ v2 is configured alone.
  ASSERT_EQ(codec_config.Negotiate(0x36, BTAV_A2DP_CODEC_SAMPLE_RATE_96000,
                                   BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32, 0, codec_info_result),
            A2DP_SUCCESS);
  EXPECT_EQ(codec_info_result[9], 0x02);
}

TEST_F(A2dpCodecConfigTest, ssc_uhq_off_asks_for_default_rule) {
  SscSourceWithUserConfig codec_config;
  uint8_t codec_info_result[AVDT_CODEC_SIZE];

  // A2DP_SSC_UHQ_OFF wins over a 96 kHz sample rate.
  ASSERT_EQ(codec_config.Negotiate(0x3e, BTAV_A2DP_CODEC_SAMPLE_RATE_96000,
                                   BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32, A2DP_SSC_UHQ_OFF,
                                   codec_info_result),
            A2DP_SUCCESS);
  EXPECT_EQ(codec_info_result[9], 0x0c);
  EXPECT_EQ(codec_config.getCodecConfig().codec_specific_1, A2DP_SSC_UHQ_OFF);

  // A 48 kHz / 24-bit request means HiFi.
  ASSERT_EQ(codec_config.Negotiate(0x3e, BTAV_A2DP_CODEC_SAMPLE_RATE_48000,
                                   BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24, 0, codec_info_result),
            A2DP_SUCCESS);
  EXPECT_EQ(codec_info_result[9], 0x0c);
}

TEST_F(A2dpCodecConfigTest, ssc_uhq_not_selected_when_sink_forbids_it) {
  SscSourceWithUserConfig codec_config;
  uint8_t codec_info_result[AVDT_CODEC_SIZE];

  // 0x01: the source must not pick UHQ v2.
  ASSERT_EQ(codec_config.Negotiate(0x3f, BTAV_A2DP_CODEC_SAMPLE_RATE_NONE,
                                   BTAV_A2DP_CODEC_BITS_PER_SAMPLE_NONE, A2DP_SSC_UHQ_ON,
                                   codec_info_result),
            A2DP_SUCCESS);
  EXPECT_EQ(codec_info_result[9], 0x0c);
  btav_a2dp_codec_config_t config = codec_config.getCodecConfig();
  EXPECT_EQ(config.sample_rate, BTAV_A2DP_CODEC_SAMPLE_RATE_48000);
  EXPECT_EQ(config.bits_per_sample, BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24);
  EXPECT_EQ(config.codec_specific_1, A2DP_SSC_UHQ_OFF);
  btav_a2dp_codec_config_t selectable = codec_config.getCodecSelectableCapability();
  EXPECT_EQ(static_cast<int>(selectable.sample_rate & BTAV_A2DP_CODEC_SAMPLE_RATE_96000), 0);
  EXPECT_EQ(static_cast<int>(selectable.bits_per_sample & BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32), 0);

  ASSERT_EQ(codec_config.Negotiate(0x3f, BTAV_A2DP_CODEC_SAMPLE_RATE_96000,
                                   BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32, 0, codec_info_result),
            A2DP_SUCCESS);
  EXPECT_EQ(codec_info_result[9], 0x0c);
}

TEST_F(A2dpCodecConfigTest, ssc_16bit_without_hifi_and_on_request) {
  SscSourceWithUserConfig codec_config;
  uint8_t codec_info_result[AVDT_CODEC_SIZE];

  // Sinks without HiFi: 44.1 kHz if offered, else 48 kHz, 16-bit.
  ASSERT_EQ(codec_config.Negotiate(0x38, BTAV_A2DP_CODEC_SAMPLE_RATE_NONE,
                                   BTAV_A2DP_CODEC_BITS_PER_SAMPLE_NONE, 0, codec_info_result),
            A2DP_SUCCESS);
  EXPECT_EQ(codec_info_result[9], 0x28);
  EXPECT_EQ(A2DP_GetTrackSampleRate(codec_info_result), 44100);
  EXPECT_EQ(A2DP_GetTrackBitsPerSample(codec_info_result), 16);
  EXPECT_EQ(codec_config.getCodecConfig().bits_per_sample, BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16);
  EXPECT_EQ(codec_config.getCodecConfig().codec_specific_1, A2DP_SSC_UHQ_OFF);

  ASSERT_EQ(codec_config.Negotiate(0x18, BTAV_A2DP_CODEC_SAMPLE_RATE_NONE,
                                   BTAV_A2DP_CODEC_BITS_PER_SAMPLE_NONE, 0, codec_info_result),
            A2DP_SUCCESS);
  EXPECT_EQ(codec_info_result[9], 0x18);
  EXPECT_EQ(A2DP_GetTrackSampleRate(codec_info_result), 48000);
  EXPECT_EQ(A2DP_GetTrackBitsPerSample(codec_info_result), 16);
  EXPECT_EQ(codec_config.getCodecConfig().bits_per_sample, BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16);

  // A 44.1 kHz or 48 kHz / 16-bit request is honored on a HiFi sink.
  ASSERT_EQ(codec_config.Negotiate(0x3e, BTAV_A2DP_CODEC_SAMPLE_RATE_44100,
                                   BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16, A2DP_SSC_UHQ_OFF,
                                   codec_info_result),
            A2DP_SUCCESS);
  EXPECT_EQ(codec_info_result[9], 0x28);
  ASSERT_EQ(codec_config.Negotiate(0x3e, BTAV_A2DP_CODEC_SAMPLE_RATE_48000,
                                   BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16, 0, codec_info_result),
            A2DP_SUCCESS);
  EXPECT_EQ(codec_info_result[9], 0x18);
  EXPECT_EQ(codec_config.getCodecConfig().sample_rate, BTAV_A2DP_CODEC_SAMPLE_RATE_48000);
  EXPECT_EQ(codec_config.getCodecConfig().bits_per_sample, BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16);
}

TEST_F(A2dpCodecConfigTest, ssc_set_codec_config_limited_bitrate) {
  // 44.1 and 48 kHz without the unlimited-bitrate bit.
  uint8_t sink_capability[AVDT_CODEC_SIZE];
  FillSscInfo(sink_capability, 0x30);
  uint8_t codec_info_result[AVDT_CODEC_SIZE];
  memset(codec_info_result, 0, sizeof(codec_info_result));

  A2dpCodecConfigSscSource codec_config(BTAV_A2DP_CODEC_PRIORITY_DEFAULT);

  ASSERT_EQ(codec_config.setCodecConfig(sink_capability, true /* is_capability */,
                                        codec_info_result),
            A2DP_SUCCESS);
  EXPECT_EQ(codec_info_result[9], 0x20);
  EXPECT_EQ(A2DP_GetTrackSampleRate(codec_info_result), 44100);
  EXPECT_EQ(A2DP_VendorGetBitRateSsc(codec_info_result), 128000);
  EXPECT_EQ(codec_config.getTrackBitRate(), 128000);
}

TEST_F(A2dpCodecConfigTest, ssc_set_codec_config_48khz_only) {
  uint8_t sink_capability[AVDT_CODEC_SIZE];
  uint8_t codec_info_result[AVDT_CODEC_SIZE];

  A2dpCodecConfigSscSource codec_config(BTAV_A2DP_CODEC_PRIORITY_DEFAULT);

  // Only 48 kHz.
  FillSscInfo(sink_capability, 0x10);
  memset(codec_info_result, 0, sizeof(codec_info_result));
  ASSERT_EQ(codec_config.setCodecConfig(sink_capability, true /* is_capability */,
                                        codec_info_result),
            A2DP_SUCCESS);
  EXPECT_EQ(codec_info_result[9], 0x10);
  EXPECT_EQ(A2DP_GetTrackSampleRate(codec_info_result), 48000);
  EXPECT_EQ(A2DP_VendorGetBitRateSsc(codec_info_result), 128000);

  // 48 kHz and unlimited bitrate.
  FillSscInfo(sink_capability, 0x18);
  memset(codec_info_result, 0, sizeof(codec_info_result));
  ASSERT_EQ(codec_config.setCodecConfig(sink_capability, true /* is_capability */,
                                        codec_info_result),
            A2DP_SUCCESS);
  EXPECT_EQ(codec_info_result[9], 0x18);
  EXPECT_EQ(A2DP_GetTrackSampleRate(codec_info_result), 48000);
  EXPECT_EQ(A2DP_VendorGetBitRateSsc(codec_info_result), 192000);
}

TEST_F(A2dpCodecConfigTest, ssc_set_codec_config_never_sets_unsupported_bits) {
  uint8_t sink_capability[AVDT_CODEC_SIZE];
  uint8_t codec_info_result[AVDT_CODEC_SIZE];

  A2dpCodecConfigSscSource codec_config(BTAV_A2DP_CODEC_PRIORITY_DEFAULT);

  // Every flag a sink can set (0x01 forbids UHQ v2); the configuration keeps
  // HiFi and the unlimited-bitrate bit only.
  FillSscInfo(sink_capability, 0xff);
  memset(codec_info_result, 0, sizeof(codec_info_result));
  ASSERT_EQ(codec_config.setCodecConfig(sink_capability, true /* is_capability */,
                                        codec_info_result),
            A2DP_SUCCESS);
  EXPECT_EQ(codec_info_result[9], 0x0c);
}

TEST_F(A2dpCodecConfigTest, ssc_rejects_invalid_capability) {
  uint8_t codec_info[AVDT_CODEC_SIZE];
  uint8_t codec_info_result[AVDT_CODEC_SIZE];
  memset(codec_info_result, 0, sizeof(codec_info_result));

  A2dpCodecConfigSscSource codec_config(BTAV_A2DP_CODEC_PRIORITY_DEFAULT);

  // Truncated element (LOSC one octet short).
  FillSscInfo(codec_info, 0x3e);
  codec_info[0] = 8;
  EXPECT_FALSE(A2DP_IsVendorSourceCodecValid(codec_info));
  EXPECT_NE(codec_config.setCodecConfig(codec_info, true, codec_info_result), A2DP_SUCCESS);

  // Oversized element (LOSC one octet too long).
  FillSscInfo(codec_info, 0x3e);
  codec_info[0] = 10;
  EXPECT_FALSE(A2DP_IsVendorSourceCodecValid(codec_info));
  EXPECT_NE(codec_config.setCodecConfig(codec_info, true, codec_info_result), A2DP_SUCCESS);

  // Wrong vendor ID.
  FillSscInfo(codec_info, 0x3e);
  codec_info[3] = 0x76;
  EXPECT_FALSE(A2DP_IsVendorSourceCodecValid(codec_info));
  EXPECT_NE(A2DP_SourceCodecIndex(codec_info), BTAV_A2DP_CODEC_INDEX_SOURCE_SSC);
  EXPECT_NE(codec_config.setCodecConfig(codec_info, true, codec_info_result), A2DP_SUCCESS);

  // Wrong codec ID.
  FillSscInfo(codec_info, 0x3e);
  codec_info[7] = 0x04;
  EXPECT_FALSE(A2DP_IsVendorSourceCodecValid(codec_info));
  EXPECT_NE(A2DP_SourceCodecIndex(codec_info), BTAV_A2DP_CODEC_INDEX_SOURCE_SSC);
  EXPECT_NE(codec_config.setCodecConfig(codec_info, true, codec_info_result), A2DP_SUCCESS);

  // Wrong media type (video).
  FillSscInfo(codec_info, 0x3e);
  codec_info[1] = 0x10;
  EXPECT_FALSE(A2DP_IsVendorSourceCodecValid(codec_info));
  EXPECT_NE(codec_config.setCodecConfig(codec_info, true, codec_info_result), A2DP_SUCCESS);

  // Nonzero reserved bits in the media type.
  FillSscInfo(codec_info, 0x3e);
  codec_info[1] = 0x01;
  EXPECT_FALSE(A2DP_IsVendorSourceCodecValid(codec_info));
  EXPECT_NE(codec_config.setCodecConfig(codec_info, true, codec_info_result), A2DP_SUCCESS);

  // Wrong codec type (SBC).
  FillSscInfo(codec_info, 0x3e);
  codec_info[2] = 0x00;
  EXPECT_FALSE(A2DP_IsVendorSourceCodecValid(codec_info));
  EXPECT_NE(codec_config.setCodecConfig(codec_info, true, codec_info_result), A2DP_SUCCESS);

  // Flags 0x00 and flags without a UHQ v2, HiFi, 44.1 or 48 kHz bit.
  const uint8_t no_mode_flags[] = {0x00, 0x08, 0x01, 0xc9, 0x03, 0x0b};
  for (uint8_t flags : no_mode_flags) {
    FillSscInfo(codec_info, flags);
    EXPECT_EQ(A2DP_SourceCodecIndex(codec_info), BTAV_A2DP_CODEC_INDEX_MAX);
    EXPECT_FALSE(codec_config.setPeerCodecCapabilities(codec_info));
    EXPECT_FALSE(A2DP_IsVendorSourceCodecValid(codec_info)) << "flags " << static_cast<int>(flags);
    EXPECT_NE(codec_config.setCodecConfig(codec_info, true, codec_info_result), A2DP_SUCCESS)
            << "flags " << static_cast<int>(flags);
  }

  // UHQ v2 as the only mode, but forbidden by 0x01: nothing to configure.
  SscSourceWithUserConfig uhq_config;
  EXPECT_NE(uhq_config.Negotiate(0x0b, BTAV_A2DP_CODEC_SAMPLE_RATE_96000,
                                 BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32, A2DP_SSC_UHQ_ON,
                                 codec_info_result),
            A2DP_SUCCESS);
}

TEST_F(A2dpCodecConfigTest, ssc_rejects_invalid_configuration) {
  uint8_t codec_info[AVDT_CODEC_SIZE];
  uint8_t codec_info_result[AVDT_CODEC_SIZE];

  A2dpCodecConfigSscSource codec_config(BTAV_A2DP_CODEC_PRIORITY_DEFAULT);

  // Valid configurations: exactly one of UHQ v2, HiFi, 44.1 or 48 kHz,
  // optionally the unlimited-bitrate bit.
  struct {
    uint8_t flags;
    int sample_rate;
    int bits_per_sample;
  } const valid[] = {{0x20, 44100, 16}, {0x28, 44100, 16}, {0x10, 48000, 16},
                     {0x18, 48000, 16}, {0x04, 48000, 24}, {0x0c, 48000, 24},
                     {0x02, 96000, 32}, {0x0a, 96000, 32}};
  for (const auto& v : valid) {
    FillSscInfo(codec_info, v.flags);
    memset(codec_info_result, 0, sizeof(codec_info_result));
    EXPECT_EQ(codec_config.setCodecConfig(codec_info, false /* is_capability */, codec_info_result),
              A2DP_SUCCESS)
            << "flags " << static_cast<int>(v.flags);
    EXPECT_EQ(codec_info_result[9], v.flags);
    EXPECT_EQ(A2DP_GetTrackSampleRate(codec_info), v.sample_rate);
    EXPECT_EQ(A2DP_GetTrackBitsPerSample(codec_info), v.bits_per_sample);
  }

  // No mode, more than one mode (HiFi with a sample rate, UHQ v2 with HiFi),
  // legacy UHQ, 32 kHz and the no-UHQ-v2 bit are not accepted in a
  // configuration.
  const uint8_t invalid_flags[] = {0x00, 0x08, 0x30, 0x38, 0x24, 0x2c, 0x06, 0x0e, 0x2a,
                                   0x22, 0x21, 0x01, 0x03, 0x05, 0xa0, 0x60, 0x80, 0x40};
  for (uint8_t flags : invalid_flags) {
    FillSscInfo(codec_info, flags);
    EXPECT_NE(codec_config.setCodecConfig(codec_info, false /* is_capability */, codec_info_result),
              A2DP_SUCCESS)
            << "flags " << static_cast<int>(flags);
    EXPECT_EQ(A2DP_GetTrackSampleRate(codec_info), -1) << "flags " << static_cast<int>(flags);
    EXPECT_EQ(A2DP_VendorGetBitRateSsc(codec_info), -1) << "flags " << static_cast<int>(flags);
  }
}

TEST_F(A2dpCodecConfigTest, ssc_packet_timestamp) {
  uint8_t codec_info[AVDT_CODEC_SIZE];
  FillSscInfo(codec_info, 0x28);

  // The encoder writes the RTP timestamp in front of the SSC frame; it
  // advances by A2DP_SSC_SAMPLES_PER_FRAME per frame.
  uint32_t expected = 2 * A2DP_SSC_SAMPLES_PER_FRAME;
  uint8_t data[sizeof(expected)];
  memcpy(data, &expected, sizeof(expected));

  uint32_t timestamp = 0;
  EXPECT_TRUE(A2DP_GetPacketTimestamp(codec_info, data, &timestamp));
  EXPECT_EQ(timestamp, 1728u);
  EXPECT_FALSE(A2DP_VendorGetPacketTimestampSsc(codec_info, nullptr, &timestamp));
  EXPECT_FALSE(A2DP_VendorGetPacketTimestampSsc(codec_info, data, nullptr));
}
