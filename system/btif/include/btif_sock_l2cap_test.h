/*
 * Copyright 2026 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#pragma once

#include <base/functional/callback.h>

#include <chrono>
#include <functional>
#include <span>
#include <vector>

#include "bta/include/bta_jv_api.h"

namespace bluetooth::testing {
struct L2capYieldHooks {
  std::function<std::chrono::steady_clock::time_point()> now;
  std::function<bool(base::OnceClosure, std::chrono::milliseconds)> post;
  std::function<uint16_t(uint16_t)> local_cid;
  std::function<uint64_t(uint16_t)> generation;
  std::function<void(uint32_t)> connect;
  std::function<bool(const RawAddress&)> secure;
  std::function<bool(int, uint32_t)> watch;
  std::function<bool(base::OnceClosure)> post_motion;
  std::function<bool(int, std::span<const uint8_t>)> write;
  std::function<std::vector<uint8_t>()> read;
  std::function<void(uint32_t, std::span<const uint8_t>)> owner_write;
};
void set_l2cap_yield_hooks_for_test(L2capYieldHooks* hooks);
void reset_l2cap_socket_ids_for_test();
int l2cap_fd_for_test(uint32_t id);

extern tBTA_JV_L2CAP_CBACK* const btsock_l2cap_cbk_for_test;
}  // namespace bluetooth::testing
