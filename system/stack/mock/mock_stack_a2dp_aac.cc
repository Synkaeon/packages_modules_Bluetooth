/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include <cstdint>

#include "stack/include/a2dp_aac.h"
#include "test/common/mock_functions.h"

int A2DP_ComputeMaxBitRateAac(const uint8_t* /* p_codec_info */, uint16_t /* mtu */) {
  inc_func_call_count(__func__);
  return 0;
}
