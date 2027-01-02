/*
 * Copyright (C) 2026 The Android Open Source Project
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

#include "btif/include/btif_sock_l2cap.h"

#include <com_android_bluetooth_flags.h>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include <future>
#include <vector>

#include "bta/include/bta_jv_api.h"
#include "bta/jv/bta_jv_int.h"
#include "btif/include/btif_sock_thread.h"
#include "btif/include/btif_uid.h"
#include "btif_sock_l2cap_test.h"
#include "btif_status.h"
#include "osi/include/alarm.h"
#include "osi/include/osi.h"
#include "stack/include/btm_client_interface.h"
#include "stack/include/gap_api.h"
#include "stack/include/main_thread.h"
#include "test/common/mock_functions.h"

static std::vector<uint16_t> closed_gap_handles;

extern "C" uint16_t __wrap__Z13GAP_ConnCloset(uint16_t handle);

extern "C" uint16_t __wrap__Z13GAP_ConnCloset(uint16_t handle) {
  closed_gap_handles.push_back(handle);
  return BT_PASS;
}

namespace {
const RawAddress kTestAddress("11:22:33:44:55:66");
constexpr int kChannel = 0x1001;
constexpr int kAppUid = 1000;
}  // namespace

class BtifSockL2capTest : public ::testing::Test {
protected:
  void SetUp() override {
    reset_mock_function_count_map();
    closed_gap_handles.clear();
    get_btm_client_interface().ble.BTM_SetBleDataLength = [](const RawAddress&, uint16_t, bool) {
      return tBTM_STATUS::BTM_SUCCESS;
    };
    get_btm_client_interface().peer.BTM_GetConnectedTransportAddress = [](RawAddress bd_addr) {
      return std::make_pair(bd_addr, bd_addr);
    };
    uid_set_ = uid_set_create();
    btsock_l2cap_init(0, uid_set_);
  }

  void TearDown() override {
    if (main_thread_running_) {
      main_thread_shut_down();
    }
    btsock_l2cap_cleanup();
    for (auto& cb : bta_jv_cb.l2c_cb) {
      cb = {};
    }
    if (uid_set_) {
      uid_set_destroy(uid_set_);
      uid_set_ = nullptr;
    }
    get_btm_client_interface().ble.BTM_SetBleDataLength = nullptr;
    get_btm_client_interface().peer.BTM_GetConnectedTransportAddress = nullptr;
    com_android_bluetooth_flags_reset_flags();
    alarm_cleanup();
  }

  // Calls into BTA are dropped while the main thread is down. Start it only once the sockets are
  // set up, so that the posted closes are the only thing it runs.
  void StartMainThread() {
    main_thread_start_up();
    main_thread_running_ = true;
  }

  // The lower layer channel of `handle`, as BTA JV holds it for the socket `id`.
  static void OpenLowerChannel(uint32_t handle, uint32_t id) {
    bta_jv_cb.l2c_cb[handle] = {};
    bta_jv_cb.l2c_cb[handle].p_cback = bluetooth::testing::btsock_l2cap_cbk_for_test;
    bta_jv_cb.l2c_cb[handle].state = BTA_JV_ST_CL_OPEN;
    bta_jv_cb.l2c_cb[handle].handle = handle;
    bta_jv_cb.l2c_cb[handle].l2cap_socket_id = id;
  }

  // Lets the posted closes run and tells whether the channel survived them.
  static bool IsLowerChannelOpen(uint32_t handle) {
    std::promise<void> done;
    std::future<void> future = done.get_future();
    post_on_bt_main([&done]() { done.set_value(); });
    future.wait();
    return bta_jv_cb.l2c_cb[handle].p_cback != nullptr;
  }

  static void ListenStarted(uint32_t handle, uint32_t id) {
    tBTA_JV data = {};
    data.l2c_start.status = tBTA_JV_STATUS::SUCCESS;
    data.l2c_start.handle = handle;
    bluetooth::testing::btsock_l2cap_cbk_for_test(BTA_JV_L2CAP_START_EVT, &data, id);
  }

  static void ClientInit(tBTA_JV_STATUS status, uint32_t handle, uint32_t id) {
    tBTA_JV data = {};
    data.l2c_cl_init.status = status;
    data.l2c_cl_init.handle = handle;
    bluetooth::testing::btsock_l2cap_cbk_for_test(BTA_JV_L2CAP_CL_INIT_EVT, &data, id);
  }

  static void ChannelOpened(uint32_t handle, uint32_t id) {
    tBTA_JV data = {};
    data.l2c_open.status = tBTA_JV_STATUS::SUCCESS;
    data.l2c_open.handle = handle;
    data.l2c_open.rem_bda = kTestAddress;
    data.l2c_open.tx_mtu = 672;
    bluetooth::testing::btsock_l2cap_cbk_for_test(BTA_JV_L2CAP_OPEN_EVT, &data, id);
  }

  // The stack's end of the socketpair is not exposed, but it was created before the app's end.
  static void CloseByApp(int app_fd, uint32_t id) {
    close(app_fd);
    for (int fd = 0; fd < app_fd; fd++) {
      btsock_l2cap_signaled(fd, SOCK_THREAD_FD_EXCEPTION, id);
    }
  }

  uid_set_t* uid_set_ = nullptr;
  bool main_thread_running_ = false;
};

TEST_F(BtifSockL2capTest, FailedConnectLeavesSocketWithHandleZero) {
  int listen_fd = -1;
  ASSERT_EQ(btsock_l2cap_listen("TestL2cap", kChannel, &listen_fd, 0, kAppUid,
                                BTSOCK_DATA_PATH_NO_OFFLOAD, "TestL2cap", 0, 0, 0),
            BtifStatus());
  ListenStarted(0 /* handle */, 1 /* sock_id */);
  OpenLowerChannel(0, 1);
  int channel = 0;
  ASSERT_EQ(read(listen_fd, &channel, sizeof(channel)), static_cast<ssize_t>(sizeof(channel)));

  int sock_fd = -1;
  ASSERT_EQ(btsock_l2cap_connect(kTestAddress, kChannel, &sock_fd, 0, kAppUid,
                                 BTSOCK_DATA_PATH_NO_OFFLOAD, "TestL2cap", 0, 0, 0),
            BtifStatus());
  StartMainThread();
  ClientInit(tBTA_JV_STATUS::FAILURE, GAP_INVALID_HANDLE, 2 /* sock_id */);

  EXPECT_TRUE(IsLowerChannelOpen(0));
  uint8_t buf[16];
  EXPECT_EQ(read(sock_fd, buf, sizeof(buf)), 0);
  ASSERT_NE(fcntl(listen_fd, F_SETFL, O_NONBLOCK), -1);
  EXPECT_EQ(read(listen_fd, buf, sizeof(buf)), -1);

  close(sock_fd);
  close(listen_fd);
}

TEST_F(BtifSockL2capTest, LateInitAfterCloseClosesChannel) {
  int sock_fd = -1;
  ASSERT_EQ(btsock_l2cap_connect(kTestAddress, kChannel, &sock_fd, 0, kAppUid,
                                 BTSOCK_DATA_PATH_NO_OFFLOAD, "TestL2cap", 0, 0, 0),
            BtifStatus());
  CloseByApp(sock_fd, 1 /* sock_id */);

  OpenLowerChannel(3, 1);
  StartMainThread();
  ClientInit(tBTA_JV_STATUS::SUCCESS, 3 /* handle */, 1 /* sock_id */);

  EXPECT_FALSE(IsLowerChannelOpen(3));
  EXPECT_EQ(closed_gap_handles, std::vector<uint16_t>{3});
}

TEST_F(BtifSockL2capTest, LateOpenAfterCloseClosesChannel) {
  int sock_fd = -1;
  ASSERT_EQ(btsock_l2cap_connect(kTestAddress, kChannel, &sock_fd, 0, kAppUid,
                                 BTSOCK_DATA_PATH_NO_OFFLOAD, "TestL2cap", 0, 0, 0),
            BtifStatus());
  CloseByApp(sock_fd, 1 /* sock_id */);

  OpenLowerChannel(3, 1);
  StartMainThread();
  ChannelOpened(3 /* handle */, 1 /* sock_id */);

  EXPECT_FALSE(IsLowerChannelOpen(3));
  EXPECT_EQ(closed_gap_handles, std::vector<uint16_t>{3});
}

TEST_F(BtifSockL2capTest, LateOpenDoesNotCloseReusedHandle) {
  int sock_fd = -1;
  ASSERT_EQ(btsock_l2cap_connect(kTestAddress, kChannel, &sock_fd, 0, kAppUid,
                                 BTSOCK_DATA_PATH_NO_OFFLOAD, "TestL2cap", 0, 0, 0),
            BtifStatus());
  OpenLowerChannel(3, 1);
  ClientInit(tBTA_JV_STATUS::SUCCESS, 3, 1);
  int new_fd = -1;
  ASSERT_EQ(btsock_l2cap_connect(kTestAddress, kChannel, &new_fd, 0, kAppUid,
                                 BTSOCK_DATA_PATH_NO_OFFLOAD, "TestL2cap", 0, 0, 0),
            BtifStatus());

  // Both closes must be posted while the old socket still owns the handle.
  StartMainThread();
  std::promise<void> queued;
  post_on_bt_main([&queued]() { queued.get_future().wait(); });
  CloseByApp(sock_fd, 1);
  post_on_bt_main([]() {
    OpenLowerChannel(3, 2);
    ClientInit(tBTA_JV_STATUS::SUCCESS, 3, 2);
  });
  ChannelOpened(3, 1);
  queued.set_value();

  EXPECT_TRUE(IsLowerChannelOpen(3));
  EXPECT_EQ(bta_jv_cb.l2c_cb[3].l2cap_socket_id, 2u);
  EXPECT_EQ(closed_gap_handles, std::vector<uint16_t>{3});
  close(new_fd);
}

TEST_F(BtifSockL2capTest, ConnectAndListenKeepTheirChannelsUntilClosed) {
  int listen_fd = -1;
  ASSERT_EQ(btsock_l2cap_listen("TestL2cap", kChannel, &listen_fd, 0, kAppUid,
                                BTSOCK_DATA_PATH_NO_OFFLOAD, "TestL2cap", 0, 0, 0),
            BtifStatus());
  ListenStarted(0 /* handle */, 1 /* sock_id */);
  OpenLowerChannel(0, 1);

  int sock_fd = -1;
  ASSERT_EQ(btsock_l2cap_connect(kTestAddress, kChannel, &sock_fd, 0, kAppUid,
                                 BTSOCK_DATA_PATH_NO_OFFLOAD, "TestL2cap", 0, 0, 0),
            BtifStatus());
  OpenLowerChannel(3, 2);
  ClientInit(tBTA_JV_STATUS::SUCCESS, 3 /* handle */, 2 /* sock_id */);
  ChannelOpened(3 /* handle */, 2 /* sock_id */);

  int channel = 0;
  ASSERT_EQ(read(listen_fd, &channel, sizeof(channel)), static_cast<ssize_t>(sizeof(channel)));
  EXPECT_EQ(channel, kChannel);
  ASSERT_EQ(read(sock_fd, &channel, sizeof(channel)), static_cast<ssize_t>(sizeof(channel)));
  sock_connect_signal_t signal = {};
  ASSERT_EQ(read(sock_fd, &signal, sizeof(signal)), static_cast<ssize_t>(sizeof(signal)));

  StartMainThread();
  EXPECT_TRUE(IsLowerChannelOpen(0));
  EXPECT_TRUE(IsLowerChannelOpen(3));

  CloseByApp(sock_fd, 2 /* sock_id */);
  EXPECT_FALSE(IsLowerChannelOpen(3));
  EXPECT_TRUE(IsLowerChannelOpen(0));

  close(listen_fd);
}

TEST_F(BtifSockL2capTest, WriteSuccessKeepsSocketConnected) {
  int sock_fd = -1;
  BtStatus status = btsock_l2cap_connect(kTestAddress, kChannel, &sock_fd, 0, kAppUid,
                                         BTSOCK_DATA_PATH_NO_OFFLOAD, "TestL2cap", 0, 0, 0);
  ASSERT_EQ(status, BtifStatus());
  ASSERT_GE(sock_fd, 0);

  // Simulate BTA_JV_L2CAP_OPEN_EVT to establish connection
  tBTA_JV bta_jv_open = {};
  bta_jv_open.l2c_open.status = tBTA_JV_STATUS::SUCCESS;
  bta_jv_open.l2c_open.handle = 1;
  bta_jv_open.l2c_open.rem_bda = kTestAddress;
  bta_jv_open.l2c_open.tx_mtu = 672;
  bluetooth::testing::btsock_l2cap_cbk_for_test(BTA_JV_L2CAP_OPEN_EVT, &bta_jv_open,
                                                1 /* sock_id */);

  int channel = 0;
  ASSERT_EQ(read(sock_fd, &channel, sizeof(channel)), static_cast<ssize_t>(sizeof(channel)));

  sock_connect_signal_t signal = {};
  ASSERT_EQ(read(sock_fd, &signal, sizeof(signal)), static_cast<ssize_t>(sizeof(signal)));
  uint64_t socket_id = signal.socket_id;
  EXPECT_TRUE(btsock_l2cap_in_use(socket_id));

  // Simulate successful write
  tBTA_JV bta_jv_write = {};
  bta_jv_write.l2c_write.status = tBTA_JV_STATUS::SUCCESS;
  bta_jv_write.l2c_write.len = 100;
  bluetooth::testing::btsock_l2cap_cbk_for_test(BTA_JV_L2CAP_WRITE_EVT, &bta_jv_write,
                                                1 /* sock_id */);

  // Socket remains in use and connected
  EXPECT_TRUE(btsock_l2cap_in_use(socket_id));

  close(sock_fd);
}

TEST_F(BtifSockL2capTest, WriteFailureDisconnectsSocketWhenFlagEnabled) {
  set_com_android_bluetooth_flags_disconnect_l2cap_socket_on_write_failure(true);

  int sock_fd = -1;
  BtStatus status = btsock_l2cap_connect(kTestAddress, kChannel, &sock_fd, 0, kAppUid,
                                         BTSOCK_DATA_PATH_NO_OFFLOAD, "TestL2cap", 0, 0, 0);
  ASSERT_EQ(status, BtifStatus());
  ASSERT_GE(sock_fd, 0);

  // Simulate BTA_JV_L2CAP_OPEN_EVT
  tBTA_JV bta_jv_open = {};
  bta_jv_open.l2c_open.status = tBTA_JV_STATUS::SUCCESS;
  bta_jv_open.l2c_open.handle = 1;
  bta_jv_open.l2c_open.rem_bda = kTestAddress;
  bta_jv_open.l2c_open.tx_mtu = 672;
  bluetooth::testing::btsock_l2cap_cbk_for_test(BTA_JV_L2CAP_OPEN_EVT, &bta_jv_open,
                                                1 /* sock_id */);

  int channel = 0;
  ASSERT_EQ(read(sock_fd, &channel, sizeof(channel)), static_cast<ssize_t>(sizeof(channel)));

  sock_connect_signal_t signal = {};
  ASSERT_EQ(read(sock_fd, &signal, sizeof(signal)), static_cast<ssize_t>(sizeof(signal)));
  uint64_t socket_id = signal.socket_id;
  EXPECT_TRUE(btsock_l2cap_in_use(socket_id));

  // Simulate write failure
  tBTA_JV bta_jv_write = {};
  bta_jv_write.l2c_write.status = tBTA_JV_STATUS::FAILURE;
  bta_jv_write.l2c_write.len = 100;
  bluetooth::testing::btsock_l2cap_cbk_for_test(BTA_JV_L2CAP_WRITE_EVT, &bta_jv_write,
                                                1 /* sock_id */);

  // Socket must be disconnected and freed
  EXPECT_FALSE(btsock_l2cap_in_use(socket_id));

  // Set O_NONBLOCK to prevent blocking indefinitely if disconnection regressed
  int flags = fcntl(sock_fd, F_GETFL, 0);
  ASSERT_NE(flags, -1);
  ASSERT_NE(fcntl(sock_fd, F_SETFL, flags | O_NONBLOCK), -1);

  // Verify that the Unix socketpair was shut down, signaling EOF to the application
  uint8_t buf[16];
  EXPECT_EQ(read(sock_fd, buf, sizeof(buf)), 0);

  close(sock_fd);
}

TEST_F(BtifSockL2capTest, WriteFailureKeepsSocketConnectedWhenFlagDisabled) {
  set_com_android_bluetooth_flags_disconnect_l2cap_socket_on_write_failure(false);

  int sock_fd = -1;
  BtStatus status = btsock_l2cap_connect(kTestAddress, kChannel, &sock_fd, 0, kAppUid,
                                         BTSOCK_DATA_PATH_NO_OFFLOAD, "TestL2cap", 0, 0, 0);
  ASSERT_EQ(status, BtifStatus());
  ASSERT_GE(sock_fd, 0);

  // Simulate BTA_JV_L2CAP_OPEN_EVT
  tBTA_JV bta_jv_open = {};
  bta_jv_open.l2c_open.status = tBTA_JV_STATUS::SUCCESS;
  bta_jv_open.l2c_open.handle = 1;
  bta_jv_open.l2c_open.rem_bda = kTestAddress;
  bta_jv_open.l2c_open.tx_mtu = 672;
  bluetooth::testing::btsock_l2cap_cbk_for_test(BTA_JV_L2CAP_OPEN_EVT, &bta_jv_open,
                                                1 /* sock_id */);

  int channel = 0;
  ASSERT_EQ(read(sock_fd, &channel, sizeof(channel)), static_cast<ssize_t>(sizeof(channel)));

  sock_connect_signal_t signal = {};
  ASSERT_EQ(read(sock_fd, &signal, sizeof(signal)), static_cast<ssize_t>(sizeof(signal)));
  uint64_t socket_id = signal.socket_id;
  EXPECT_TRUE(btsock_l2cap_in_use(socket_id));

  // Simulate write failure
  tBTA_JV bta_jv_write = {};
  bta_jv_write.l2c_write.status = tBTA_JV_STATUS::FAILURE;
  bta_jv_write.l2c_write.len = 100;
  bluetooth::testing::btsock_l2cap_cbk_for_test(BTA_JV_L2CAP_WRITE_EVT, &bta_jv_write,
                                                1 /* sock_id */);

  // Flag disabled: socket remains in use
  EXPECT_TRUE(btsock_l2cap_in_use(socket_id));

  close(sock_fd);
}
