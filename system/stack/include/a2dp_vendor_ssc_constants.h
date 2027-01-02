/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

//
// A2DP constants for the SSC codec
//

#ifndef A2DP_VENDOR_SSC_CONSTANTS_H
#define A2DP_VENDOR_SSC_CONSTANTS_H

// Length of the SSC Media Codec Information Element (LOSC): media type,
// codec type, vendor ID, codec ID and the flags octet.
#define A2DP_SSC_CODEC_LEN 9

// [Octet 0-3] Vendor ID
#define A2DP_SSC_VENDOR_ID 0x00000075
// [Octet 4-5] Vendor Specific Codec ID
#define A2DP_SSC_CODEC_ID 0x0103

// [Octet 6] Flags
// 96 kHz, legacy UHQ mode. Never configured by this source.
#define A2DP_SSC_FLAG_96000_LEGACY 0x80
// 32 kHz. Never configured by this source.
#define A2DP_SSC_FLAG_32000 0x40
#define A2DP_SSC_FLAG_44100 0x20
#define A2DP_SSC_FLAG_48000 0x10
// Without this bit the bitrate is limited to 128 kbps.
#define A2DP_SSC_FLAG_UNLIMITED_BITRATE 0x08
// HiFi mode, 48 kHz / 24-bit.
#define A2DP_SSC_FLAG_HIFI 0x04
// UHQ v2 mode, 96 kHz / 24-bit in a 32-bit PCM container.
#define A2DP_SSC_FLAG_UHQ_V2 0x02
// Capability only: the source must not configure UHQ v2.
#define A2DP_SSC_FLAG_NO_UHQ_V2 0x01

// All sample-rate bits of the flags octet.
#define A2DP_SSC_SAMPLE_RATE_MASK \
  (A2DP_SSC_FLAG_96000_LEGACY | A2DP_SSC_FLAG_32000 | A2DP_SSC_FLAG_44100 | A2DP_SSC_FLAG_48000)
// Sample-rate bits this source can configure.
#define A2DP_SSC_SUPPORTED_SAMPLE_RATE_MASK (A2DP_SSC_FLAG_44100 | A2DP_SSC_FLAG_48000)
// Mode bits: a configuration carries exactly one of them, plus optionally
// A2DP_SSC_FLAG_UNLIMITED_BITRATE.
#define A2DP_SSC_CONFIG_MODE_MASK \
  (A2DP_SSC_FLAG_UHQ_V2 | A2DP_SSC_FLAG_HIFI | A2DP_SSC_FLAG_44100 | A2DP_SSC_FLAG_48000)
// Bits a configuration never carries.
#define A2DP_SSC_CONFIG_FORBIDDEN_MASK \
  (A2DP_SSC_FLAG_96000_LEGACY | A2DP_SSC_FLAG_32000 | A2DP_SSC_FLAG_NO_UHQ_V2)

// Audio format. Every mode is stereo. PCM input: 16-bit for the 44.1 / 48 kHz
// mode, 24-bit for HiFi, a 32-bit container for UHQ v2.
#define A2DP_SSC_CHANNEL_COUNT 2
#define A2DP_SSC_BITS_PER_SAMPLE 16
#define A2DP_SSC_HIFI_BITS_PER_SAMPLE 24
#define A2DP_SSC_UHQ_BITS_PER_SAMPLE 32
#define A2DP_SSC_HIFI_SAMPLE_RATE 48000
#define A2DP_SSC_UHQ_SAMPLE_RATE 96000
// Samples per channel in one SSC frame. The RTP timestamp advances by this
// value for every frame.
#define A2DP_SSC_SAMPLES_PER_FRAME 864

// Fixed encoder bitrates (bps) of the 44.1 / 48 kHz and HiFi modes, selected
// by A2DP_SSC_FLAG_UNLIMITED_BITRATE in the configuration.
#define A2DP_SSC_BITRATE_UNLIMITED 192000
#define A2DP_SSC_BITRATE_LIMITED 128000

// UHQ v2 bitrates (bps). A session starts at A2DP_SSC_UHQ_BITRATE_HIGH, one
// frame per packet, or at the highest lower bitrate whose packet fits the peer
// MTU. The two lower bitrates carry A2DP_SSC_MAX_FRAMES_PER_PACKET frames per
// packet.
#define A2DP_SSC_UHQ_BITRATE_HIGH 584000
#define A2DP_SSC_UHQ_BITRATE_MID 291000
#define A2DP_SSC_UHQ_BITRATE_LOW 152000
#define A2DP_SSC_MAX_FRAMES_PER_PACKET 2

// BluetoothCodecConfig codecSpecific1 values for SSC. In a user configuration
// they ask for UHQ v2 or for the default rule; in the current configuration
// they report whether UHQ v2 is active.
#define A2DP_SSC_UHQ_OFF 2000
#define A2DP_SSC_UHQ_ON 2001

// Media packets carry the RTP header followed by the SSC frames, concatenated,
// without a codec media payload header or a frame count.
#define A2DP_SSC_MPL_HDR_LEN 0
#define A2DP_SSC_OFFSET (AVDT_MEDIA_OFFSET + A2DP_SSC_MPL_HDR_LEN)

// The media path (BtaAvCo::GetNextSourceDataPacket) puts one SCMS-T byte in
// front of the payload when content protection is active. The encoder always
// leaves room for it in the MTU.
#define A2DP_SSC_SCMST_HDR_LEN 1

// Longest time of audio, in ms, that one tick may owe after a starvation.
// Time owed beyond it is dropped and counted, so a tick never floods the
// transmit queue with the backlog.
#define A2DP_SSC_MAX_OWED_MS 80

#endif  // A2DP_VENDOR_SSC_CONSTANTS_H
