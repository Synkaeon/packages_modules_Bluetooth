/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <aacdecoder_lib.h>
#include <aacenc_lib.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

#include "internal_include/bt_target.h"
#include "osi/include/allocator.h"
#include "stack/include/a2dp_vendor_aac_eld.h"
#include "stack/include/a2dp_vendor_aac_eld_encoder.h"
#include "stack/include/avdt_api.h"
#include "stack/include/bt_hdr.h"

namespace {

constexpr int kBitrate = 192000;
constexpr uint16_t kPeerMtu = 1011;
constexpr uint32_t kPcmBytesPerAu = 480 * 2 * sizeof(int16_t);
constexpr uint64_t kTickUs = 10000;
constexpr uint32_t kUnlimitedPcm = std::numeric_limits<uint32_t>::max();
constexpr size_t kMaxAuBytes = 240;  // 192 kbps for 10 ms
constexpr uint16_t kThreeAuMtu = 3 * (4 + kMaxAuBytes) + 1;
constexpr uint16_t kTwoAuMtu = 2 * (4 + kMaxAuBytes) + 1;
constexpr uint16_t kOneAuMtu = 4 + kMaxAuBytes + 1;

struct Packet {
  uint32_t timestamp = 0;
  size_t aus = 0;
  std::vector<uint8_t> payload;
};

struct Capture {
  uint32_t budget = kUnlimitedPcm;
  size_t source_offset = 0;
  size_t bytes_read = 0;
  bool accept = true;
  bool silence = false;
  std::vector<Packet> packets;
};

Capture capture;

uint32_t Read(uint8_t* buffer, uint32_t requested) {
  const uint32_t count = std::min(requested, capture.budget);
  capture.budget -= count;
  for (uint32_t i = 0; i < count; ++i) {
    const size_t offset = capture.source_offset++;
    const size_t sample = offset / sizeof(int16_t);
    const int signal = static_cast<int>((sample * 127 + (sample % 2) * 419) % 24001) - 12000;
    const uint16_t value = capture.silence ? 0 : static_cast<uint16_t>(signal);
    buffer[i] = static_cast<uint8_t>(value >> (8 * (offset % sizeof(int16_t))));
  }
  capture.bytes_read += count;
  return count;
}

bool Enqueue(BT_HDR* raw, size_t aus, uint32_t bytes_read) {
  const std::unique_ptr<BT_HDR, decltype(&osi_free)> buffer(raw, osi_free);
  EXPECT_GE(raw->offset, AVDT_MEDIA_OFFSET + 1);
  EXPECT_EQ(raw->layer_specific, aus);
  EXPECT_EQ(bytes_read, aus * kPcmBytesPerAu);
  EXPECT_LE(static_cast<size_t>(raw->len) + 1,
            static_cast<size_t>(kAacEldEncoderInterface.get_effective_frame_size()));
  const size_t buffer_end = sizeof(BT_HDR) + raw->offset + raw->len;
  if (buffer_end > BT_DEFAULT_BUFFER_SIZE) {
    ADD_FAILURE() << "Packet exceeds the allocated buffer";
    return false;
  }
  const uint8_t* payload = raw->data + raw->offset;
  Packet packet;
  std::memcpy(&packet.timestamp, raw->data, sizeof(packet.timestamp));
  packet.aus = aus;
  packet.payload.assign(payload, payload + raw->len);
  capture.packets.push_back(std::move(packet));
  return capture.accept;
}

void CheckPacket(const Packet& packet, unsigned first_sequence, size_t expected_aus,
                 size_t max_au_bytes = kMaxAuBytes,
                 std::vector<std::vector<uint8_t>>* access_units = nullptr) {
  ASSERT_EQ(packet.aus, expected_aus);
  size_t offset = 0;
  for (size_t i = 0; i < packet.aus; ++i) {
    ASSERT_GE(packet.payload.size() - offset, 4u);
    const uint8_t* header = packet.payload.data() + offset;
    EXPECT_EQ(header[0] & 0xf0, 0xb0);
    const int expected_sequence = static_cast<int>((first_sequence + i) % 4096);
    EXPECT_EQ(((header[0] & 0x0f) << 8) | header[1], expected_sequence);
    EXPECT_EQ(header[2] & 0xf8, 0x10);
    const size_t bytes = ((header[2] & 0x07) << 8) | header[3];
    ASSERT_GT(bytes, 0u);
    ASSERT_LE(bytes, max_au_bytes);
    ASSERT_GE(packet.payload.size() - offset - 4, bytes);
    if (access_units != nullptr) {
      access_units->emplace_back(header + 4, header + 4 + bytes);
    }
    offset += 4 + bytes;
  }
  EXPECT_EQ(packet.payload.size(), offset);
}

class A2dpAacEldEncoderTest : public ::testing::Test {
protected:
  void SetUp() override { capture = {}; }
  void TearDown() override { kAacEldEncoderInterface.encoder_cleanup(); }

  void Configure(int bitrate = kBitrate, uint16_t mtu = kPeerMtu, bool vbr = false) {
    AvdtpSepConfig sep{};
    ASSERT_TRUE(A2DP_VendorInitCodecConfigAacEld(&sep));
    const int bitrate_field = std::max(0, bitrate) | (vbr ? 0x800000 : 0);
    sep.codec_info[14] = static_cast<uint8_t>(bitrate_field >> 16);
    sep.codec_info[15] = static_cast<uint8_t>(bitrate_field >> 8);
    sep.codec_info[16] = static_cast<uint8_t>(bitrate_field);
    std::array<uint8_t, AVDT_CODEC_SIZE> result{};
    A2dpCodecConfigAacEldSource config(BTAV_A2DP_CODEC_PRIORITY_DEFAULT);
    const tA2DP_STATUS status = config.setCodecConfig(sep.codec_info, false, result.data());
    EXPECT_EQ(status == A2DP_SUCCESS, bitrate >= (vbr ? 40000 : 29600));
    const tA2DP_ENCODER_INIT_PEER_PARAMS peer = {true, true, mtu};
    kAacEldEncoderInterface.encoder_init(&peer, &config, Read, Enqueue);
  }

  void Tick(uint32_t budget = kUnlimitedPcm, uint64_t elapsed_us = kTickUs) {
    capture.budget = budget;
    kAacEldEncoderInterface.send_frames(now_us_);
    now_us_ += elapsed_us;
  }

  void RunTicks(size_t count) {
    for (size_t i = 0; i < count; ++i) {
      Tick();
    }
  }

private:
  uint64_t now_us_ = 0;
};

class A2dpAacEldRoundTripTest : public A2dpAacEldEncoderTest,
                                public ::testing::WithParamInterface<bool> {};

TEST_P(A2dpAacEldRoundTripTest, ThreeAccessUnitsDecodeAsRawEld) {
  const bool vbr = GetParam();
  const int peak_bitrate = vbr ? 256000 : kBitrate;
  Configure(peak_bitrate, kPeerMtu, vbr);
  ASSERT_EQ(kAacEldEncoderInterface.get_effective_frame_size(), kPeerMtu);
  EXPECT_EQ(kAacEldEncoderInterface.get_encoder_interval_ms(), 10u);
  RunTicks(2);
  EXPECT_TRUE(capture.packets.empty());
  RunTicks(4);
  ASSERT_EQ(capture.packets.size(), 2u);
  EXPECT_EQ(capture.packets[0].timestamp, 0u);
  EXPECT_EQ(capture.packets[1].timestamp, 1440u);
  std::vector<std::vector<uint8_t>> access_units;
  CheckPacket(capture.packets[0], 0, 3, peak_bitrate / 800, &access_units);
  CheckPacket(capture.packets[1], 3, 3, peak_bitrate / 800, &access_units);
  ASSERT_EQ(access_units.size(), 6u);

  // Obtain an AudioSpecificConfig from FDK for the decoder's out-of-band input.
  HANDLE_AACENCODER handle = nullptr;
  ASSERT_EQ(aacEncOpen(&handle, 0x03, 2), AACENC_OK);
  const auto close_encoder = [](HANDLE_AACENCODER encoder) { aacEncClose(&encoder); };
  const std::unique_ptr<std::remove_pointer_t<HANDLE_AACENCODER>, decltype(close_encoder)>
          reference(handle, close_encoder);
  ASSERT_EQ(aacEncoder_SetParam(reference.get(), AACENC_AOT, AOT_ER_AAC_ELD), AACENC_OK);
  ASSERT_EQ(aacEncoder_SetParam(reference.get(), AACENC_SAMPLERATE, 48000), AACENC_OK);
  ASSERT_EQ(aacEncoder_SetParam(reference.get(), AACENC_CHANNELMODE, MODE_2), AACENC_OK);
  ASSERT_EQ(aacEncoder_SetParam(reference.get(), AACENC_GRANULE_LENGTH, 480), AACENC_OK);
  ASSERT_EQ(aacEncoder_SetParam(reference.get(), AACENC_TRANSMUX, TT_MP4_RAW), AACENC_OK);
  ASSERT_EQ(aacEncoder_SetParam(reference.get(), AACENC_SBR_MODE, 0), AACENC_OK);
  ASSERT_EQ(aacEncoder_SetParam(reference.get(), AACENC_BITRATE, kBitrate), AACENC_OK);
  ASSERT_EQ(aacEncEncode(reference.get(), nullptr, nullptr, nullptr, nullptr), AACENC_OK);
  AACENC_InfoStruct info{};
  ASSERT_EQ(aacEncInfo(reference.get(), &info), AACENC_OK);

  const std::unique_ptr<std::remove_pointer_t<HANDLE_AACDECODER>, decltype(&aacDecoder_Close)>
          decoder(aacDecoder_Open(TT_MP4_RAW, 1), aacDecoder_Close);
  ASSERT_NE(decoder, nullptr);
  UCHAR* config = info.confBuf;
  ASSERT_EQ(aacDecoder_ConfigRaw(decoder.get(), &config, &info.confSize), AAC_DEC_OK);
  std::array<INT_PCM, 480 * 2> pcm{};
  bool nonzero_pcm = false;
  for (auto& au : access_units) {
    UCHAR* data = au.data();
    const UINT bytes = au.size();
    UINT bytes_valid = bytes;
    ASSERT_EQ(aacDecoder_Fill(decoder.get(), &data, &bytes, &bytes_valid), AAC_DEC_OK);
    ASSERT_EQ(bytes_valid, 0u);
    ASSERT_EQ(aacDecoder_DecodeFrame(decoder.get(), pcm.data(), pcm.size(), 0), AAC_DEC_OK);
    const CStreamInfo* stream = aacDecoder_GetStreamInfo(decoder.get());
    ASSERT_NE(stream, nullptr);
    EXPECT_EQ(stream->aot, AOT_ER_AAC_ELD);
    EXPECT_EQ(stream->sampleRate, 48000);
    EXPECT_EQ(stream->frameSize, 480);
    EXPECT_EQ(stream->numChannels, 2);
    nonzero_pcm |= std::any_of(pcm.begin(), pcm.end(), [](INT_PCM sample) { return sample != 0; });
  }
  EXPECT_TRUE(nonzero_pcm);
}

INSTANTIATE_TEST_SUITE_P(RateControl, A2dpAacEldRoundTripTest, ::testing::Bool());

TEST_F(A2dpAacEldEncoderTest, FitsExactMediaMtuWithContentProtectionHeadroom) {
  for (const auto mtu : {kThreeAuMtu, kTwoAuMtu, kOneAuMtu}) {
    SCOPED_TRACE(mtu);
    Configure(kBitrate, mtu);
    ASSERT_EQ(kAacEldEncoderInterface.get_effective_frame_size(), mtu);
    capture = {};
    const size_t aus_per_packet = (mtu - 1) / (kMaxAuBytes + 4);
    RunTicks(aus_per_packet - 1);
    EXPECT_TRUE(capture.packets.empty());
    Tick();
    ASSERT_EQ(capture.packets.size(), 1u);
    CheckPacket(capture.packets.front(), 0, aus_per_packet);
  }
}

TEST_F(A2dpAacEldEncoderTest, VariableBitrateRespectsPeakAndPacketMtu) {
  for (const auto& [bitrate, mtu, aus_per_packet] :
       {std::array{256000, 999, 3}, std::array{256000, 663, 2}, std::array{128001, 999, 3},
        std::array{40000, 999, 3}}) {
    SCOPED_TRACE(bitrate);
    SCOPED_TRACE(mtu);
    capture = {};
    Configure(bitrate, mtu, true);
    ASSERT_EQ(kAacEldEncoderInterface.get_effective_frame_size(), mtu);
    RunTicks(60);
    ASSERT_EQ(capture.packets.size(), static_cast<size_t>(60 / aus_per_packet));
    unsigned sequence = 0;
    for (const Packet& packet : capture.packets) {
      EXPECT_EQ(packet.timestamp, sequence * 480u);
      CheckPacket(packet, sequence, aus_per_packet, bitrate / 800);
      sequence += aus_per_packet;
    }
  }
}

TEST_F(A2dpAacEldEncoderTest, HonorsLowerNegotiatedBitrate) {
  for (const int bitrate : {29600, 96000, 96001}) {
    SCOPED_TRACE(bitrate);
    const size_t max_au_bytes = bitrate / 800;
    Configure(bitrate, 3 * (4 + max_au_bytes) + 1);
    ASSERT_GT(kAacEldEncoderInterface.get_effective_frame_size(), 0);
    capture = {};
    RunTicks(12);
    ASSERT_EQ(capture.packets.size(), 4u);
    for (size_t i = 0; i < capture.packets.size(); ++i) {
      CheckPacket(capture.packets[i], i * 3, 3, max_au_bytes);
    }
  }
}

TEST_F(A2dpAacEldEncoderTest, WrapsSequenceBetweenAccessUnits) {
  capture.silence = true;
  Configure();
  RunTicks(4098);
  ASSERT_EQ(capture.packets.size(), 4098u / 3);
  const Packet& packet = capture.packets.back();
  EXPECT_EQ(packet.timestamp, 4095u * 480);
  CheckPacket(packet, 4095, 3);
}

TEST_F(A2dpAacEldEncoderTest, PreservesPartialPcmAndAccumulatesMicroseconds) {
  Configure();
  RunTicks(3);
  ASSERT_EQ(capture.packets.size(), 1u);
  const auto uninterrupted = capture.packets.front().payload;

  capture = {};
  Configure();
  Tick(321, 9000);
  Tick(0, 11000);
  EXPECT_TRUE(capture.packets.empty());
  EXPECT_EQ(capture.bytes_read, 321u);
  Tick();
  ASSERT_EQ(capture.packets.size(), 1u);
  EXPECT_EQ(capture.bytes_read, 3u * kPcmBytesPerAu);
  EXPECT_EQ(capture.packets.front().payload, uninterrupted);
}

TEST_F(A2dpAacEldEncoderTest, DropsAgedPartialPcmAndPreservesStereoAlignment) {
  Configure();
  capture.source_offset = 324;
  RunTicks(3);
  ASSERT_EQ(capture.packets.size(), 1u);
  const auto fresh = capture.packets.front().payload;

  capture = {};
  Configure();
  Tick(321);
  for (int i = 0; i < 7; ++i) {
    Tick(0);
  }
  Tick();
  EXPECT_TRUE(capture.packets.empty());
  EXPECT_EQ(capture.bytes_read, 324u + kPcmBytesPerAu);
  RunTicks(2);
  ASSERT_EQ(capture.packets.size(), 1u);
  EXPECT_EQ(capture.packets.front().payload, fresh);
}

TEST_F(A2dpAacEldEncoderTest, CapsCatchUpAfterStarvation) {
  Configure();
  for (int i = 0; i < 30; ++i) {
    Tick(0);
  }
  Tick();
  EXPECT_EQ(capture.bytes_read, 8u * kPcmBytesPerAu);
  ASSERT_EQ(capture.packets.size(), 2u);
  EXPECT_EQ(capture.packets[1].timestamp, 3u * 480);
  Tick();
  ASSERT_EQ(capture.packets.size(), 3u);
  EXPECT_EQ(capture.packets[2].timestamp, 6u * 480);
}

TEST_F(A2dpAacEldEncoderTest, DropsPendingAusAcrossLongSchedulerGap) {
  Configure();
  Tick(kUnlimitedPcm, 90000);
  ASSERT_TRUE(capture.packets.empty());
  Tick();
  EXPECT_EQ(capture.bytes_read, 9u * kPcmBytesPerAu);
  ASSERT_EQ(capture.packets.size(), 2u);
  EXPECT_EQ(capture.packets.front().timestamp, 480u);
  CheckPacket(capture.packets.front(), 1, 3);
}

TEST_F(A2dpAacEldEncoderTest, ResetDropsPendingAusAndKeepsMediaClock) {
  Configure();
  Tick();
  ASSERT_TRUE(capture.packets.empty());
  kAacEldEncoderInterface.feeding_reset();
  RunTicks(3);
  ASSERT_EQ(capture.packets.size(), 1u);
  EXPECT_EQ(capture.packets.front().timestamp, 480u);
  CheckPacket(capture.packets.front(), 1, 3);
}

TEST_F(A2dpAacEldEncoderTest, FlushClearsPartialPcmAndDebt) {
  Configure();
  Tick(320);
  Tick(0);
  kAacEldEncoderInterface.feeding_flush();
  Tick();
  EXPECT_EQ(capture.bytes_read, 320u + kPcmBytesPerAu);
  EXPECT_TRUE(capture.packets.empty());
  RunTicks(2);
  ASSERT_EQ(capture.packets.size(), 1u);
  CheckPacket(capture.packets.front(), 0, 3);
}

TEST_F(A2dpAacEldEncoderTest, StopsCurrentTickWhenEnqueueRejectsPacket) {
  Configure();
  capture.accept = false;
  Tick(0, 50000);
  Tick();
  ASSERT_EQ(capture.packets.size(), 1u);
  EXPECT_EQ(capture.bytes_read, 3u * kPcmBytesPerAu);
  capture.accept = true;
  RunTicks(3);
  ASSERT_EQ(capture.packets.size(), 2u);
  EXPECT_EQ(capture.packets[1].timestamp, 3u * 480);
  CheckPacket(capture.packets[1], 3, 3);
}

TEST_F(A2dpAacEldEncoderTest, InvalidReinitializationLeavesEncoderInactive) {
  Configure();
  Tick();
  ASSERT_EQ(capture.bytes_read, kPcmBytesPerAu);
  // FDK raises the 16 kbps request internally, which would exceed the advertised ceiling.
  for (const int bitrate : {0, -1, 16000}) {
    Configure(bitrate);
    EXPECT_EQ(kAacEldEncoderInterface.get_effective_frame_size(), 0);
    Tick();
  }
  Configure(kBitrate, kOneAuMtu - 1);
  EXPECT_EQ(kAacEldEncoderInterface.get_effective_frame_size(), 0);
  RunTicks(3);
  EXPECT_EQ(capture.bytes_read, kPcmBytesPerAu);
  EXPECT_TRUE(capture.packets.empty());
}

}  // namespace
