/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

//
// Interface to the A2DP SSC Encoder
//

#ifndef A2DP_VENDOR_SSC_ENCODER_H
#define A2DP_VENDOR_SSC_ENCODER_H

#include <cstddef>
#include <cstdint>

#include "stack/include/a2dp_codec_api.h"

// Lowest SSC and HiFi bitrate (bps), reached only by bitrate adaptation.
#define A2DP_SSC_BITRATE_REDUCED 88000

// Bitrate adaptation by transmit queue depth, judged once per encoder tick.
// 36 / 72 ms of queued audio are 2 / 4 packets at 44.1 / 48 kHz, as LDAC's 2-6 packets of
// 5-16 ms; 3 ticks to step down as LDAC's steady count, 3 s of empty queue to step up as its hold.
#define A2DP_SSC_ABR_HIGH_QUEUE_US 36000
#define A2DP_SSC_ABR_CRITICAL_QUEUE_US 72000
#define A2DP_SSC_ABR_LOW_QUEUE_PACKETS 0
#define A2DP_SSC_ABR_STEP_DOWN_TICKS 3
#define A2DP_SSC_ABR_STEP_UP_TICKS 150

// Initialize the A2DP SSC encoder.
// |p_peer_params| contains the A2DP peer information.
// The current A2DP codec config is in |a2dp_codec_config|; its
// getTrackBitRate() returns the start bitrate. The encoder steps the bitrate
// down and back up to it by transmit queue depth.
// |read_callback| is the callback for reading the input audio data.
// |enqueue_callback| is the callback for enqueueing the encoded audio data.
void a2dp_vendor_ssc_encoder_init(const tA2DP_ENCODER_INIT_PEER_PARAMS* p_peer_params,
                                  A2dpCodecConfig* a2dp_codec_config,
                                  a2dp_source_read_callback_t read_callback,
                                  a2dp_source_enqueue_callback_t enqueue_callback);

// Cleanup the A2DP SSC encoder.
void a2dp_vendor_ssc_encoder_cleanup(void);

// Reset the feeding for the A2DP SSC encoder and return to the start bitrate.
void a2dp_vendor_ssc_feeding_reset(void);

// Flush the feeding for the A2DP SSC encoder and return to the start bitrate.
void a2dp_vendor_ssc_feeding_flush(void);

// Get the A2DP SSC encoder interval (in milliseconds).
uint64_t a2dp_vendor_ssc_get_encoder_interval_ms(void);

// Get the A2DP SSC encoded maximum frame size.
int a2dp_vendor_ssc_get_effective_frame_size();

// Prepare and send A2DP SSC encoded frames.
// |timestamp_us| is the current timestamp (in microseconds).
void a2dp_vendor_ssc_send_frames(uint64_t timestamp_us);

// Get the frames of owed time that the catch-up cap dropped in this session,
// see A2DP_SSC_MAX_OWED_MS.
uint64_t a2dp_vendor_ssc_get_owed_dropped_frames(void);

// Set the transmit queue length for the A2DP SSC encoder: the packets
// waiting to be sent, reported before each send_frames() call.
void a2dp_vendor_ssc_set_transmit_queue_length(size_t transmit_queue_length);

#endif  // A2DP_VENDOR_SSC_ENCODER_H
