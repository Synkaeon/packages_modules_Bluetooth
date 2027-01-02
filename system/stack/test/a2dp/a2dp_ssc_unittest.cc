/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <gtest/gtest.h>
#include <ssc_encoder.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include "osi/include/allocator.h"
#include "stack/include/a2dp_codec_api.h"
#include "stack/include/a2dp_vendor_ssc.h"
#include "stack/include/a2dp_vendor_ssc_constants.h"
#include "stack/include/a2dp_vendor_ssc_encoder.h"
#include "stack/include/avdt_api.h"
#include "stack/include/bt_hdr.h"

namespace {

constexpr uint32_t kPcmSamplesPerFrame = A2DP_SSC_SAMPLES_PER_FRAME * A2DP_SSC_CHANNEL_COUNT;
// PCM input of one 16-bit frame.
constexpr uint32_t kPcmBytesPerFrame = kPcmSamplesPerFrame * (A2DP_SSC_BITS_PER_SAMPLE / 8);
constexpr uint16_t kPeerMtu = 1000;
constexpr uint64_t kStartUs = 1000000;
constexpr uint64_t kNominalTickUs = 20000;
// Media timer jitter around the 20 ms tick.
constexpr uint64_t kTickUs[] = {20000, 19000, 21500, 20000, 23000, 16500, 20250, 19750};

// 16-bit stereo test signal, addressed by PCM byte so that partial reads stay
// continuous.
int16_t PcmSample(uint64_t sample_index) {
  uint64_t n = sample_index / 2;
  uint64_t step = (sample_index % 2) ? 53 : 37;
  return static_cast<int16_t>(static_cast<int>((n * step) % 16000) - 8000);
}

// The test signal at |bits_per_sample|: the 16-bit signal with low-order bits
// that a 16-bit path would lose.
int32_t PcmValue(uint64_t sample_index, int bits_per_sample) {
  int32_t v = PcmSample(sample_index);
  switch (bits_per_sample) {
    case 24:
      return v * 256 + static_cast<int32_t>((sample_index * 7) % 256);
    case 32:
      return v * 65536 + static_cast<int32_t>((sample_index * 7919) % 65536);
    default:
      return v;
  }
}

struct Capture {
  int bits_per_sample = 16;      // PCM format: 16 (s16), 24 (packed) or 32
  size_t frames_per_packet = 1;  // expected frames in every packet (0: any)
  uint64_t pcm_pos;              // PCM bytes handed out by the read callback
  bool starve;                   // the read callback returns 0
  bool budget_mode;              // the read callback returns at most |tick_budget| per tick
  uint32_t tick_budget;          // PCM bytes available in the current tick
  uint32_t max_read;             // largest single read (0: no limit)
  std::vector<std::vector<uint8_t>> payloads;
  std::vector<uint32_t> timestamps;
  std::vector<size_t> packet_frames;  // frames in each packet
  size_t bad_packets;                 // packets with unexpected metadata
};

Capture g;

// Little-endian PCM byte of the test signal in the current format.
uint8_t PcmByte(uint64_t byte_index) {
  uint64_t bytes_per_sample = static_cast<uint64_t>(g.bits_per_sample / 8);
  uint32_t v = static_cast<uint32_t>(PcmValue(byte_index / bytes_per_sample, g.bits_per_sample));
  return static_cast<uint8_t>(v >> (8 * (byte_index % bytes_per_sample)));
}

uint32_t PcmBytesPerFrame() {
  return kPcmSamplesPerFrame * static_cast<uint32_t>(g.bits_per_sample / 8);
}

uint32_t ReadCallback(uint8_t* p_buf, uint32_t len) {
  if (g.starve) {
    return 0;
  }
  uint32_t n = len;
  if (g.max_read != 0 && n > g.max_read) {
    n = g.max_read;
  }
  if (g.budget_mode) {
    if (n > g.tick_budget) {
      n = g.tick_budget;
    }
    g.tick_budget -= n;
  }
  for (uint32_t i = 0; i < n; i++) {
    p_buf[i] = PcmByte(g.pcm_pos + i);
  }
  g.pcm_pos += n;
  return n;
}

bool EnqueueCallback(BT_HDR* p_buf, size_t frames_n, uint32_t num_bytes) {
  if ((g.frames_per_packet != 0 && frames_n != g.frames_per_packet) || frames_n == 0 ||
      static_cast<size_t>(p_buf->layer_specific) != frames_n || p_buf->offset != A2DP_SSC_OFFSET ||
      num_bytes != frames_n * PcmBytesPerFrame()) {
    g.bad_packets++;
  }
  const uint8_t* payload = reinterpret_cast<const uint8_t*>(p_buf + 1) + p_buf->offset;
  g.payloads.emplace_back(payload, payload + p_buf->len);
  g.timestamps.push_back(*reinterpret_cast<const uint32_t*>(p_buf + 1));
  g.packet_frames.push_back(frames_n);
  osi_free(p_buf);
  return true;
}

void FillSscCapability(uint8_t* codec_info, uint8_t flags) {
  memset(codec_info, 0, AVDT_CODEC_SIZE);
  // LOSC, audio, vendor codec, vendor ID 0x00000075, codec ID 0x0103, flags.
  const uint8_t element[] = {9, 0x00, 0xff, 0x75, 0x00, 0x00, 0x00, 0x03, 0x01, flags};
  memcpy(codec_info, element, sizeof(element));
}

// Exposes the user configuration and the current bit depth to the tests.
class SscSourceForTest : public A2dpCodecConfigSscSource {
public:
  SscSourceForTest() : A2dpCodecConfigSscSource(BTAV_A2DP_CODEC_PRIORITY_DEFAULT) {}
  void SetUserCodecSpecific1(int64_t value) { codec_user_config_.codec_specific_1 = value; }
  void SetBitsPerSample(btav_a2dp_codec_bits_per_sample_t bits) {
    codec_config_.bits_per_sample = bits;
  }
};

}  // namespace

class A2dpSscEncoderTest : public ::testing::Test {
protected:
  void SetUp() override { g = Capture(); }

  void TearDown() override {
    a2dp_vendor_ssc_encoder_cleanup();
    g = Capture();
  }

  // Negotiates against a sink offering |sink_flags|, with a user
  // |codec_specific_1|.
  void Negotiate(uint8_t sink_flags, int64_t codec_specific_1 = 0) {
    codec_config_ = std::make_unique<SscSourceForTest>();
    ASSERT_NE(codec_config_, nullptr);
    codec_config_->SetUserCodecSpecific1(codec_specific_1);
    uint8_t sink_capability[AVDT_CODEC_SIZE];
    FillSscCapability(sink_capability, sink_flags);
    memset(codec_info_, 0, sizeof(codec_info_));
    ASSERT_EQ(codec_config_->setCodecConfig(sink_capability, true /* is_capability */, codec_info_),
              A2DP_SUCCESS);
    sample_rate_ = A2DP_VendorGetTrackSampleRateSsc(codec_info_);
    bits_per_sample_ = A2DP_VendorGetTrackBitsPerSampleSsc(codec_info_);
    bitrate_ = A2DP_VendorGetBitRateSsc(codec_info_);
  }

  // Starts the encoder. UHQ v2 starts at the highest bitrate whose packet fits
  // the effective MTU less the codec payload header and the SCMS-T byte: one
  // frame at the high bitrate, two frames at the mid and low bitrates.
  void Start(uint16_t peer_mtu = kPeerMtu, bool peer_supports_3mbps = true) {
    tA2DP_ENCODER_INIT_PEER_PARAMS peer_params = {true, peer_supports_3mbps, peer_mtu};
    a2dp_vendor_ssc_encoder_init(&peer_params, codec_config_.get(), ReadCallback, EnqueueCallback);
    a2dp_vendor_ssc_feeding_reset();

    frames_per_packet_ = 1;
    if (sample_rate_ == A2DP_SSC_UHQ_SAMPLE_RATE && bitrate_ == A2DP_SSC_UHQ_BITRATE_HIGH) {
      const int max_payload = a2dp_vendor_ssc_get_effective_frame_size() - A2DP_SSC_MPL_HDR_LEN -
                              A2DP_SSC_SCMST_HDR_LEN;
      const int levels[] = {A2DP_SSC_UHQ_BITRATE_LOW, A2DP_SSC_UHQ_BITRATE_MID,
                            A2DP_SSC_UHQ_BITRATE_HIGH};
      const size_t frames[] = {A2DP_SSC_MAX_FRAMES_PER_PACKET, A2DP_SSC_MAX_FRAMES_PER_PACKET, 1};
      for (size_t i = 0; i < 3; i++) {
        if (static_cast<int>(frames[i]) * ssc_encoder_frame_bytes(sample_rate_, levels[i]) >
            max_payload) {
          break;
        }
        bitrate_ = levels[i];
        frames_per_packet_ = frames[i];
      }
    }
    frame_bytes_ = ssc_encoder_frame_bytes(sample_rate_, bitrate_);
    ASSERT_GT(frame_bytes_, 0);
    g.bits_per_sample = bits_per_sample_;
    g.frames_per_packet = frames_per_packet_;
  }

  void Configure(uint8_t sink_flags, uint16_t peer_mtu = kPeerMtu, bool peer_supports_3mbps = true,
                 int64_t codec_specific_1 = 0) {
    Negotiate(sink_flags, codec_specific_1);
    Start(peer_mtu, peer_supports_3mbps);
  }

  // Runs |ticks| media ticks with jitter. |starve_ticks| first ticks get no
  // PCM. Returns the elapsed time the encoder accounts for: the first tick
  // counts as one nominal tick.
  uint64_t RunTicks(size_t ticks, size_t starve_ticks = 0, uint32_t budget_per_tick = 0) {
    uint64_t now_us = kStartUs;
    for (size_t i = 0; i < ticks; i++) {
      if (i > 0) {
        now_us += kTickUs[i % (sizeof(kTickUs) / sizeof(kTickUs[0]))];
      }
      g.starve = i < starve_ticks;
      if (budget_per_tick != 0) {
        g.budget_mode = true;
        g.tick_budget = budget_per_tick;
      }
      a2dp_vendor_ssc_send_frames(now_us);
    }
    return kNominalTickUs + (now_us - kStartUs);
  }

  uint32_t PcmBytesPerPacket() const {
    return static_cast<uint32_t>(frames_per_packet_) * PcmBytesPerFrame();
  }

  int64_t ExpectedFrames(uint64_t elapsed_us) const {
    return static_cast<int64_t>(elapsed_us * sample_rate_ /
                                (A2DP_SSC_SAMPLES_PER_FRAME * 1000000ULL));
  }

  // Every packet carries |frames_per_packet_| frames of the encoder's size
  // back to back, a timestamp that advances by 864 per frame and the same
  // bytes as a reference encoder fed the contiguous test signal as 16-bit or
  // int32 samples.
  void ExpectPacketsMatchReference() {
    EXPECT_EQ(g.bad_packets, 0u);
    ssc_encoder* ref = ssc_encoder_create(sample_rate_);
    ASSERT_NE(ref, nullptr);
    std::vector<int16_t> pcm16(kPcmSamplesPerFrame);
    std::vector<int32_t> pcm32(kPcmSamplesPerFrame);
    std::vector<uint8_t> out(SSC_ENC_MAX_FRAME_BYTES * A2DP_SSC_MAX_FRAMES_PER_PACKET);
    for (size_t k = 0; k < g.payloads.size(); k++) {
      size_t packet_bytes = 0;
      for (size_t f = 0; f < frames_per_packet_; f++) {
        uint64_t first_sample = (k * frames_per_packet_ + f) * kPcmSamplesPerFrame;
        int written;
        if (bits_per_sample_ == 16) {
          for (size_t i = 0; i < pcm16.size(); i++) {
            pcm16[i] = PcmSample(first_sample + i);
          }
          written = ssc_encode(ref, pcm16.data(), bitrate_, 0, out.data() + packet_bytes,
                               static_cast<int>(out.size() - packet_bytes));
        } else {
          for (size_t i = 0; i < pcm32.size(); i++) {
            pcm32[i] = PcmValue(first_sample + i, bits_per_sample_);
          }
          written = ssc_encode_s32(ref, pcm32.data(), bits_per_sample_, bitrate_, 0,
                                   out.data() + packet_bytes,
                                   static_cast<int>(out.size() - packet_bytes));
        }
        ASSERT_EQ(written, frame_bytes_) << "packet " << k << " frame " << f;
        packet_bytes += static_cast<size_t>(written);
      }
      ASSERT_EQ(g.payloads[k].size(), packet_bytes) << "packet " << k;
      ASSERT_EQ(memcmp(g.payloads[k].data(), out.data(), packet_bytes), 0) << "packet " << k;
      ASSERT_EQ(g.timestamps[k],
                static_cast<uint32_t>(k * frames_per_packet_ * A2DP_SSC_SAMPLES_PER_FRAME))
              << "packet " << k;
    }
    ssc_encoder_destroy(ref);
  }

  void ExpectNoDrift(uint64_t elapsed_us) {
    int64_t frames = static_cast<int64_t>(g.payloads.size() * frames_per_packet_);
    int64_t expected = ExpectedFrames(elapsed_us);
    EXPECT_LE(frames, expected + 1);
    // Frames that do not fill a packet are still owed.
    EXPECT_GE(frames, expected - static_cast<int64_t>(frames_per_packet_));
    // Every PCM byte read went into a sent frame.
    EXPECT_EQ(g.pcm_pos, static_cast<uint64_t>(frames) * PcmBytesPerFrame());
  }

  // The bitrate whose frame size matches packet |k| in this codec mode, 0 if
  // none does.
  int PacketBitrate(size_t k) const {
    const int ladder[] = {A2DP_SSC_BITRATE_REDUCED, A2DP_SSC_BITRATE_LIMITED,
                          A2DP_SSC_BITRATE_UNLIMITED};
    const int uhq_ladder[] = {A2DP_SSC_UHQ_BITRATE_LOW, A2DP_SSC_UHQ_BITRATE_MID,
                              A2DP_SSC_UHQ_BITRATE_HIGH};
    const int* bitrates = sample_rate_ == A2DP_SSC_UHQ_SAMPLE_RATE ? uhq_ladder : ladder;
    size_t frame_size = g.payloads[k].size() / g.packet_frames[k];
    for (size_t i = 0; i < 3; i++) {
      if (ssc_encoder_frame_bytes(sample_rate_, bitrates[i]) == static_cast<int>(frame_size)) {
        return bitrates[i];
      }
    }
    return 0;
  }

  // Runs |ticks| nominal ticks with |queue_length| packets reported in the
  // transmit queue before each. Every tick sends packets of one bitrate;
  // returns the bitrate of the last tick.
  int AbrTicks(size_t ticks, size_t queue_length) {
    int bitrate = 0;
    for (size_t i = 0; i < ticks; i++) {
      size_t first = g.payloads.size();
      a2dp_vendor_ssc_set_transmit_queue_length(queue_length);
      a2dp_vendor_ssc_send_frames(abr_now_us_);
      abr_now_us_ += kNominalTickUs;
      if (g.payloads.size() == first) {
        ADD_FAILURE() << "no packet in a tick";
        return 0;
      }
      bitrate = PacketBitrate(first);
      for (size_t k = first + 1; k < g.payloads.size(); k++) {
        if (PacketBitrate(k) != bitrate) {
          ADD_FAILURE() << "two bitrates in a tick";
          return 0;
        }
      }
    }
    return bitrate;
  }

  // Every packet carries the frames per packet of its bitrate and the same
  // bytes as a reference encoder fed the contiguous test signal at that
  // bitrate; no PCM byte is lost across bitrate changes.
  void ExpectAbrPacketsMatchReference() {
    EXPECT_EQ(g.bad_packets, 0u);
    const bool uhq = sample_rate_ == A2DP_SSC_UHQ_SAMPLE_RATE;
    ssc_encoder* ref = ssc_encoder_create(sample_rate_);
    ASSERT_NE(ref, nullptr);
    std::vector<int16_t> pcm16(kPcmSamplesPerFrame);
    std::vector<int32_t> pcm32(kPcmSamplesPerFrame);
    std::vector<uint8_t> out(SSC_ENC_MAX_FRAME_BYTES * A2DP_SSC_MAX_FRAMES_PER_PACKET);
    uint64_t frame_index = 0;
    for (size_t k = 0; k < g.payloads.size(); k++) {
      int bitrate = PacketBitrate(k);
      ASSERT_GT(bitrate, 0) << "packet " << k;
      size_t frames = (uhq && bitrate != A2DP_SSC_UHQ_BITRATE_HIGH) ? 2 : 1;
      ASSERT_EQ(g.packet_frames[k], frames) << "packet " << k;
      ASSERT_EQ(g.timestamps[k], static_cast<uint32_t>(frame_index * A2DP_SSC_SAMPLES_PER_FRAME))
              << "packet " << k;
      size_t packet_bytes = 0;
      for (size_t f = 0; f < frames; f++, frame_index++) {
        uint64_t first_sample = frame_index * kPcmSamplesPerFrame;
        int written;
        if (bits_per_sample_ == 16) {
          for (size_t i = 0; i < pcm16.size(); i++) {
            pcm16[i] = PcmSample(first_sample + i);
          }
          written = ssc_encode(ref, pcm16.data(), bitrate, 0, out.data() + packet_bytes,
                               static_cast<int>(out.size() - packet_bytes));
        } else {
          for (size_t i = 0; i < pcm32.size(); i++) {
            pcm32[i] = PcmValue(first_sample + i, bits_per_sample_);
          }
          written = ssc_encode_s32(ref, pcm32.data(), bits_per_sample_, bitrate, 0,
                                   out.data() + packet_bytes,
                                   static_cast<int>(out.size() - packet_bytes));
        }
        ASSERT_EQ(written, ssc_encoder_frame_bytes(sample_rate_, bitrate))
                << "packet " << k << " frame " << f;
        packet_bytes += static_cast<size_t>(written);
      }
      ASSERT_EQ(g.payloads[k].size(), packet_bytes) << "packet " << k;
      ASSERT_EQ(memcmp(g.payloads[k].data(), out.data(), packet_bytes), 0) << "packet " << k;
    }
    ssc_encoder_destroy(ref);
    EXPECT_EQ(g.pcm_pos, frame_index * PcmBytesPerFrame());
  }

  std::unique_ptr<SscSourceForTest> codec_config_;
  uint8_t codec_info_[AVDT_CODEC_SIZE];
  int sample_rate_ = 0;
  int bits_per_sample_ = 0;
  int bitrate_ = 0;
  int frame_bytes_ = 0;
  size_t frames_per_packet_ = 1;
  uint64_t abr_now_us_ = kStartUs;
};

TEST_F(A2dpSscEncoderTest, frame_accounting_44100_unlimited) {
  Configure(A2DP_SSC_FLAG_44100 | A2DP_SSC_FLAG_UNLIMITED_BITRATE);
  ASSERT_EQ(sample_rate_, 44100);
  ASSERT_EQ(bitrate_, A2DP_SSC_BITRATE_UNLIMITED);
  ASSERT_EQ(a2dp_vendor_ssc_get_encoder_interval_ms(), 20u);
  ASSERT_EQ(a2dp_vendor_ssc_get_effective_frame_size(), kPeerMtu);
  uint64_t elapsed_us = RunTicks(1500);
  ASSERT_GT(g.payloads.size(), 1000u);
  ExpectNoDrift(elapsed_us);
  ExpectPacketsMatchReference();
}

TEST_F(A2dpSscEncoderTest, frame_accounting_48000_unlimited) {
  Configure(A2DP_SSC_FLAG_48000 | A2DP_SSC_FLAG_UNLIMITED_BITRATE);
  ASSERT_EQ(sample_rate_, 48000);
  ASSERT_EQ(bitrate_, A2DP_SSC_BITRATE_UNLIMITED);
  uint64_t elapsed_us = RunTicks(1500);
  ASSERT_GT(g.payloads.size(), 1000u);
  ExpectNoDrift(elapsed_us);
  ExpectPacketsMatchReference();
}

TEST_F(A2dpSscEncoderTest, frame_accounting_48000_limited) {
  Configure(A2DP_SSC_FLAG_48000);
  ASSERT_EQ(sample_rate_, 48000);
  ASSERT_EQ(bitrate_, A2DP_SSC_BITRATE_LIMITED);
  uint64_t elapsed_us = RunTicks(1500);
  ASSERT_GT(g.payloads.size(), 1000u);
  ExpectNoDrift(elapsed_us);
  ExpectPacketsMatchReference();
}

TEST_F(A2dpSscEncoderTest, partial_reads_are_accumulated) {
  Configure(A2DP_SSC_FLAG_44100 | A2DP_SSC_FLAG_UNLIMITED_BITRATE);
  g.max_read = 1000;
  uint64_t elapsed_us = RunTicks(500);
  ExpectNoDrift(elapsed_us);
  ExpectPacketsMatchReference();
}

TEST_F(A2dpSscEncoderTest, partial_frame_is_kept_across_ticks) {
  Configure(A2DP_SSC_FLAG_48000 | A2DP_SSC_FLAG_UNLIMITED_BITRATE);
  // Less PCM per tick than one frame needs: frames complete over several
  // ticks and no byte is dropped or padded.
  RunTicks(300, 0, 3000);
  ASSERT_GT(g.payloads.size(), 100u);
  uint64_t sent_bytes = static_cast<uint64_t>(g.payloads.size()) * kPcmBytesPerFrame;
  EXPECT_GE(g.pcm_pos, sent_bytes);
  EXPECT_LT(g.pcm_pos - sent_bytes, kPcmBytesPerFrame);
  ExpectPacketsMatchReference();
}

TEST_F(A2dpSscEncoderTest, underflow_then_resume_catches_up) {
  Configure(A2DP_SSC_FLAG_44100 | A2DP_SSC_FLAG_UNLIMITED_BITRATE);
  // A starvation within A2DP_SSC_MAX_OWED_MS is caught up in full.
  uint64_t elapsed_us = RunTicks(300, 2);
  ExpectNoDrift(elapsed_us);
  ExpectPacketsMatchReference();
  EXPECT_EQ(a2dp_vendor_ssc_get_owed_dropped_frames(), 0u);
}

TEST_F(A2dpSscEncoderTest, underflow_backlog_is_capped_and_counted) {
  // UHQ at 96 kHz: one 660-byte frame per packet, 9 ms of audio each.
  Configure(0x3e, 1012, true, A2DP_SSC_UHQ_ON);
  ASSERT_EQ(frames_per_packet_, 1u);
  uint64_t now_us = kStartUs;
  g.starve = true;
  for (int i = 0; i < 50; i++, now_us += kNominalTickUs) {
    a2dp_vendor_ssc_send_frames(now_us);
  }
  ASSERT_TRUE(g.payloads.empty());
  // The debt is capped on every tick, so the excess is dropped while starving.
  EXPECT_GT(a2dp_vendor_ssc_get_owed_dropped_frames(), 0u);

  // One second owed is about 111 frames; the tick owes only the cap.
  const size_t max_owed_frames = static_cast<size_t>(
          static_cast<uint64_t>(A2DP_SSC_MAX_OWED_MS) * A2DP_SSC_UHQ_SAMPLE_RATE /
          (1000ULL * A2DP_SSC_SAMPLES_PER_FRAME));
  ASSERT_EQ(max_owed_frames, 8u);
  g.starve = false;
  a2dp_vendor_ssc_send_frames(now_us);
  now_us += kNominalTickUs;
  EXPECT_EQ(g.payloads.size(), max_owed_frames);
  // The rest of the 1.02 s, about 104 frames, is dropped and counted.
  EXPECT_GE(a2dp_vendor_ssc_get_owed_dropped_frames(), 100u);
  EXPECT_LE(a2dp_vendor_ssc_get_owed_dropped_frames(), 110u);

  // Steady state afterwards: a 20 ms tick is 2.2 frames.
  uint64_t dropped = a2dp_vendor_ssc_get_owed_dropped_frames();
  for (int i = 0; i < 20; i++, now_us += kNominalTickUs) {
    size_t before = g.payloads.size();
    a2dp_vendor_ssc_send_frames(now_us);
    EXPECT_LE(g.payloads.size() - before, 3u) << "tick " << i;
  }
  EXPECT_EQ(a2dp_vendor_ssc_get_owed_dropped_frames(), dropped);
  ExpectPacketsMatchReference();
}

TEST_F(A2dpSscEncoderTest, underflow_sends_nothing) {
  Configure(A2DP_SSC_FLAG_44100 | A2DP_SSC_FLAG_UNLIMITED_BITRATE);
  RunTicks(50, 50);
  EXPECT_TRUE(g.payloads.empty());
  EXPECT_EQ(g.pcm_pos, 0u);
}

TEST_F(A2dpSscEncoderTest, mtu_too_small_fails_init) {
  // 100 bytes is below the 44.1 kHz frame at the lowest level (88 kbps).
  Configure(A2DP_SSC_FLAG_44100 | A2DP_SSC_FLAG_UNLIMITED_BITRATE, 100);
  EXPECT_EQ(a2dp_vendor_ssc_get_effective_frame_size(), 0);
  RunTicks(50);
  EXPECT_TRUE(g.payloads.empty());
  EXPECT_EQ(g.pcm_pos, 0u);
}

TEST_F(A2dpSscEncoderTest, mtu_equal_to_frame_size_works) {
  Configure(A2DP_SSC_FLAG_44100 | A2DP_SSC_FLAG_UNLIMITED_BITRATE, 0);
  // The frame plus the SCMS-T byte is the smallest MTU.
  uint16_t mtu = static_cast<uint16_t>(frame_bytes_ + A2DP_SSC_SCMST_HDR_LEN);
  a2dp_vendor_ssc_encoder_cleanup();
  Configure(A2DP_SSC_FLAG_44100 | A2DP_SSC_FLAG_UNLIMITED_BITRATE, mtu);
  EXPECT_EQ(a2dp_vendor_ssc_get_effective_frame_size(), mtu);
  uint64_t elapsed_us = RunTicks(100);
  ExpectNoDrift(elapsed_us);
  ExpectPacketsMatchReference();
}

TEST_F(A2dpSscEncoderTest, effective_mtu_when_peer_does_not_support_3mbps) {
  Configure(A2DP_SSC_FLAG_48000 | A2DP_SSC_FLAG_UNLIMITED_BITRATE, kPeerMtu, false);
  EXPECT_EQ(a2dp_vendor_ssc_get_effective_frame_size(), 663 /* MAX_2MBPS_AVDTP_MTU */);
}

TEST_F(A2dpSscEncoderTest, flush_drops_partial_frame) {
  Configure(A2DP_SSC_FLAG_48000 | A2DP_SSC_FLAG_UNLIMITED_BITRATE);
  g.budget_mode = true;
  g.tick_budget = 1000;
  a2dp_vendor_ssc_send_frames(kStartUs);
  ASSERT_EQ(g.pcm_pos, 1000u);
  ASSERT_TRUE(g.payloads.empty());
  a2dp_vendor_ssc_feeding_flush();
  // After the flush a whole new frame is read; the partial bytes are gone.
  g.budget_mode = false;
  uint64_t before = g.pcm_pos;
  a2dp_vendor_ssc_send_frames(kStartUs + kNominalTickUs);
  ASSERT_EQ(g.payloads.size(), 1u);
  EXPECT_EQ(g.pcm_pos - before, kPcmBytesPerFrame);
}

TEST_F(A2dpSscEncoderTest, hifi_frame_accounting_and_bytes) {
  // Default HiFi mode: 48 kHz, packed 24-bit input.
  Configure(0x3e);
  ASSERT_EQ(codec_info_[9], 0x0c);
  ASSERT_EQ(sample_rate_, 48000);
  ASSERT_EQ(bits_per_sample_, 24);
  ASSERT_EQ(bitrate_, A2DP_SSC_BITRATE_UNLIMITED);
  ASSERT_EQ(frames_per_packet_, 1u);
  ASSERT_EQ(a2dp_vendor_ssc_get_effective_frame_size(), kPeerMtu);
  uint64_t elapsed_us = RunTicks(1500);
  ASSERT_GT(g.payloads.size(), 1000u);
  ExpectNoDrift(elapsed_us);
  ExpectPacketsMatchReference();
}

TEST_F(A2dpSscEncoderTest, hifi_partial_reads_are_accumulated) {
  Configure(0x3e);
  ASSERT_EQ(bits_per_sample_, 24);
  // Reads that split 3-byte samples.
  g.max_read = 1000;
  uint64_t elapsed_us = RunTicks(500);
  ExpectNoDrift(elapsed_us);
  ExpectPacketsMatchReference();
}

TEST_F(A2dpSscEncoderTest, uhq_one_frame_per_packet) {
  Configure(0x3e, 1012, true, A2DP_SSC_UHQ_ON);
  ASSERT_EQ(codec_info_[9], 0x0a);
  ASSERT_EQ(sample_rate_, 96000);
  ASSERT_EQ(bits_per_sample_, 32);
  ASSERT_EQ(bitrate_, A2DP_SSC_UHQ_BITRATE_HIGH);
  ASSERT_EQ(frame_bytes_, 660);
  ASSERT_EQ(frames_per_packet_, 1u);
  ASSERT_EQ(a2dp_vendor_ssc_get_effective_frame_size(), 1012);
  uint64_t elapsed_us = RunTicks(1500);
  ASSERT_GT(g.payloads.size(), 3000u);
  ExpectNoDrift(elapsed_us);
  ExpectPacketsMatchReference();
}

TEST_F(A2dpSscEncoderTest, uhq_two_frames_per_packet_when_high_packet_does_not_fit) {
  // The mid level packet (2 x 330) is as large as the high one (1 x 660), so
  // an MTU without room for 660 bytes starts at the low level.
  Configure(0x3e, 600, true, A2DP_SSC_UHQ_ON);
  ASSERT_EQ(a2dp_vendor_ssc_get_effective_frame_size(), 600);
  ASSERT_EQ(sample_rate_, 96000);
  ASSERT_EQ(bits_per_sample_, 32);
  ASSERT_EQ(bitrate_, A2DP_SSC_UHQ_BITRATE_LOW);
  ASSERT_EQ(frame_bytes_, 174);
  ASSERT_EQ(frames_per_packet_, 2u);
  uint64_t elapsed_us = RunTicks(1500);
  ASSERT_GT(g.payloads.size(), 1500u);
  ExpectNoDrift(elapsed_us);
  ExpectPacketsMatchReference();
}

TEST_F(A2dpSscEncoderTest, uhq_starts_at_high_bitrate_on_2mbps_mtu) {
  // EDR without 3 Mbps: the effective MTU is 663. The 660-byte frame of the
  // high bitrate and the SCMS-T byte fit it.
  Configure(0x3e, kPeerMtu, false, A2DP_SSC_UHQ_ON);
  ASSERT_EQ(a2dp_vendor_ssc_get_effective_frame_size(), 663 /* MAX_2MBPS_AVDTP_MTU */);
  ASSERT_EQ(bitrate_, A2DP_SSC_UHQ_BITRATE_HIGH);
  ASSERT_EQ(frame_bytes_, 660);
  ASSERT_EQ(frames_per_packet_, 1u);
  uint64_t elapsed_us = RunTicks(500);
  ASSERT_GT(g.payloads.size(), 1000u);
  ExpectNoDrift(elapsed_us);
  ExpectPacketsMatchReference();
  for (size_t k = 0; k < g.payloads.size(); k++) {
    ASSERT_EQ(g.payloads[k].size(), 660u) << "packet " << k;
  }
}

TEST_F(A2dpSscEncoderTest, uhq_two_frames_per_packet_partial_reads) {
  Configure(0x3e, 600, false, A2DP_SSC_UHQ_ON);
  ASSERT_EQ(a2dp_vendor_ssc_get_effective_frame_size(), 600);
  ASSERT_EQ(bitrate_, A2DP_SSC_UHQ_BITRATE_LOW);
  ASSERT_EQ(frames_per_packet_, 2u);
  g.max_read = 1000;
  uint64_t elapsed_us = RunTicks(500);
  ExpectNoDrift(elapsed_us);
  ExpectPacketsMatchReference();
}

TEST_F(A2dpSscEncoderTest, uhq_packet_larger_than_mtu_starts_at_lowest_level) {
  // Two 330-byte frames need 661 bytes with the SCMS-T byte: not even the mid
  // bitrate fits an MTU of 659. The 152 kbps packet of two 174-byte frames does.
  Configure(0x3e, 659, true, A2DP_SSC_UHQ_ON);
  ASSERT_EQ(a2dp_vendor_ssc_get_effective_frame_size(), 659);
  bitrate_ = A2DP_SSC_UHQ_BITRATE_LOW;
  frame_bytes_ = ssc_encoder_frame_bytes(sample_rate_, bitrate_);
  ASSERT_EQ(frame_bytes_ * 2, 348);
  ASSERT_EQ(frames_per_packet_, 2u);
  uint64_t elapsed_us = RunTicks(500);
  ASSERT_GT(g.payloads.size(), 500u);
  ExpectNoDrift(elapsed_us);
  ExpectPacketsMatchReference();
  for (size_t k = 0; k < g.payloads.size(); k++) {
    ASSERT_EQ(g.payloads[k].size(), 348u) << "packet " << k;
  }
}

TEST_F(A2dpSscEncoderTest, uhq_mtu_below_lowest_level_fails_init) {
  // The lowest level is two 174-byte frames plus the SCMS-T byte.
  Configure(0x3e, 348, true, A2DP_SSC_UHQ_ON);
  EXPECT_EQ(a2dp_vendor_ssc_get_effective_frame_size(), 0);
  RunTicks(50);
  EXPECT_TRUE(g.payloads.empty());
  EXPECT_EQ(g.pcm_pos, 0u);

  a2dp_vendor_ssc_encoder_cleanup();
  Configure(0x3e, 349, true, A2DP_SSC_UHQ_ON);
  EXPECT_EQ(a2dp_vendor_ssc_get_effective_frame_size(), 349);
  bitrate_ = A2DP_SSC_UHQ_BITRATE_LOW;
  frame_bytes_ = ssc_encoder_frame_bytes(sample_rate_, bitrate_);
  uint64_t elapsed_us = RunTicks(100);
  ASSERT_GT(g.payloads.size(), 100u);
  ExpectNoDrift(elapsed_us);
  ExpectPacketsMatchReference();
}

TEST_F(A2dpSscEncoderTest, mtu_without_room_for_scmst_byte) {
  // 660 bytes of UHQ frames (two 330-byte frames) fill an MTU of 660 with no
  // room for the SCMS-T byte: the session starts one level lower. One byte
  // more and the 660-byte frame of the high bitrate fits.
  Configure(0x3e, 660, true, A2DP_SSC_UHQ_ON);
  ASSERT_EQ(a2dp_vendor_ssc_get_effective_frame_size(), 660);
  bitrate_ = A2DP_SSC_UHQ_BITRATE_LOW;
  frame_bytes_ = ssc_encoder_frame_bytes(sample_rate_, bitrate_);
  RunTicks(100);
  ASSERT_FALSE(g.payloads.empty());
  for (size_t k = 0; k < g.payloads.size(); k++) {
    ASSERT_EQ(g.payloads[k].size(), 348u) << "packet " << k;
  }
  ExpectPacketsMatchReference();

  a2dp_vendor_ssc_encoder_cleanup();
  g = Capture();
  Configure(0x3e, 660 + A2DP_SSC_SCMST_HDR_LEN, true, A2DP_SSC_UHQ_ON);
  ASSERT_EQ(bitrate_, A2DP_SSC_UHQ_BITRATE_HIGH);
  ASSERT_EQ(frames_per_packet_, 1u);
  RunTicks(100);
  ASSERT_FALSE(g.payloads.empty());
  for (size_t k = 0; k < g.payloads.size(); k++) {
    ASSERT_EQ(g.payloads[k].size(), 660u) << "packet " << k;
    ASSERT_LE(g.payloads[k].size() + A2DP_SSC_SCMST_HDR_LEN, 661u);
  }
  ExpectPacketsMatchReference();

  // A single 192 kbps frame of the 44.1 kHz mode leaves no room for the byte,
  // so the encoder starts one level lower.
  a2dp_vendor_ssc_encoder_cleanup();
  g = Capture();
  Configure(A2DP_SSC_FLAG_44100 | A2DP_SSC_FLAG_UNLIMITED_BITRATE, 0);
  uint16_t mtu = static_cast<uint16_t>(frame_bytes_);
  a2dp_vendor_ssc_encoder_cleanup();
  g = Capture();
  Configure(A2DP_SSC_FLAG_44100 | A2DP_SSC_FLAG_UNLIMITED_BITRATE, mtu);
  ASSERT_GT(a2dp_vendor_ssc_get_effective_frame_size(), 0);
  RunTicks(50);
  ASSERT_FALSE(g.payloads.empty());
  for (size_t k = 0; k < g.payloads.size(); k++) {
    ASSERT_LE(g.payloads[k].size() + A2DP_SSC_SCMST_HDR_LEN, mtu) << "packet " << k;
  }
}

TEST_F(A2dpSscEncoderTest, bit_depth_mismatch_fails_init) {
  Negotiate(0x3e);
  ASSERT_EQ(bits_per_sample_, 24);
  // The audio path would deliver 16-bit PCM for a HiFi configuration.
  codec_config_->SetBitsPerSample(BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16);
  Start();
  EXPECT_EQ(a2dp_vendor_ssc_get_effective_frame_size(), 0);
  RunTicks(50);
  EXPECT_TRUE(g.payloads.empty());
  EXPECT_EQ(g.pcm_pos, 0u);
}

TEST_F(A2dpSscEncoderTest, abr_sustained_high_queue_steps_down) {
  Configure(A2DP_SSC_FLAG_48000 | A2DP_SSC_FLAG_UNLIMITED_BITRATE);
  g.frames_per_packet = 0;
  ASSERT_EQ(AbrTicks(1, 0), A2DP_SSC_BITRATE_UNLIMITED);
  // Two and three 18 ms packets reach the high depth, not the critical one.
  ASSERT_EQ(AbrTicks(A2DP_SSC_ABR_STEP_DOWN_TICKS - 1, 2), A2DP_SSC_BITRATE_UNLIMITED);
  EXPECT_EQ(AbrTicks(1, 2), A2DP_SSC_BITRATE_LIMITED);
  EXPECT_EQ(AbrTicks(A2DP_SSC_ABR_STEP_DOWN_TICKS - 1, 3), A2DP_SSC_BITRATE_LIMITED);
  EXPECT_EQ(AbrTicks(1, 3), A2DP_SSC_BITRATE_REDUCED);
  EXPECT_EQ(AbrTicks(4 * A2DP_SSC_ABR_STEP_DOWN_TICKS, 3), A2DP_SSC_BITRATE_REDUCED);
  ExpectAbrPacketsMatchReference();
}

TEST_F(A2dpSscEncoderTest, abr_short_spike_does_not_step_down) {
  Configure(A2DP_SSC_FLAG_48000 | A2DP_SSC_FLAG_UNLIMITED_BITRATE);
  g.frames_per_packet = 0;
  for (int i = 0; i < 20; i++) {
    ASSERT_EQ(AbrTicks(A2DP_SSC_ABR_STEP_DOWN_TICKS - 1, 3), A2DP_SSC_BITRATE_UNLIMITED);
    // One packet is below the high depth and restarts the count.
    ASSERT_EQ(AbrTicks(1, 1), A2DP_SSC_BITRATE_UNLIMITED);
  }
  ExpectAbrPacketsMatchReference();
}

TEST_F(A2dpSscEncoderTest, abr_critical_depth_drops_to_lowest) {
  Configure(A2DP_SSC_FLAG_48000 | A2DP_SSC_FLAG_UNLIMITED_BITRATE);
  g.frames_per_packet = 0;
  ASSERT_EQ(AbrTicks(5, 0), A2DP_SSC_BITRATE_UNLIMITED);
  // Four 18 ms packets reach the critical depth.
  EXPECT_EQ(AbrTicks(1, 4), A2DP_SSC_BITRATE_REDUCED);
  ExpectAbrPacketsMatchReference();
}

TEST_F(A2dpSscEncoderTest, abr_low_queue_steps_up_after_m_ticks) {
  Configure(A2DP_SSC_FLAG_48000 | A2DP_SSC_FLAG_UNLIMITED_BITRATE);
  g.frames_per_packet = 0;
  ASSERT_EQ(AbrTicks(1, 4), A2DP_SSC_BITRATE_REDUCED);
  ASSERT_EQ(AbrTicks(A2DP_SSC_ABR_STEP_UP_TICKS - 1, 0), A2DP_SSC_BITRATE_REDUCED);
  // A queued packet restarts the count.
  ASSERT_EQ(AbrTicks(1, 1), A2DP_SSC_BITRATE_REDUCED);
  ASSERT_EQ(AbrTicks(A2DP_SSC_ABR_STEP_UP_TICKS - 1, 0), A2DP_SSC_BITRATE_REDUCED);
  EXPECT_EQ(AbrTicks(1, 0), A2DP_SSC_BITRATE_LIMITED);
  EXPECT_EQ(AbrTicks(A2DP_SSC_ABR_STEP_UP_TICKS - 1, 0), A2DP_SSC_BITRATE_LIMITED);
  EXPECT_EQ(AbrTicks(1, 0), A2DP_SSC_BITRATE_UNLIMITED);
  // The start level is the top level.
  EXPECT_EQ(AbrTicks(2 * A2DP_SSC_ABR_STEP_UP_TICKS, 0), A2DP_SSC_BITRATE_UNLIMITED);
  ExpectAbrPacketsMatchReference();
}

TEST_F(A2dpSscEncoderTest, uhq_abr_frames_per_packet_follow_level) {
  Configure(0x3e, 1012, true, A2DP_SSC_UHQ_ON);
  ASSERT_EQ(bitrate_, A2DP_SSC_UHQ_BITRATE_HIGH);
  g.frames_per_packet = 0;
  ASSERT_EQ(AbrTicks(1, 0), A2DP_SSC_UHQ_BITRATE_HIGH);
  // The high depth is four 9 ms packets at 584 kbps, two 18 ms packets below.
  ASSERT_EQ(AbrTicks(A2DP_SSC_ABR_STEP_DOWN_TICKS, 4), A2DP_SSC_UHQ_BITRATE_MID);
  ASSERT_EQ(AbrTicks(A2DP_SSC_ABR_STEP_DOWN_TICKS, 2), A2DP_SSC_UHQ_BITRATE_LOW);
  ASSERT_EQ(AbrTicks(A2DP_SSC_ABR_STEP_UP_TICKS, 0), A2DP_SSC_UHQ_BITRATE_MID);
  ASSERT_EQ(AbrTicks(A2DP_SSC_ABR_STEP_UP_TICKS, 0), A2DP_SSC_UHQ_BITRATE_HIGH);
  size_t mid_packets = 0;
  size_t high_packets = 0;
  for (size_t k = 0; k < g.payloads.size(); k++) {
    if (PacketBitrate(k) == A2DP_SSC_UHQ_BITRATE_MID) {
      mid_packets++;
      EXPECT_EQ(g.packet_frames[k], 2u) << "packet " << k;
      EXPECT_EQ(g.payloads[k].size(), 660u) << "packet " << k;
    } else if (PacketBitrate(k) == A2DP_SSC_UHQ_BITRATE_HIGH) {
      high_packets++;
      EXPECT_EQ(g.packet_frames[k], 1u) << "packet " << k;
      EXPECT_EQ(g.payloads[k].size(), 660u) << "packet " << k;
    }
  }
  EXPECT_GT(mid_packets, 0u);
  EXPECT_GT(high_packets, 0u);
  ExpectAbrPacketsMatchReference();
}

TEST_F(A2dpSscEncoderTest, extreme_queue_and_elapsed_time_are_bounded) {
  Configure(0x3e, 661, true, A2DP_SSC_UHQ_ON);
  g.frames_per_packet = 0;
  a2dp_vendor_ssc_set_transmit_queue_length(SIZE_MAX / 2 + 1);
  a2dp_vendor_ssc_send_frames(kStartUs);
  ASSERT_EQ(g.payloads.size(), 1u);
  ASSERT_EQ(PacketBitrate(0), 152000);
  a2dp_vendor_ssc_send_frames(kStartUs + (UINT64_C(1) << 63));
  EXPECT_EQ(g.payloads.size(), 5u);
  EXPECT_GT(a2dp_vendor_ssc_get_owed_dropped_frames(), 0u);
  ExpectAbrPacketsMatchReference();
}

TEST_F(A2dpSscEncoderTest, uhq_abr_respects_effective_payload_on_recovery) {
  for (uint16_t mtu : {660, 661, 663, 679}) {
    SCOPED_TRACE(mtu);
    g = Capture();
    Configure(0x3e, mtu, true, A2DP_SSC_UHQ_ON);
    g.frames_per_packet = 0;
    const bool fits_high = mtu >= 661;
    const int start = fits_high ? 584000 : 152000;
    ASSERT_EQ(AbrTicks(1, 0), start);
    ASSERT_EQ(AbrTicks(1, 8), 152000);
    ASSERT_EQ(g.packet_frames.back(), 2u);
    ASSERT_EQ(AbrTicks(A2DP_SSC_ABR_STEP_UP_TICKS, 0), fits_high ? 291000 : 152000);
    ASSERT_EQ(g.packet_frames.back(), 2u);
    ASSERT_EQ(AbrTicks(A2DP_SSC_ABR_STEP_UP_TICKS, 0), start);
    ASSERT_EQ(g.packet_frames.back(), fits_high ? 1u : 2u);
    EXPECT_EQ(g.bad_packets, 0u);
    for (const auto& payload : g.payloads) {
      EXPECT_LE(payload.size() + A2DP_SSC_SCMST_HDR_LEN, mtu);
    }
  }
}

TEST_F(A2dpSscEncoderTest, uhq_abr_finishes_partial_packet_before_switching) {
  Configure(0x3e, 661, true, A2DP_SSC_UHQ_ON);
  g.frames_per_packet = 0;
  g.budget_mode = true;
  g.tick_budget = PcmBytesPerFrame() / 2;
  a2dp_vendor_ssc_send_frames(kStartUs);
  ASSERT_TRUE(g.payloads.empty());
  g.budget_mode = false;
  a2dp_vendor_ssc_set_transmit_queue_length(8);
  a2dp_vendor_ssc_send_frames(kStartUs + kNominalTickUs);
  ASSERT_EQ(g.payloads.size(), 2u);
  EXPECT_EQ(PacketBitrate(0), 584000);
  EXPECT_EQ(PacketBitrate(1), 152000);
  ExpectAbrPacketsMatchReference();
}

TEST_F(A2dpSscEncoderTest, abr_reset_and_flush_return_to_start_level) {
  Configure(A2DP_SSC_FLAG_48000 | A2DP_SSC_FLAG_UNLIMITED_BITRATE);
  g.frames_per_packet = 0;
  ASSERT_EQ(AbrTicks(1, 4), A2DP_SSC_BITRATE_REDUCED);
  a2dp_vendor_ssc_feeding_reset();
  EXPECT_EQ(AbrTicks(1, 0), A2DP_SSC_BITRATE_UNLIMITED);
  ASSERT_EQ(AbrTicks(1, 4), A2DP_SSC_BITRATE_REDUCED);
  a2dp_vendor_ssc_feeding_flush();
  EXPECT_EQ(AbrTicks(1, 0), A2DP_SSC_BITRATE_UNLIMITED);
  // The step-down count restarts too.
  ASSERT_EQ(AbrTicks(A2DP_SSC_ABR_STEP_DOWN_TICKS - 1, 2), A2DP_SSC_BITRATE_UNLIMITED);
  a2dp_vendor_ssc_feeding_flush();
  EXPECT_EQ(AbrTicks(A2DP_SSC_ABR_STEP_DOWN_TICKS - 1, 2), A2DP_SSC_BITRATE_UNLIMITED);
  EXPECT_EQ(AbrTicks(1, 2), A2DP_SSC_BITRATE_LIMITED);
  ExpectAbrPacketsMatchReference();
}

TEST_F(A2dpSscEncoderTest, peer_configuration_keeps_selectable_capability) {
  Negotiate(0x3e);
  const btav_a2dp_codec_config_t capability = codec_config_->getCodecSelectableCapability();
  ASSERT_TRUE(capability.sample_rate & BTAV_A2DP_CODEC_SAMPLE_RATE_96000);
  ASSERT_TRUE(capability.bits_per_sample & BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32);

  // The sink configures HiFi (0x0c: HiFi, unlimited bitrate): the selectable
  // capability still comes from the 0x3e capability.
  uint8_t peer_config[AVDT_CODEC_SIZE];
  FillSscCapability(peer_config, 0x0c);
  uint8_t result[AVDT_CODEC_SIZE];
  memset(result, 0, sizeof(result));
  ASSERT_EQ(codec_config_->setCodecConfig(peer_config, false /* is_capability */, result),
            A2DP_SUCCESS);
  EXPECT_EQ(A2DP_VendorGetTrackSampleRateSsc(result), 48000);
  EXPECT_EQ(A2DP_VendorGetTrackBitsPerSampleSsc(result), 24);
  const btav_a2dp_codec_config_t after = codec_config_->getCodecSelectableCapability();
  EXPECT_EQ(after.sample_rate, capability.sample_rate);
  EXPECT_EQ(after.bits_per_sample, capability.bits_per_sample);
  EXPECT_TRUE(after.sample_rate & BTAV_A2DP_CODEC_SAMPLE_RATE_96000);
  EXPECT_TRUE(after.bits_per_sample & BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32);
}

TEST_F(A2dpSscEncoderTest, peer_configuration_without_capability_sets_selectable_capability) {
  codec_config_ = std::make_unique<SscSourceForTest>();
  uint8_t peer_config[AVDT_CODEC_SIZE];
  FillSscCapability(peer_config, 0x0c);
  uint8_t result[AVDT_CODEC_SIZE];
  memset(result, 0, sizeof(result));
  ASSERT_EQ(codec_config_->setCodecConfig(peer_config, false /* is_capability */, result),
            A2DP_SUCCESS);
  const btav_a2dp_codec_config_t selectable = codec_config_->getCodecSelectableCapability();
  EXPECT_EQ(selectable.sample_rate, BTAV_A2DP_CODEC_SAMPLE_RATE_48000);
  EXPECT_FALSE(selectable.bits_per_sample & BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32);
}
