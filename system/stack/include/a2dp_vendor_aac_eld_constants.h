/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef A2DP_VENDOR_AAC_ELD_CONSTANTS_H
#define A2DP_VENDOR_AAC_ELD_CONSTANTS_H

#include <cstdint>

#include "stack/include/a2dp_constants.h"

// LOSC excludes its own octet.
inline constexpr uint8_t A2DP_AAC_ELD_CODEC_LEN = 16;
inline constexpr uint32_t A2DP_AAC_ELD_VENDOR_ID = bluetooth::a2dp::kAacEldCompanyId;
inline constexpr uint16_t A2DP_AAC_ELD_CODEC_ID = bluetooth::a2dp::kAacEldCodecId;

inline constexpr int A2DP_AAC_ELD_SAMPLE_RATE = 48000;
inline constexpr int A2DP_AAC_ELD_CHANNEL_COUNT = 2;
inline constexpr int A2DP_AAC_ELD_BITS_PER_SAMPLE = 16;
inline constexpr int A2DP_AAC_ELD_CBR_BITRATE = 192000;
inline constexpr int A2DP_AAC_ELD_MAX_BITRATE = 256000;

#endif  // A2DP_VENDOR_AAC_ELD_CONSTANTS_H
