/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "bluetooth-a2dp"

#include "stack/include/a2dp_vendor_ssc_encoder.h"

#include <bluetooth/log.h>
#include <inttypes.h>
#include <ssc_encoder.h>
#include <stdio.h>
#include <string.h>

#include <cstddef>
#include <cstdint>

#include "common/time_util.h"
#include "internal_include/bt_target.h"
#include "osi/include/allocator.h"
#include "stack/include/a2dp_codec_api.h"
#include "stack/include/a2dp_vendor_ssc.h"
#include "stack/include/a2dp_vendor_ssc_constants.h"
#include "stack/include/avdt_api.h"
#include "stack/include/bt_hdr.h"

//
// Encoder for SSC Source Codec
//

// Encoder tick, every mode.
#define A2DP_SSC_ENCODER_INTERVAL_MS 20

// Interleaved samples (all channels) in one SSC frame.
#define A2DP_SSC_PCM_SAMPLES_PER_FRAME (A2DP_SSC_SAMPLES_PER_FRAME * A2DP_SSC_CHANNEL_COUNT)
// Largest PCM input of one SSC frame: the 32-bit container of UHQ v2.
#define A2DP_SSC_MAX_PCM_BYTES_PER_FRAME \
  (A2DP_SSC_PCM_SAMPLES_PER_FRAME * (A2DP_SSC_UHQ_BITS_PER_SAMPLE / 8))

// One frame time expressed in sample-microseconds: a frame is due each time
// elapsed_us * sample_rate grows by this amount.
static constexpr uint64_t kSscFrameSampleUs = (uint64_t)A2DP_SSC_SAMPLES_PER_FRAME * 1000000;

using namespace bluetooth;

static_assert(A2DP_SSC_SAMPLES_PER_FRAME == SSC_ENC_FRAME_SAMPLES,
              "SSC frame length does not match the encoder library");

// Bitrate ladders, lowest first. A session uses the levels up to its start
// bitrate.
#define A2DP_SSC_MAX_LEVELS 3
static const int kSscBitrateLadder[A2DP_SSC_MAX_LEVELS] = {
        A2DP_SSC_BITRATE_REDUCED, A2DP_SSC_BITRATE_LIMITED, A2DP_SSC_BITRATE_UNLIMITED};
static const int kSscUhqBitrateLadder[A2DP_SSC_MAX_LEVELS] = {
        A2DP_SSC_UHQ_BITRATE_LOW, A2DP_SSC_UHQ_BITRATE_MID, A2DP_SSC_UHQ_BITRATE_HIGH};

typedef struct {
  int bitrate;
  int frame_bytes;
  size_t frames_per_packet;
} tA2DP_SSC_LEVEL;

typedef struct {
  uint64_t session_start_us;
  size_t bitrate_level_changes;

  size_t media_read_total_expected_packets;
  size_t media_read_total_dropped_packets;
  size_t media_read_total_encoded_frames;
  size_t media_read_total_encode_errors;
  size_t media_read_total_underflow_count;
  // Owed time dropped by the catch-up cap, in sample-microseconds.
  uint64_t media_read_total_owed_dropped_sample_us;

  size_t media_read_total_expected_reads_count;
  size_t media_read_total_expected_read_bytes;
  size_t media_read_total_actual_reads_count;
  size_t media_read_total_actual_read_bytes;
} a2dp_ssc_encoder_stats_t;

typedef struct {
  // Owed time not yet turned into frames, in sample-microseconds.
  uint64_t sample_us_remainder;
  uint64_t last_frame_us;
  // PCM bytes of the next packet already read.
  uint32_t pcm_fill;
  alignas(int32_t) uint8_t pcm[A2DP_SSC_MAX_FRAMES_PER_PACKET * A2DP_SSC_MAX_PCM_BYTES_PER_FRAME];
} tA2DP_SSC_FEEDING_STATE;

typedef struct {
  a2dp_source_read_callback_t read_callback;
  a2dp_source_enqueue_callback_t enqueue_callback;
  tA2DP_ENCODER_INIT_PEER_PARAMS peer_params;
  uint16_t TxAaMtuSize;
  size_t TxQueueLength;
  uint32_t timestamp;  // Timestamp for the A2DP frames

  ssc_encoder* ssc_handle;
  bool configured;             // True if the encoder can send frames
  bool not_configured_logged;  // Rate limit for send_frames on a failed init

  uint32_t sample_rate;
  int bits_per_sample;           // PCM input: 16 (s16), 24 (packed) or 32
  uint32_t pcm_bytes_per_frame;  // PCM input of one frame
  // Bitrate ladder, lowest first; the top level is the start level.
  tA2DP_SSC_LEVEL levels[A2DP_SSC_MAX_LEVELS];
  size_t num_levels;
  size_t level;         // level of the frames being encoded
  size_t target_level;  // level chosen from the queue, applied at a packet boundary
  uint32_t high_queue_ticks;
  uint32_t low_queue_ticks;
  // Parameters of |level|.
  int bitrate;
  int frame_bytes;
  size_t frames_per_packet;

  // Input of ssc_encode_s32() for 24- and 32-bit PCM.
  int32_t pcm_s32[A2DP_SSC_PCM_SAMPLES_PER_FRAME];

  tA2DP_SSC_FEEDING_STATE feeding_state;
  a2dp_ssc_encoder_stats_t stats;
} tA2DP_SSC_ENCODER_CB;

static tA2DP_SSC_ENCODER_CB a2dp_ssc_encoder_cb;

static bool a2dp_ssc_encoder_update(A2dpCodecConfig* a2dp_codec_config);
static size_t a2dp_ssc_get_num_frames(uint64_t timestamp_us);
static void a2dp_ssc_encode_frames(size_t nb_frame);
static bool a2dp_ssc_read_feeding(uint32_t packet_pcm_bytes);
static uint16_t adjust_effective_mtu(const tA2DP_ENCODER_INIT_PEER_PARAMS& peer_params);
static int a2dp_ssc_max_payload(void);
static void a2dp_ssc_load_level(size_t level);
static void a2dp_ssc_abr_reset(void);
static void a2dp_ssc_abr_update(void);
static void a2dp_ssc_abr_apply(void);

static void a2dp_ssc_destroy_handle(void) {
  if (a2dp_ssc_encoder_cb.ssc_handle != nullptr) {
    ssc_encoder_destroy(a2dp_ssc_encoder_cb.ssc_handle);
    a2dp_ssc_encoder_cb.ssc_handle = nullptr;
  }
  a2dp_ssc_encoder_cb.configured = false;
}

void a2dp_vendor_ssc_encoder_init(const tA2DP_ENCODER_INIT_PEER_PARAMS* p_peer_params,
                                  A2dpCodecConfig* a2dp_codec_config,
                                  a2dp_source_read_callback_t read_callback,
                                  a2dp_source_enqueue_callback_t enqueue_callback) {
  a2dp_ssc_destroy_handle();
  memset(&a2dp_ssc_encoder_cb, 0, sizeof(a2dp_ssc_encoder_cb));

  if (p_peer_params == nullptr || a2dp_codec_config == nullptr || read_callback == nullptr ||
      enqueue_callback == nullptr) {
    log::error("Cannot initialize the SSC encoder: null input");
    return;
  }

  a2dp_ssc_encoder_cb.stats.session_start_us = bluetooth::common::time_get_os_boottime_us();
  a2dp_ssc_encoder_cb.read_callback = read_callback;
  a2dp_ssc_encoder_cb.enqueue_callback = enqueue_callback;
  a2dp_ssc_encoder_cb.peer_params = *p_peer_params;
  a2dp_ssc_encoder_cb.timestamp = 0;

  if (!a2dp_ssc_encoder_update(a2dp_codec_config)) {
    a2dp_ssc_destroy_handle();
    a2dp_ssc_encoder_cb.TxAaMtuSize = 0;
    log::error("SSC encoder is not configured: no audio is sent in this session");
    return;
  }
  a2dp_ssc_encoder_cb.configured = true;
  a2dp_vendor_ssc_feeding_reset();
}

// Reads the session parameters, checks them against the peer MTU and creates
// the encoder. Returns false and logs the reason if the session cannot run.
static bool a2dp_ssc_encoder_update(A2dpCodecConfig* a2dp_codec_config) {
  uint8_t codec_info[AVDT_CODEC_SIZE];
  if (!a2dp_codec_config->copyOutOtaCodecConfig(codec_info)) {
    log::error("Cannot update the codec encoder for {}: invalid codec config",
               a2dp_codec_config->name());
    return false;
  }

  int sample_rate = A2DP_VendorGetTrackSampleRateSsc(codec_info);
  int channel_count = A2DP_VendorGetTrackChannelCountSsc(codec_info);
  int mode_bits_per_sample = A2DP_VendorGetTrackBitsPerSampleSsc(codec_info);
  int bits_per_sample = a2dp_codec_config->getAudioBitsPerSample();
  int bitrate = a2dp_codec_config->getTrackBitRate();
  log::info("sample_rate={} bits_per_sample={} channel_count={} bitrate={}", sample_rate,
            bits_per_sample, channel_count, bitrate);

  if (sample_rate != 44100 && sample_rate != 48000 && sample_rate != A2DP_SSC_UHQ_SAMPLE_RATE) {
    log::error("Unsupported SSC sample rate {}", sample_rate);
    return false;
  }
  // PCM input: s16 for 44.1 / 48 kHz, packed 24-bit for HiFi, a 32-bit
  // container for UHQ v2.
  if ((bits_per_sample != A2DP_SSC_BITS_PER_SAMPLE &&
       bits_per_sample != A2DP_SSC_HIFI_BITS_PER_SAMPLE &&
       bits_per_sample != A2DP_SSC_UHQ_BITS_PER_SAMPLE) ||
      bits_per_sample != mode_bits_per_sample) {
    log::error("Unsupported SSC PCM bit depth {}: this mode encodes {}-bit input", bits_per_sample,
               mode_bits_per_sample);
    return false;
  }
  if (channel_count != A2DP_SSC_CHANNEL_COUNT) {
    log::error("Unsupported SSC channel count {}", channel_count);
    return false;
  }

  a2dp_ssc_encoder_cb.TxAaMtuSize = adjust_effective_mtu(a2dp_ssc_encoder_cb.peer_params);

  const bool uhq = sample_rate == A2DP_SSC_UHQ_SAMPLE_RATE;

  // The ladder runs from the lowest bitrate up to the wanted start bitrate.
  // Bitrate adaptation may pick any of its levels, so each must fit the MTU:
  // the session starts at the highest level whose packet fits, with every
  // level below it.
  const int* ladder = uhq ? kSscUhqBitrateLadder : kSscBitrateLadder;
  size_t wanted_levels = 0;
  while (wanted_levels < A2DP_SSC_MAX_LEVELS && ladder[wanted_levels] != bitrate) {
    wanted_levels++;
  }
  if (wanted_levels == A2DP_SSC_MAX_LEVELS) {
    log::error("Unsupported SSC bitrate {} at {} Hz", bitrate, sample_rate);
    return false;
  }
  wanted_levels++;

  // The peer MTU already excludes the RTP header; SSC has no payload header.
  const int max_payload = a2dp_ssc_max_payload();
  size_t num_levels = 0;
  for (size_t i = 0; i < wanted_levels; i++) {
    tA2DP_SSC_LEVEL* level = &a2dp_ssc_encoder_cb.levels[i];
    level->bitrate = ladder[i];
    level->frame_bytes = ssc_encoder_frame_bytes(sample_rate, level->bitrate);
    level->frames_per_packet = (uhq && level->bitrate != A2DP_SSC_UHQ_BITRATE_HIGH)
                                       ? A2DP_SSC_MAX_FRAMES_PER_PACKET
                                       : 1;
    if (level->frame_bytes <= 0 || level->frame_bytes > SSC_ENC_MAX_FRAME_BYTES) {
      log::error("Unsupported SSC bitrate {} at {} Hz", level->bitrate, sample_rate);
      return false;
    }

    int packet_bytes = static_cast<int>(level->frames_per_packet) * level->frame_bytes;
    log::info("MTU={} peer_mtu={} bitrate={} frame_bytes={} frames_per_packet={}",
              a2dp_ssc_encoder_cb.TxAaMtuSize, a2dp_ssc_encoder_cb.peer_params.peer_mtu,
              level->bitrate, level->frame_bytes, level->frames_per_packet);
    if (packet_bytes > max_payload) {
      log::warn("SSC packet of {} x {} bytes at {} bps does not fit the MTU of {} bytes",
                level->frames_per_packet, level->frame_bytes, level->bitrate,
                a2dp_ssc_encoder_cb.TxAaMtuSize);
      break;
    }
    num_levels++;
  }
  if (num_levels == 0) {
    log::error("No SSC bitrate at {} Hz fits the MTU of {} bytes", sample_rate,
               a2dp_ssc_encoder_cb.TxAaMtuSize);
    return false;
  }
  if (num_levels < wanted_levels) {
    log::warn("MTU {}: SSC starts at {} bps instead of {} bps", a2dp_ssc_encoder_cb.TxAaMtuSize,
              ladder[num_levels - 1], bitrate);
  }

  // 44.1 and 48 kHz share one codec mode in the library; 96 kHz has its own.
  a2dp_ssc_encoder_cb.ssc_handle = ssc_encoder_create(sample_rate);
  if (a2dp_ssc_encoder_cb.ssc_handle == nullptr) {
    log::error("Cannot create the SSC encoder for {} Hz", sample_rate);
    return false;
  }

  a2dp_ssc_encoder_cb.sample_rate = sample_rate;
  a2dp_ssc_encoder_cb.bits_per_sample = bits_per_sample;
  a2dp_ssc_encoder_cb.pcm_bytes_per_frame =
          A2DP_SSC_PCM_SAMPLES_PER_FRAME * static_cast<uint32_t>(bits_per_sample / 8);
  a2dp_ssc_encoder_cb.num_levels = num_levels;
  a2dp_ssc_encoder_cb.target_level = num_levels - 1;
  a2dp_ssc_load_level(num_levels - 1);
  return true;
}

void a2dp_vendor_ssc_encoder_cleanup(void) {
  a2dp_ssc_destroy_handle();
  memset(&a2dp_ssc_encoder_cb, 0, sizeof(a2dp_ssc_encoder_cb));
}

void a2dp_vendor_ssc_feeding_reset(void) {
  memset(&a2dp_ssc_encoder_cb.feeding_state, 0, sizeof(a2dp_ssc_encoder_cb.feeding_state));
  a2dp_ssc_abr_reset();
  log::info("PCM bytes {} per frame, {} frames per packet, {} ms tick",
            a2dp_ssc_encoder_cb.pcm_bytes_per_frame, a2dp_ssc_encoder_cb.frames_per_packet,
            A2DP_SSC_ENCODER_INTERVAL_MS);
}

void a2dp_vendor_ssc_feeding_flush(void) {
  memset(&a2dp_ssc_encoder_cb.feeding_state, 0, sizeof(a2dp_ssc_encoder_cb.feeding_state));
  a2dp_ssc_abr_reset();
}

// Largest payload of a media packet: the MTU less the codec payload header and
// the SCMS-T byte the media path may put in front of the payload.
static int a2dp_ssc_max_payload(void) {
  return static_cast<int>(a2dp_ssc_encoder_cb.TxAaMtuSize) - A2DP_SSC_MPL_HDR_LEN -
         A2DP_SSC_SCMST_HDR_LEN;
}

// Makes |level| the level of the frames encoded from now on.
static void a2dp_ssc_load_level(size_t level) {
  const tA2DP_SSC_LEVEL* l = &a2dp_ssc_encoder_cb.levels[level];
  a2dp_ssc_encoder_cb.level = level;
  a2dp_ssc_encoder_cb.bitrate = l->bitrate;
  a2dp_ssc_encoder_cb.frame_bytes = l->frame_bytes;
  a2dp_ssc_encoder_cb.frames_per_packet = l->frames_per_packet;
}

// Applies the target level. Call only at a packet boundary: the PCM of a
// partial packet was read for the frames per packet of the current level.
static void a2dp_ssc_abr_apply(void) {
  tA2DP_SSC_ENCODER_CB* cb = &a2dp_ssc_encoder_cb;
  if (cb->target_level == cb->level) {
    return;
  }
  const tA2DP_SSC_LEVEL* l = &cb->levels[cb->target_level];
  log::info("SSC bitrate {} -> {} bps, {} frames per packet, transmit queue {}", cb->bitrate,
            l->bitrate, l->frames_per_packet, cb->TxQueueLength);
  cb->stats.bitrate_level_changes++;
  a2dp_ssc_load_level(cb->target_level);
}

// Returns to the start level. The feeding state must be empty.
static void a2dp_ssc_abr_reset(void) {
  tA2DP_SSC_ENCODER_CB* cb = &a2dp_ssc_encoder_cb;
  if (cb->num_levels == 0) {
    return;
  }
  cb->target_level = cb->num_levels - 1;
  cb->high_queue_ticks = 0;
  cb->low_queue_ticks = 0;
  a2dp_ssc_abr_apply();
}

// True when |queue_length| packets of the current level hold at least
// |audio_us| of audio.
static bool a2dp_ssc_queue_holds(size_t queue_length, uint64_t audio_us) {
  const uint64_t packet_sample_us = a2dp_ssc_encoder_cb.frames_per_packet * kSscFrameSampleUs;
  const uint64_t threshold = audio_us * a2dp_ssc_encoder_cb.sample_rate;
  return queue_length >= (threshold + packet_sample_us - 1) / packet_sample_us;
}

// Chooses the target level from the transmit queue length of this tick.
static void a2dp_ssc_abr_update(void) {
  tA2DP_SSC_ENCODER_CB* cb = &a2dp_ssc_encoder_cb;
  const size_t queue_length = cb->TxQueueLength;

  if (a2dp_ssc_queue_holds(queue_length, A2DP_SSC_ABR_CRITICAL_QUEUE_US)) {
    cb->target_level = 0;
    cb->high_queue_ticks = 0;
    cb->low_queue_ticks = 0;
  } else if (a2dp_ssc_queue_holds(queue_length, A2DP_SSC_ABR_HIGH_QUEUE_US)) {
    cb->low_queue_ticks = 0;
    if (++cb->high_queue_ticks >= A2DP_SSC_ABR_STEP_DOWN_TICKS) {
      cb->high_queue_ticks = 0;
      if (cb->target_level > 0) {
        cb->target_level--;
      }
    }
  } else if (queue_length <= A2DP_SSC_ABR_LOW_QUEUE_PACKETS) {
    cb->high_queue_ticks = 0;
    if (++cb->low_queue_ticks >= A2DP_SSC_ABR_STEP_UP_TICKS) {
      cb->low_queue_ticks = 0;
      if (cb->target_level + 1 < cb->num_levels) {
        cb->target_level++;
      }
    }
  } else {
    cb->high_queue_ticks = 0;
    cb->low_queue_ticks = 0;
  }
}

uint64_t a2dp_vendor_ssc_get_encoder_interval_ms(void) { return A2DP_SSC_ENCODER_INTERVAL_MS; }

int a2dp_vendor_ssc_get_effective_frame_size() { return a2dp_ssc_encoder_cb.TxAaMtuSize; }

void a2dp_vendor_ssc_send_frames(uint64_t timestamp_us) {
  if (!a2dp_ssc_encoder_cb.configured) {
    if (!a2dp_ssc_encoder_cb.not_configured_logged) {
      log::error("SSC encoder is not configured: not sending frames");
      a2dp_ssc_encoder_cb.not_configured_logged = true;
    }
    return;
  }

  a2dp_ssc_abr_update();
  size_t nb_frame = a2dp_ssc_get_num_frames(timestamp_us);
  log::debug("Sending {} frames", nb_frame);
  if (nb_frame == 0) {
    return;
  }
  a2dp_ssc_encode_frames(nb_frame);
}

// Returns the number of whole frames due since the previous tick. The time
// that does not make a whole frame stays in |sample_us_remainder|, so the
// frame count follows the elapsed time exactly over any number of ticks.
static size_t a2dp_ssc_get_num_frames(uint64_t timestamp_us) {
  tA2DP_SSC_FEEDING_STATE* state = &a2dp_ssc_encoder_cb.feeding_state;

  uint64_t us_this_tick = A2DP_SSC_ENCODER_INTERVAL_MS * 1000;
  if (state->last_frame_us != 0) {
    us_this_tick = timestamp_us > state->last_frame_us ? timestamp_us - state->last_frame_us : 0;
  }
  state->last_frame_us = timestamp_us;

  const uint64_t rate = a2dp_ssc_encoder_cb.sample_rate;
  const uint64_t room = UINT64_MAX - state->sample_us_remainder;
  state->sample_us_remainder += us_this_tick > room / rate ? room : us_this_tick * rate;
  // After a starvation the owed time is capped: the backlog beyond the cap is
  // dropped, not encoded in one tick.
  const uint64_t max_owed = static_cast<uint64_t>(A2DP_SSC_MAX_OWED_MS) * 1000 *
                            a2dp_ssc_encoder_cb.sample_rate;
  if (state->sample_us_remainder > max_owed) {
    auto& dropped = a2dp_ssc_encoder_cb.stats.media_read_total_owed_dropped_sample_us;
    const uint64_t excess = state->sample_us_remainder - max_owed;
    dropped = excess > UINT64_MAX - dropped ? UINT64_MAX : dropped + excess;
    state->sample_us_remainder = max_owed;
  }
  uint64_t nb_frame = state->sample_us_remainder / kSscFrameSampleUs;
  state->sample_us_remainder -= nb_frame * kSscFrameSampleUs;
  return static_cast<size_t>(nb_frame);
}

// Encodes one frame of PCM input at |pcm| into |out|. Returns the frame size
// or a negative SSC_ENC_ERR_* code.
static int a2dp_ssc_encode_one(const uint8_t* pcm, uint8_t* out, int max_bytes) {
  int32_t* s32 = a2dp_ssc_encoder_cb.pcm_s32;

  switch (a2dp_ssc_encoder_cb.bits_per_sample) {
    case A2DP_SSC_BITS_PER_SAMPLE:
      return ssc_encode(a2dp_ssc_encoder_cb.ssc_handle, reinterpret_cast<const int16_t*>(pcm),
                        a2dp_ssc_encoder_cb.bitrate, 0, out, max_bytes);
    case A2DP_SSC_HIFI_BITS_PER_SAMPLE:
      // Packed little-endian 24-bit samples, sign-extended.
      for (size_t i = 0; i < A2DP_SSC_PCM_SAMPLES_PER_FRAME; i++, pcm += 3) {
        uint32_t v = static_cast<uint32_t>(pcm[0]) | (static_cast<uint32_t>(pcm[1]) << 8) |
                     (static_cast<uint32_t>(pcm[2]) << 16);
        s32[i] = static_cast<int32_t>(v << 8) >> 8;
      }
      return ssc_encode_s32(a2dp_ssc_encoder_cb.ssc_handle, s32, A2DP_SSC_HIFI_BITS_PER_SAMPLE,
                            a2dp_ssc_encoder_cb.bitrate, 0, out, max_bytes);
    case A2DP_SSC_UHQ_BITS_PER_SAMPLE:
      // Full-scale 32-bit samples.
      memcpy(s32, pcm, sizeof(a2dp_ssc_encoder_cb.pcm_s32));
      return ssc_encode_s32(a2dp_ssc_encoder_cb.ssc_handle, s32, A2DP_SSC_UHQ_BITS_PER_SAMPLE,
                            a2dp_ssc_encoder_cb.bitrate, 0, out, max_bytes);
    default:
      return SSC_ENC_ERR_ARG;
  }
}

static void a2dp_ssc_encode_frames(size_t nb_frame) {
  tA2DP_SSC_FEEDING_STATE* state = &a2dp_ssc_encoder_cb.feeding_state;
  static_assert(
          A2DP_SSC_OFFSET + sizeof(BT_HDR) + SSC_ENC_MAX_FRAME_BYTES <= BT_DEFAULT_BUFFER_SIZE,
          "SSC frame does not fit a buffer");
  // A packet never exceeds TxAaMtuSize, which adjust_effective_mtu() keeps
  // within a BT_DEFAULT_BUFFER_SIZE buffer.
  const uint32_t pcm_bytes_per_frame = a2dp_ssc_encoder_cb.pcm_bytes_per_frame;

  for (;;) {
    // A new bitrate starts with a new packet.
    if (state->pcm_fill == 0) {
      a2dp_ssc_abr_apply();
    }
    const size_t frames_per_packet = a2dp_ssc_encoder_cb.frames_per_packet;
    const uint32_t packet_pcm_bytes =
            static_cast<uint32_t>(frames_per_packet) * pcm_bytes_per_frame;
    if (nb_frame < frames_per_packet) {
      break;
    }

    if (!a2dp_ssc_read_feeding(packet_pcm_bytes)) {
      // Keep the partial packet and the owed time; the next tick resumes here.
      log::warn("underflow {}", nb_frame);
      a2dp_ssc_encoder_cb.stats.media_read_total_underflow_count++;
      state->sample_us_remainder += nb_frame * kSscFrameSampleUs;
      return;
    }
    nb_frame -= frames_per_packet;
    a2dp_ssc_encoder_cb.stats.media_read_total_expected_packets++;

    BT_HDR* p_buf = (BT_HDR*)osi_malloc(BT_DEFAULT_BUFFER_SIZE);
    p_buf->offset = A2DP_SSC_OFFSET;
    p_buf->len = 0;
    p_buf->layer_specific = 0;

    // RTP header, then the frames back to back.
    uint8_t* packet = (uint8_t*)(p_buf + 1) + p_buf->offset;
    int max_bytes = a2dp_ssc_max_payload();
    int packet_bytes = 0;
    int written = 0;
    for (size_t f = 0; f < frames_per_packet; f++) {
      written = a2dp_ssc_encode_one(state->pcm + f * pcm_bytes_per_frame, packet + packet_bytes,
                                    max_bytes - packet_bytes);
      if (written != a2dp_ssc_encoder_cb.frame_bytes || written > max_bytes - packet_bytes) {
        if (written > 0) {
          written = SSC_ENC_ERR_ARG;
        }
        break;
      }
      packet_bytes += written;
      a2dp_ssc_encoder_cb.stats.media_read_total_encoded_frames++;
    }
    state->pcm_fill = 0;

    // Timestamp of the media packet header represents the TS of the first
    // frame, i.e. the timestamp before including this packet. A dropped
    // packet still advances it: its PCM is consumed.
    uint32_t packet_timestamp = a2dp_ssc_encoder_cb.timestamp;
    a2dp_ssc_encoder_cb.timestamp = ((uint64_t)a2dp_ssc_encoder_cb.timestamp +
                                     frames_per_packet * A2DP_SSC_SAMPLES_PER_FRAME) &
                                    UINT32_MAX;

    if (written <= 0) {
      log::error("SSC encoding error {}: dropping the packet", written);
      a2dp_ssc_encoder_cb.stats.media_read_total_encode_errors++;
      a2dp_ssc_encoder_cb.stats.media_read_total_dropped_packets++;
      osi_free(p_buf);
      continue;
    }

    p_buf->len = static_cast<uint16_t>(packet_bytes);
    p_buf->layer_specific = static_cast<uint16_t>(frames_per_packet);
    *((uint32_t*)(p_buf + 1)) = packet_timestamp;

    if (!a2dp_ssc_encoder_cb.enqueue_callback(p_buf, frames_per_packet, packet_pcm_bytes)) {
      return;
    }
  }
  // Frames that do not fill a packet stay owed to the next tick.
  state->sample_us_remainder += nb_frame * kSscFrameSampleUs;
}

// Fills the PCM buffer up to |packet_pcm_bytes|. Partial reads stay in the
// buffer. Returns true when the PCM of a whole packet is available.
static bool a2dp_ssc_read_feeding(uint32_t packet_pcm_bytes) {
  tA2DP_SSC_FEEDING_STATE* state = &a2dp_ssc_encoder_cb.feeding_state;

  while (state->pcm_fill < packet_pcm_bytes) {
    uint32_t read_size = packet_pcm_bytes - state->pcm_fill;
    a2dp_ssc_encoder_cb.stats.media_read_total_expected_reads_count++;
    a2dp_ssc_encoder_cb.stats.media_read_total_expected_read_bytes += read_size;

    uint32_t nb_byte_read =
            a2dp_ssc_encoder_cb.read_callback(state->pcm + state->pcm_fill, read_size);
    if (nb_byte_read > read_size) {
      log::error("read callback returned {} bytes for a {} byte request", nb_byte_read, read_size);
      nb_byte_read = 0;
    }
    a2dp_ssc_encoder_cb.stats.media_read_total_actual_read_bytes += nb_byte_read;
    if (nb_byte_read == 0) {
      return false;
    }
    a2dp_ssc_encoder_cb.stats.media_read_total_actual_reads_count++;
    state->pcm_fill += nb_byte_read;
  }
  return true;
}

static uint16_t adjust_effective_mtu(const tA2DP_ENCODER_INIT_PEER_PARAMS& peer_params) {
  uint16_t mtu_size = BT_DEFAULT_BUFFER_SIZE - A2DP_SSC_OFFSET - sizeof(BT_HDR);
  if (mtu_size > peer_params.peer_mtu) {
    mtu_size = peer_params.peer_mtu;
  }
  log::debug("original AVDTP MTU size: {}", mtu_size);
  if (peer_params.is_peer_edr && !peer_params.peer_supports_3mbps) {
    // The remote device is EDR but supports only 2 Mbps: limit the MTU to
    // the 2DH5 packet size.
    log::debug("The remote device is EDR but does not support 3 Mbps");
    if (mtu_size > MAX_2MBPS_AVDTP_MTU) {
      log::warn("Restricting AVDTP MTU size from {} to {}", mtu_size, MAX_2MBPS_AVDTP_MTU);
      mtu_size = MAX_2MBPS_AVDTP_MTU;
    }
  }
  return mtu_size;
}

uint64_t a2dp_vendor_ssc_get_owed_dropped_frames(void) {
  return a2dp_ssc_encoder_cb.stats.media_read_total_owed_dropped_sample_us / kSscFrameSampleUs;
}

void a2dp_vendor_ssc_set_transmit_queue_length(size_t transmit_queue_length) {
  a2dp_ssc_encoder_cb.TxQueueLength = transmit_queue_length;
}

void A2dpCodecConfigSscSource::debug_codec_dump(int fd) {
  a2dp_ssc_encoder_stats_t* stats = &a2dp_ssc_encoder_cb.stats;

  A2dpCodecConfig::debug_codec_dump(fd);

  dprintf(fd, "  SSC encoder configured                                  : %s\n",
          a2dp_ssc_encoder_cb.configured ? "true" : "false");
  dprintf(fd, "  SSC bitrate (bps) / frame bytes                         : %d / %d\n",
          a2dp_ssc_encoder_cb.bitrate, a2dp_ssc_encoder_cb.frame_bytes);
  dprintf(fd, "  SSC PCM bits per sample / frames per packet             : %d / %zu\n",
          a2dp_ssc_encoder_cb.bits_per_sample, a2dp_ssc_encoder_cb.frames_per_packet);
  dprintf(fd, "  SSC start bitrate (bps) / bitrate changes               : %d / %zu\n",
          a2dp_ssc_encoder_cb.num_levels > 0
                  ? a2dp_ssc_encoder_cb.levels[a2dp_ssc_encoder_cb.num_levels - 1].bitrate
                  : 0,
          stats->bitrate_level_changes);
  dprintf(fd, "  Encoder interval (ms): %" PRIu64 "\n", a2dp_vendor_ssc_get_encoder_interval_ms());
  dprintf(fd, "  Effective MTU: %d\n", a2dp_vendor_ssc_get_effective_frame_size());
  dprintf(fd, "  Packet counts (expected/dropped)                        : %zu / %zu\n",
          stats->media_read_total_expected_packets, stats->media_read_total_dropped_packets);
  dprintf(fd, "  Frame counts (encoded/errors)                           : %zu / %zu\n",
          stats->media_read_total_encoded_frames, stats->media_read_total_encode_errors);
  dprintf(fd, "  PCM underflow count                                     : %zu\n",
          stats->media_read_total_underflow_count);
  dprintf(fd, "  Owed time dropped by the catch-up cap (frames)          : %" PRIu64 "\n",
          stats->media_read_total_owed_dropped_sample_us / kSscFrameSampleUs);
  dprintf(fd, "  PCM read counts (expected/actual)                      : %zu / %zu\n",
          stats->media_read_total_expected_reads_count, stats->media_read_total_actual_reads_count);
  dprintf(fd, "  PCM read bytes (expected/actual)                        : %zu / %zu\n",
          stats->media_read_total_expected_read_bytes, stats->media_read_total_actual_read_bytes);
  dprintf(fd, "  SSC saved transmit queue length                         : %zu\n",
          a2dp_ssc_encoder_cb.TxQueueLength);
}
