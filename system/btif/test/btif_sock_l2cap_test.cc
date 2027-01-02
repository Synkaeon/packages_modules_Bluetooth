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
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <future>
#include <string>
#include <vector>

#include "bta/include/bta_jv_api.h"
#include "bta/jv/bta_jv_int.h"
#include "btif/include/btif_sock_thread.h"
#include "btif/include/btif_uid.h"
#include "btif_sock_aacp.h"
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
    bluetooth::testing::reset_l2cap_socket_ids_for_test();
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

class AacpYieldTest : public BtifSockL2capTest {
protected:
  static constexpr int kHelper = BTSOCK_FLAG_L2CAP_PREEMPTIBLE;
  static constexpr uint16_t kCid = 0x57;

  void SetUp() override {
    BtifSockL2capTest::SetUp();
    hooks.now = [this] { return now; };
    hooks.post = [this](base::OnceClosure task, std::chrono::milliseconds delay) {
      EXPECT_EQ(delay, std::chrono::milliseconds(20));
      EXPECT_FALSE(pending);
      if (fail_post) {
        return false;
      }
      pending = std::move(task);
      return true;
    };
    hooks.local_cid = [](uint16_t handle) {
      EXPECT_EQ(handle, 3);
      return kCid;
    };
    hooks.generation = [this](uint16_t cid) {
      EXPECT_EQ(cid, kCid);
      return generation;
    };
    hooks.connect = [this](uint32_t id) { connects.push_back(id); };
    bluetooth::testing::set_l2cap_yield_hooks_for_test(&hooks);
  }

  void TearDown() override {
    bluetooth::testing::set_l2cap_yield_hooks_for_test(nullptr);
    BtifSockL2capTest::TearDown();
  }

  void Tick(int ms = 20) {
    ASSERT_TRUE(pending);
    now += std::chrono::milliseconds(ms);
    auto task = std::move(pending);
    std::move(task).Run();
  }

  static int Connect(int flags = 0, const RawAddress& addr = kTestAddress, int psm = kChannel) {
    int fd = -1;
    EXPECT_EQ(btsock_l2cap_connect(addr, psm, &fd, flags, kAppUid, BTSOCK_DATA_PATH_NO_OFFLOAD,
                                   "TestL2cap", 0, 0, 0),
              BtifStatus());
    return fd;
  }

  static void ExpectClosed(int fd) {
    uint8_t buf[64];
    EXPECT_EQ(recv(fd, buf, sizeof(buf), MSG_DONTWAIT), 0);
    close(fd);
  }

  static void ExpectRefusal() {
    const int fd = Connect(kHelper);
    int channel = -1;
    uint8_t reason = 0;
    EXPECT_EQ(recv(fd, &channel, sizeof(channel), MSG_DONTWAIT), 4);
    EXPECT_EQ(channel, 0);
    EXPECT_EQ(recv(fd, &reason, sizeof(reason), MSG_DONTWAIT), 1);
    EXPECT_EQ(reason, 0x7e);
    ExpectClosed(fd);
  }

  bluetooth::testing::L2capYieldHooks hooks;
  std::chrono::steady_clock::time_point now{};
  base::OnceClosure pending;
  bool fail_post = false;
  uint64_t generation = 17;
  std::vector<uint32_t> connects;
};

namespace {
using bluetooth::aacp::Packet;

constexpr int kTap = BTSOCK_FLAG_L2CAP_TAP | BTSOCK_FLAG_AUTH | BTSOCK_FLAG_ENCRYPT;
const Packet kBattery{4, 0, 4, 0, 4, 0, 1, 2, 1, 75, 2, 1};
const Packet kUnsubscribe{0, 1};

Packet Subscription(uint8_t start = 0x4f, uint8_t stop = 0x4f) {
  return {1, 1, 27,
          4, 0, 4, 0, 0x17, 0, 0, 0, 16, 0, 15, 0, 8, 1, 66, 11, 8, stop,
          16, 2, 26, 5, 1, 0, 0, 0, 0,
          4, 0, 4, 0, 0x17, 0, 0, 0, 16, 0, 15, 0, 8, 2, 66, 11, 8, start,
          16, 2, 26, 5, 1, 0x40, 0x9c, 0, 0};
}

Packet Information(bool clean, std::string version = "10.2.3") {
  Packet p{4, 0, 4, 0, 0x1d, 0, 1, 0, 0};
  for (int i = -1; i <= 10; ++i) {
    std::string field = clean ? "" : "private";
    if (i == 1) field = "A1234";
    if (i == 10) field = version;
    p.insert(p.end(), field.begin(), field.end());
    p.push_back(0);
  }
  if (clean) {
    p[6] = 0;
  } else {
    p[7] = static_cast<uint8_t>(p.size() - 9);
  }
  return p;
}

Packet Report() {
  Packet p{4, 0, 4, 0, 0x17, 0, 0, 0, 16, 0, 64, 0, 26, 62, 8, 16, 26, 58};
  p.resize(76);
  return p;
}

TEST(AacpTapProtocol, OnlyKnownPairedMotionCommands) {
  std::optional<bluetooth::aacp::Motion> request;
  using bluetooth::aacp::subscribe;
  EXPECT_TRUE(subscribe(Subscription(0x0e, 0x4e), request));
  EXPECT_TRUE(subscribe(Subscription(0x10, 0x10), request));
  EXPECT_TRUE(subscribe(Subscription(), request));
  ASSERT_TRUE(request);
  EXPECT_TRUE(bluetooth::aacp::owner_stop(request->stop));
  EXPECT_FALSE(bluetooth::aacp::owner_stop(request->start));
  EXPECT_FALSE(subscribe(Subscription(0x4f, 0x10), request));
  EXPECT_FALSE(subscribe(Subscription(0x0e, 0x10), request));
  EXPECT_FALSE(subscribe(Subscription(0x4f, 0x4e), request));
  for (size_t i = 0; i < Subscription().size(); ++i) {
    auto mutated = Subscription();
    mutated[i] ^= 0x80;
    EXPECT_FALSE(subscribe(mutated, request)) << i;
  }
  auto p = Subscription();
  p[16] = 0;
  EXPECT_FALSE(subscribe(p, request));
  EXPECT_FALSE(subscribe(Packet{0, 2}, request));
  EXPECT_TRUE(subscribe(kUnsubscribe, request));
  EXPECT_FALSE(request);
}

TEST(AacpTapProtocol, InformationPreservesEmptyFieldsAndDiscardsTail) {
  using namespace bluetooth::aacp;
  auto record = [](const std::string& version) {
    Packet p{4, 0, 4, 0, 0x1d, 0, 2, 0, 0, 4, 0, 'n', 0, 'A', '1', '2', '3', '4', 0};
    p.insert(p.end(), {'m', 0, 0, '1', 0, '2', 0, 'h', 0, 'u', 0, 'l', 0, 'r', 0});
    p.insert(p.end(), version.begin(), version.end());
    p.insert(p.end(), {0, '8', 0, '9', 0, 0xff});
    p[7] = static_cast<uint8_t>(p.size() - 9);
    return p;
  };
  EXPECT_EQ(information(record("7B20")), Information(true, "7B20"));
  EXPECT_EQ(information(record("10")), Information(true, "10"));
  EXPECT_EQ(information(record("")), Information(true, ""));
  EXPECT_EQ(information(record("1234567")), Information(true, ""));
  auto legacy = record("7B20");
  legacy[6] = 1;
  EXPECT_TRUE(information(legacy).empty());
  legacy.pop_back();
  --legacy[7];
  EXPECT_EQ(information(legacy), Information(true, "7B20"));
}

TEST(AacpTapProtocol, SanitizeAndRejectTruncatedOrMalformedPackets) {
  using namespace bluetooth::aacp;
  for (auto p : {kBattery, Information(false), Report()}) {
    for (size_t i = 0; i < p.size(); ++i) {
      auto prefix = Bytes(p).first(i);
      EXPECT_TRUE(battery(prefix).empty());
      EXPECT_TRUE(information(prefix).empty());
      EXPECT_FALSE(motion(prefix));
    }
    p.resize(kMtu + 1);
    EXPECT_TRUE(battery(p).empty());
    EXPECT_TRUE(information(p).empty());
    EXPECT_FALSE(motion(p));
  }
  auto battery_data = kBattery;
  battery_data[8] = battery_data[11] = 99;
  EXPECT_EQ(battery(battery_data), kBattery);
  battery_data[9] = 101;
  EXPECT_TRUE(battery(battery_data).empty());
  auto clean = Information(true);
  EXPECT_EQ(information(Information(false)), clean);
  auto invalid_model = Information(false);
  invalid_model[25] = 'X';
  EXPECT_TRUE(information(invalid_model).empty());
  EXPECT_EQ(information(Information(false, "10.2.X")), Information(true, ""));
  EXPECT_EQ(information(Information(false, "7B20")), Information(true, "7B20"));
  auto broken = Information(false);
  ++broken[7];
  EXPECT_TRUE(information(broken).empty());
  Packet short_info{4, 0, 4, 0, 0x1d, 0, 1, 8, 0, 0, 0, 'A', '1', '2', '3', '4', 0};
  EXPECT_EQ(information(short_info), Information(true, ""));
  auto report = Report();
  EXPECT_TRUE(motion(report));
  report[17]--;
  EXPECT_FALSE(motion(report));
  report = Report();
  report[15] = 0x58;
  EXPECT_FALSE(motion(report));
}

class AacpTapTest : public AacpYieldTest {
protected:
  void SetUp() override {
    AacpYieldTest::SetUp();
    hooks.secure = [this](const RawAddress&) { return secure; };
    hooks.local_cid = [](uint16_t handle) { return handle + 64; };
    hooks.generation = [this](uint16_t) { return generation; };
    hooks.watch = [this](int fd, uint32_t id) {
      stack_fd = fd;
      tap_id = id;
      return true;
    };
    hooks.post_motion = [this](base::OnceClosure task) {
      EXPECT_FALSE(pending);
      pending = std::move(task);
      return true;
    };
    hooks.read = [this] { return incoming; };
    hooks.write = [this](int handle, std::span<const uint8_t> p) {
      destinations.push_back(handle);
      writes.emplace_back(p.begin(), p.end());
      return write_ok;
    };
    hooks.owner_write = [this](uint32_t id, std::span<const uint8_t> p) {
      req_id = id;
      sent.assign(p.begin(), p.end());
    };
  }

  static void Handshake(int fd, bool tap) {
    int channel = 0;
    sock_connect_signal_t signal{};
    ASSERT_EQ(recv(fd, &channel, sizeof(channel), MSG_DONTWAIT), 4);
    EXPECT_EQ(channel, kChannel);
    ASSERT_EQ(recv(fd, &signal, sizeof(signal), MSG_DONTWAIT), ssize_t(sizeof(signal)));
    EXPECT_EQ(int(signal.size), int(sizeof(signal)));
    EXPECT_EQ(int(signal.channel), kChannel);
    EXPECT_EQ(int(signal.status), 0);
    EXPECT_TRUE(signal.bd_addr == kTestAddress);
    if (tap) {
      EXPECT_EQ(size_t(signal.max_rx_packet_size), bluetooth::aacp::kMtu);
      EXPECT_EQ(size_t(signal.max_tx_packet_size), bluetooth::aacp::kMtu);
    }
  }

  static int Owner(uint32_t id) {
    int fd = Connect();
    ClientInit(tBTA_JV_STATUS::SUCCESS, id, id);
    ChannelOpened(id, id);
    Handshake(fd, false);
    return fd;
  }

  static int Attach() {
    int fd = Connect(kTap);
    Handshake(fd, true);
    return fd;
  }

  static Packet Read(int fd) {
    Packet data(1024);
    ssize_t n = recv(fd, data.data(), data.size(), MSG_DONTWAIT);
    EXPECT_GT(n, 0);
    data.resize(n > 0 ? n : 0);
    return data;
  }

  static void Empty(int fd) {
    uint8_t b;
    EXPECT_EQ(recv(fd, &b, 1, MSG_DONTWAIT), -1);
    EXPECT_EQ(errno, EAGAIN);
  }

  void Receive(int owner, uint32_t id, const Packet& data) {
    incoming = data;
    bluetooth::testing::btsock_l2cap_cbk_for_test(BTA_JV_L2CAP_DATA_IND_EVT, nullptr, id);
    btsock_l2cap_signaled(bluetooth::testing::l2cap_fd_for_test(id), SOCK_THREAD_FD_WR, id);
    EXPECT_EQ(Read(owner), data);
  }

  void Send(int owner, uint32_t id, const Packet& data) {
    ASSERT_EQ(send(owner, data.data(), data.size(), MSG_NOSIGNAL), ssize_t(data.size()));
    btsock_l2cap_signaled(bluetooth::testing::l2cap_fd_for_test(id), SOCK_THREAD_FD_RD, id);
    EXPECT_EQ(sent, data);
    tBTA_JV result{};
    result.l2c_write.status = tBTA_JV_STATUS::SUCCESS;
    result.l2c_write.req_id = req_id;
    bluetooth::testing::btsock_l2cap_cbk_for_test(BTA_JV_L2CAP_WRITE_EVT, &result, id);
  }

  void Command(int tap, const Packet& p) {
    ASSERT_EQ(send(tap, p.data(), p.size(), MSG_NOSIGNAL), ssize_t(p.size()));
    btsock_l2cap_signaled(stack_fd, SOCK_THREAD_FD_RD, tap_id);
  }

  void Hangup(int tap) {
    close(tap);
    btsock_l2cap_signaled(stack_fd, SOCK_THREAD_FD_EXCEPTION, tap_id);
  }

  int stack_fd = -1;
  uint32_t tap_id = 0;
  uint32_t req_id = 0;
  bool secure = true;
  bool write_ok = true;
  Packet incoming, sent;
  std::vector<Packet> writes;
  std::vector<int> destinations;
};

TEST_F(AacpTapTest, NoTransportOrSelectorAliases) {
  auto refuse = [](const RawAddress& address, int flags, btsock_data_path_t path) {
    int fd = -1;
    EXPECT_FALSE(btsock_l2cap_connect(address, kChannel, &fd, flags, kAppUid, path, "", 0, 0, 0));
    EXPECT_EQ(fd, -1);
  };
  refuse(kTestAddress, kTap, BTSOCK_DATA_PATH_NO_OFFLOAD);
  int owner = Owner(1);
  refuse(RawAddress("11:22:33:44:55:67"), kTap, BTSOCK_DATA_PATH_NO_OFFLOAD);
  refuse(kTestAddress, kTap | kHelper, BTSOCK_DATA_PATH_NO_OFFLOAD);
  refuse(kTestAddress, kTap | BTSOCK_FLAG_LE_COC, BTSOCK_DATA_PATH_NO_OFFLOAD);
  refuse(kTestAddress, BTSOCK_FLAG_L2CAP_TAP, BTSOCK_DATA_PATH_NO_OFFLOAD);
  refuse(kTestAddress, kTap, BTSOCK_DATA_PATH_HARDWARE_OFFLOAD);
  int tap = Attach();
  refuse(kTestAddress, kTap, BTSOCK_DATA_PATH_NO_OFFLOAD);
  EXPECT_EQ(connects, (std::vector<uint32_t>{1}));
  CloseByApp(owner, 1);
  ExpectClosed(tap);
}

TEST_F(AacpTapTest, TwoOwnersReplayFilteredMetadataAndKeepEveryByte) {
  int first = Owner(1);
  int second = Owner(2);
  Receive(first, 1, kBattery);
  Receive(second, 2, Information(false));
  int tap = Attach();
  EXPECT_EQ(Read(tap), kBattery);
  EXPECT_EQ(Read(tap), Information(true));
  Receive(first, 1, Report());
  Receive(second, 2, {4, 0, 4, 0, 0x31, 0, 1, 2, 3});
  Receive(first, 1, {4, 0, 4, 0, 0x58, 0, 1, 2, 3});
  Receive(first, 1, {4, 0, 4, 0, 4, 0, 1});
  Receive(first, 1, Packet(513, 1));
  Empty(tap);
  Receive(first, 1, kBattery);
  EXPECT_EQ(Read(tap), kBattery);
  CloseByApp(first, 1);
  Receive(second, 2, kBattery);
  EXPECT_EQ(Read(tap), kBattery);
  CloseByApp(second, 2);
  ExpectClosed(tap);
  int fresh = Owner(4);
  tap = Attach();
  Empty(tap);
  close(fresh);
  close(tap);
}

TEST_F(AacpTapTest, LegacyOwnerMotionDefersTapUntilExactStop) {
  const Packet start{4, 0, 4, 0, 0x17, 0, 0, 0, 16, 0, 16, 0, 8, 0xa1, 2,
                     66, 11, 8, 0x0e, 16, 2, 26, 5, 1, 0x40, 0x9c, 0, 0};
  const Packet stop{4, 0, 4, 0, 0x17, 0, 0, 0, 16, 0, 17, 0, 8, 0x7e, 16, 2,
                    66, 11, 8, 0x4e, 16, 2, 26, 5, 1, 0, 0, 0, 0};
  Packet wide = stop;
  wide[10]++;
  wide[13] = 0xa1;
  wide.insert(wide.begin() + 14, 2);
  EXPECT_TRUE(bluetooth::aacp::owner_stop(wide));
  wide[14] = 0;
  EXPECT_FALSE(bluetooth::aacp::owner_stop(wide));
  int owner = Owner(1);
  int tap = Attach();
  Receive(owner, 1, kBattery);
  EXPECT_EQ(Read(tap), kBattery);
  Send(owner, 1, start);
  Command(tap, Subscription());
  EXPECT_FALSE(pending);
  for (size_t i = 0; i < stop.size(); ++i) {
    Packet bad = stop;
    bad[i] ^= 0x80;
    EXPECT_FALSE(bluetooth::aacp::owner_stop(bad)) << i;
  }
  Packet bad = stop;
  bad[15] = 1;
  Send(owner, 1, bad);
  EXPECT_FALSE(pending);
  Send(owner, 1, stop);
  Tick();
  EXPECT_EQ(writes.size(), 1u);
  Command(tap, kUnsubscribe);
  Tick();
  Packet legacy{1, 1, 29};
  legacy.insert(legacy.end(), stop.begin(), stop.end());
  legacy.insert(legacy.end(), start.begin(), start.end());
  Command(tap, legacy);
  ExpectClosed(tap);
  EXPECT_FALSE(pending);
  close(owner);
}

TEST_F(AacpTapTest, BatteryReplayReplacesStaleReadings) {
  int owner = Owner(1);
  Receive(owner, 1, kBattery);
  const Packet update{4, 0, 4, 0, 4, 0, 2, 4, 77, 80, 5, 99, 8, 1, 60, 3, 1};
  const Packet clean{4, 0, 4, 0, 4, 0, 2, 4, 1, 80, 5, 1, 8, 1, 0xff, 0, 1};
  Receive(owner, 1, update);
  int tap = Attach();
  EXPECT_EQ(Read(tap), clean);
  Empty(tap);
  auto invalid = update;
  invalid[7] = 1;  // Headset cannot be mixed with individual components.
  Receive(owner, 1, invalid);
  Empty(tap);
  Hangup(tap);
  tap = Attach();
  Empty(tap);
  Receive(owner, 1, kBattery);
  EXPECT_EQ(Read(tap), kBattery);
  invalid = update;
  invalid[10] = 0;
  Receive(owner, 1, invalid);
  Empty(tap);
  Hangup(tap);
  tap = Attach();
  Empty(tap);
  close(tap);
  close(owner);
}

TEST_F(AacpTapTest, BundlesFollowValidatedBoundariesOnly) {
  int owner = Owner(1);
  int tap = Attach();
  const Packet control{4, 0, 4, 0, 9, 0, 91, 92, 93, 94, 95};
  auto first = Report();
  auto second = Report();
  second[15] = 14;
  auto bundle = control;
  bundle.insert(bundle.end(), first.begin(), first.end());
  bundle.insert(bundle.end(), second.begin(), second.end());
  bundle.insert(bundle.end(), kBattery.begin(), kBattery.end());
  Receive(owner, 1, bundle);
  EXPECT_EQ(Read(tap), kBattery);
  Empty(tap);
  Command(tap, Subscription());
  Tick();
  Receive(owner, 1, bundle);
  EXPECT_EQ(Read(tap), first);
  EXPECT_EQ(Read(tap), second);
  EXPECT_EQ(Read(tap), kBattery);
  Empty(tap);

  auto keys = bundle;
  keys[4] = 0x31;
  Receive(owner, 1, keys);
  auto malformed = bundle;
  malformed[control.size() + 17]--;
  Receive(owner, 1, malformed);
  malformed = bundle;
  malformed[control.size() + 11] = 1;
  Receive(owner, 1, malformed);
  auto truncated = control;
  truncated.pop_back();
  truncated.insert(truncated.end(), first.begin(), first.end());
  Receive(owner, 1, truncated);
  Empty(tap);
  close(tap);
  close(owner);
}

TEST_F(AacpTapTest, StartCarrierClosesWithAnotherOwnerStreaming) {
  int first = Owner(1);
  int second = Owner(2);
  int tap = Attach();
  Receive(first, 1, Report());
  Receive(second, 2, Report());
  const auto sub = Subscription();
  const Packet start(sub.begin() + 30, sub.end());
  Command(tap, sub);
  Tick();
  Receive(first, 1, Report());
  EXPECT_EQ(Read(tap), Report());
  CloseByApp(second, 2);
  Tick();
  EXPECT_EQ(destinations, (std::vector<int>{2, 1}));
  EXPECT_EQ(writes, (std::vector<Packet>{start, start}));
  Receive(first, 1, Report());
  EXPECT_EQ(Read(tap), Report());
  Hangup(tap);
  Tick();
  EXPECT_EQ(writes.back(), Packet(sub.begin() + 3, sub.begin() + 30));
  close(first);
}

TEST_F(AacpTapTest, StartCarrierClosesDuringUnlockedWrite) {
  int first = Owner(1);
  int second = Owner(2);
  int tap = Attach();
  Receive(first, 1, Report());
  Receive(second, 2, Report());
  hooks.write = [second, write = hooks.write](int handle, bluetooth::aacp::Bytes data) {
    bool ok = write(handle, data);
    if (handle == 2) {
      CloseByApp(second, 2);
      return false;
    }
    return ok;
  };
  Command(tap, Subscription());
  Tick();
  Tick();
  EXPECT_EQ(destinations, (std::vector<int>{2, 1}));
  ASSERT_EQ(writes.size(), 2u);
  EXPECT_EQ(writes[0], writes[1]);
  Receive(first, 1, Report());
  EXPECT_EQ(Read(tap), Report());
  EXPECT_FALSE(pending);
  close(tap);
  close(first);
}

TEST_F(AacpTapTest, MotionWaitsForTrafficAndDefersToEitherOwner) {
  int first = Owner(1);
  int second = Owner(2);
  int tap = Attach();
  const auto sub = Subscription();
  const Packet start(sub.begin() + 30, sub.end());
  const Packet stop(sub.begin() + 3, sub.begin() + 30);
  Command(tap, sub);
  EXPECT_FALSE(pending);
  Receive(first, 1, kBattery);
  Receive(second, 2, Information(false));
  EXPECT_EQ(Read(tap), kBattery);
  EXPECT_EQ(Read(tap), Information(true));
  Tick();
  EXPECT_EQ(destinations, (std::vector<int>{2}));
  Receive(first, 1, Report());
  EXPECT_EQ(Read(tap), Report());
  Send(second, 2, start);
  Send(first, 1, start);
  Send(second, 2, stop);
  EXPECT_FALSE(pending);
  Send(first, 1, stop);
  Tick();
  EXPECT_EQ(destinations, (std::vector<int>{2, 1}));
  Command(tap, kUnsubscribe);
  Tick();
  EXPECT_EQ(writes, (std::vector<Packet>{start, start, stop}));
  Receive(first, 1, Report());
  Empty(tap);
  Command(tap, sub);
  Tick();
  Send(second, 2, start);
  Hangup(tap);
  EXPECT_FALSE(pending);
  EXPECT_EQ(writes.size(), 4u);
  close(first);
  close(second);
}

TEST_F(AacpTapTest, HangupStopsOnlyTapMotionAndFailuresLeaveOwnerLive) {
  int owner = Owner(1);
  Receive(owner, 1, kBattery);
  const auto sub = Subscription();
  int tap = Attach();
  Command(tap, sub);
  Tick();
  Hangup(tap);
  Tick();
  ASSERT_EQ(writes.size(), 2u);
  EXPECT_EQ(writes.back(), Packet(sub.begin() + 3, sub.begin() + 30));
  for (auto command : {Packet{1, 2}, Packet{0, 2}, Packet(58, 0)}) {
    tap = Attach();
    EXPECT_EQ(Read(tap), kBattery);
    Command(tap, command);
    ExpectClosed(tap);
  }
  EXPECT_FALSE(pending);
  tap = Attach();
  EXPECT_EQ(Read(tap), kBattery);
  write_ok = false;
  Command(tap, sub);
  Tick();
  ExpectClosed(tap);
  Receive(owner, 1, kBattery);
  tap = Attach();
  EXPECT_EQ(Read(tap), kBattery);
  Command(tap, sub);
  generation++;
  Tick();
  ExpectClosed(tap);
  EXPECT_EQ(writes.size(), 3u);
  Receive(owner, 1, kBattery);
  close(owner);
}

TEST_F(AacpTapTest, ChangeFormStopsWithOriginalServiceBeforeNewStart) {
  int owner = Owner(1);
  int tap = Attach();
  Receive(owner, 1, kBattery);
  const auto first = Subscription(0x0e, 0x4e);
  const auto second = Subscription(0x10, 0x10);
  Command(tap, first);
  Tick();
  Command(tap, second);
  Tick();
  Tick();
  ASSERT_EQ(writes.size(), 3u);
  EXPECT_EQ(writes[1], Packet(first.begin() + 3, first.begin() + 30));
  EXPECT_EQ(writes[2], Packet(second.begin() + 30, second.end()));
  Command(tap, kUnsubscribe);
  // A queued release cannot turn off motion that another app just requested.
  Send(owner, 1, writes[2]);
  Tick();
  EXPECT_EQ(writes.size(), 3u);
  close(owner);
  close(tap);
}

TEST_F(AacpTapTest, BackpressureDropsReportsAndClosesForMetadataReplay) {
  int owner = Owner(1);
  int tap = Attach();
  Receive(owner, 1, kBattery);
  EXPECT_EQ(Read(tap), kBattery);
  Command(tap, Subscription());
  Tick();
  int size = 4096;
  ASSERT_EQ(setsockopt(stack_fd, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size)), 0);
  auto report = Report();
  int filled = 0;
  while (send(stack_fd, report.data(), report.size(), MSG_DONTWAIT | MSG_NOSIGNAL) > 0) {
    ++filled;
  }
  ASSERT_EQ(errno, EAGAIN);
  ASSERT_GT(filled, 0);
  Receive(owner, 1, report);
  EXPECT_FALSE(pending);
  auto fresh = kBattery;
  fresh[9] = 81;
  Receive(owner, 1, fresh);
  for (int i = 0; i < filled; ++i) {
    EXPECT_EQ(Read(tap), report);
  }
  ExpectClosed(tap);
  Tick();
  tap = Attach();
  EXPECT_EQ(Read(tap), fresh);
  close(owner);
  close(tap);
}

TEST_F(AacpTapTest, CongestionAndStaleWork) {
  int owner = Owner(1);
  int tap = Attach();
  Receive(owner, 1, kBattery);
  EXPECT_EQ(Read(tap), kBattery);
  tBTA_JV data{};
  data.l2c_cong.cong = true;
  bluetooth::testing::btsock_l2cap_cbk_for_test(BTA_JV_L2CAP_CONG_EVT, &data, 1);
  Command(tap, Subscription());
  EXPECT_FALSE(pending);
  data.l2c_cong.cong = false;
  bluetooth::testing::btsock_l2cap_cbk_for_test(BTA_JV_L2CAP_CONG_EVT, &data, 1);
  CloseByApp(owner, 1);
  ExpectClosed(tap);
  owner = Owner(3);
  tap = Attach();
  Tick();
  EXPECT_TRUE(writes.empty());
  secure = false;
  Receive(owner, 3, kBattery);
  ExpectClosed(tap);
  close(owner);
}
}  // namespace

TEST_F(AacpYieldTest, RefusedUntilLastOrdinaryClientCloses) {
  const int first = Connect();
  ExpectRefusal();
  ClientInit(tBTA_JV_STATUS::SUCCESS, 1, 1);
  ExpectRefusal();
  ChannelOpened(1, 1);
  const int second = Connect();
  ExpectRefusal();
  CloseByApp(first, 1);
  ExpectRefusal();
  CloseByApp(second, 4);
  close(Connect(kHelper));
  EXPECT_EQ(connects, (std::vector<uint32_t>{1, 4, 7}));
  EXPECT_FALSE(pending);
}

TEST_F(AacpYieldTest, LateInitClosesOnlyHelperAndBothClientsWaitForItsCid) {
  const int helper = Connect(kHelper);
  const int first = Connect();
  const int second = Connect();
  ExpectClosed(helper);
  ExpectRefusal();
  Tick();
  EXPECT_EQ(connects.size(), 1u);

  OpenLowerChannel(0, 99);
  OpenLowerChannel(3, 1);
  StartMainThread();
  ClientInit(tBTA_JV_STATUS::SUCCESS, 3, 1);
  ChannelOpened(3, 1);
  EXPECT_FALSE(IsLowerChannelOpen(3));
  EXPECT_TRUE(IsLowerChannelOpen(0));
  EXPECT_EQ(closed_gap_handles, (std::vector<uint16_t>{3}));
  Tick();
  EXPECT_EQ(connects.size(), 1u);
  generation = 0;
  Tick();
  EXPECT_EQ(connects, (std::vector<uint32_t>{1, 2, 3}));
  EXPECT_FALSE(pending);
  close(first);
  close(second);
}

TEST_F(AacpYieldTest, YieldAfterInitDoesNotWaitForReusedCid) {
  const int helper = Connect(kHelper);
  ClientInit(tBTA_JV_STATUS::SUCCESS, 3, 1);
  OpenLowerChannel(3, 1);
  StartMainThread();
  const int client = Connect();
  EXPECT_FALSE(IsLowerChannelOpen(3));
  ExpectClosed(helper);
  Tick();
  EXPECT_EQ(connects.size(), 1u);
  ++generation;
  Tick();
  EXPECT_EQ(connects, (std::vector<uint32_t>{1, 2}));
  close(client);
}

TEST_F(AacpYieldTest, ClassicOpenDoesNotOverwriteCapturedCid) {
  const int helper = Connect(kHelper);
  ClientInit(tBTA_JV_STATUS::SUCCESS, 3, 1);
  ChannelOpened(3, 1);
  uint8_t buf[128];
  ASSERT_EQ(recv(helper, buf, sizeof(buf), MSG_DONTWAIT), 4);
  ASSERT_GT(recv(helper, buf, sizeof(buf), MSG_DONTWAIT), 0);
  const int client = Connect();
  ExpectClosed(helper);
  Tick();
  EXPECT_EQ(connects.size(), 1u);
  generation = 0;
  Tick();
  EXPECT_EQ(connects, (std::vector<uint32_t>{1, 2}));
  close(client);
}

TEST_F(AacpYieldTest, UnrelatedClientsAndInvalidPorts) {
  const int helper = Connect(kHelper);
  const RawAddress other("11:22:33:44:55:67");
  close(Connect(0, other));
  close(Connect(0, kTestAddress, 0x1003));
  close(Connect(BTSOCK_FLAG_LE_COC));
  int listener = -1;
  ASSERT_EQ(btsock_l2cap_listen("TestL2cap", kChannel, &listener, kHelper, kAppUid,
                                BTSOCK_DATA_PATH_NO_OFFLOAD, "TestL2cap", 0, 0, 0),
            BtifStatus());
  for (int port : {0x11000, 0x11001, -0xefff}) {
    int fd = -1;
    EXPECT_FALSE(btsock_l2cap_connect(kTestAddress, port, &fd, kHelper, kAppUid,
                                      BTSOCK_DATA_PATH_NO_OFFLOAD, "TestL2cap", 0, 0, 0));
    EXPECT_EQ(fd, -1);
  }
  EXPECT_FALSE(pending);
  EXPECT_EQ(connects, (std::vector<uint32_t>{1, 2, 3, 4}));
  close(Connect());
  EXPECT_TRUE(pending);
  ExpectClosed(helper);
  close(listener);
}

TEST_F(AacpYieldTest, LateInitFailureAllowsReplacementAfterWaiterCloses) {
  close(Connect(kHelper));
  CloseByApp(Connect(), 2);
  const int client = Connect();
  Tick();
  EXPECT_EQ(connects.size(), 1u);
  ClientInit(tBTA_JV_STATUS::FAILURE, GAP_INVALID_HANDLE, 1);
  Tick();
  EXPECT_EQ(connects, (std::vector<uint32_t>{1, 3}));
  close(client);
}

TEST_F(AacpYieldTest, PeerHangupBeforeSignalCancelsPendingConnect) {
  close(Connect(kHelper));
  close(Connect());
  ClientInit(tBTA_JV_STATUS::FAILURE, GAP_INVALID_HANDLE, 1);
  Tick();
  EXPECT_FALSE(pending);
  EXPECT_EQ(connects.size(), 1u);
  close(Connect(kHelper));
  EXPECT_EQ(connects.back(), 3u);
}

TEST_F(AacpYieldTest, DeadlineFailsAllWaiters) {
  close(Connect(kHelper));
  ClientInit(tBTA_JV_STATUS::SUCCESS, 3, 1);
  const int first = Connect();
  Tick(2980);
  const int second = Connect();
  Tick();
  EXPECT_FALSE(pending);
  ExpectClosed(first);
  ExpectClosed(second);
  EXPECT_EQ(connects.size(), 1u);
}

TEST_F(AacpYieldTest, FirstPostFailureKeepsHelperAndRepostFailureFailsClient) {
  const int helper = Connect(kHelper);
  fail_post = true;
  int fd = -1;
  EXPECT_FALSE(btsock_l2cap_connect(kTestAddress, kChannel, &fd, 0, kAppUid,
                                    BTSOCK_DATA_PATH_NO_OFFLOAD, "TestL2cap", 0, 0, 0));
  EXPECT_EQ(fd, -1);
  EXPECT_FALSE(pending);
  fail_post = false;
  const int client = Connect();
  ExpectClosed(helper);
  fail_post = true;
  Tick();
  ExpectClosed(client);
  EXPECT_FALSE(pending);
  EXPECT_EQ(connects.size(), 1u);
}

TEST_F(AacpYieldTest, CleanupInvalidatesPendingWorkAndOldCallbacks) {
  close(Connect(kHelper));
  close(Connect());
  btsock_l2cap_cleanup();
  btsock_l2cap_init(0, uid_set_);
  const int replacement = Connect(kHelper);
  ClientInit(tBTA_JV_STATUS::FAILURE, GAP_INVALID_HANDLE, 1);
  Tick();
  EXPECT_FALSE(pending);
  EXPECT_EQ(connects, (std::vector<uint32_t>{1, 3}));
  close(Connect());
  EXPECT_TRUE(pending);
  ExpectClosed(replacement);
}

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
