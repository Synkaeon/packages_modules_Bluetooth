// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "btif_sock_rfc.h"

namespace bluetooth::testing {

// Socket pair with a simulated SDP result. No poll thread or physical port.
struct RfcTestSocket {
  uint32_t id = 0;
  int fd = -1;
  int app_fd = -1;
};

RfcTestSocket open_rfc_socket_for_test(const RawAddress& addr, const Uuid& uuid, int scn,
                                       int flags);
bool read_rfc_demand_for_test(uint32_t id);
void resume_rfc_yield_for_test(uint32_t id);

}  // namespace bluetooth::testing
