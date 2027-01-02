// SPDX-License-Identifier: Apache-2.0

#include "btif/include/btif_sock_rfc_test.h"

#include <gtest/gtest.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <span>
#include <vector>

#include "bta/include/bta_jv_co.h"
#include "btif/include/btif_sock_thread.h"
#include "btif/src/btif_sock_rfc_sensor.h"
#include "osi/include/allocator.h"
#include "stack/include/btm_client_interface.h"

namespace {
using namespace bluetooth::rfcomm_sensor;
using namespace std::chrono_literals;
using bluetooth::Uuid;
using bluetooth::testing::RfcTestSocket;
using Bytes = std::vector<uint8_t>;

Bytes Frame(uint8_t id, const Bytes& payload, uint16_t flags = 0) {
  const uint16_t header = (payload.size() + 3) | flags;
  Bytes result{kStart, static_cast<uint8_t>(header), static_cast<uint8_t>(header >> 8), id};
  result.insert(result.end(), payload.begin(), payload.end());
  const auto crc = Checksum(std::span(result).subspan(3));
  result.push_back(static_cast<uint8_t>(crc));
  result.push_back(static_cast<uint8_t>(crc >> 8));
  result.push_back(kEnd);
  return result;
}

Bytes Pose(size_t size, uint8_t count = 0) {
  Bytes data(size);
  data[0] = kPose;
  data[1] = count;
  const size_t offset = count ? 2 + 8 * (count - 1) : 1;
  if (offset + 1 < size) {
    data[offset] = 0x10;
    data[offset + 1] = 0x27;
  }
  return Frame(kEvent, data);
}

TEST(RfcSensorTest, CommandAndEveryFrameSplit) {
  constexpr std::array<uint8_t, 8> attach{0xfd, 4, 0, 0xc3, 0, 0x07, 0x43, 0xdd};
  EXPECT_EQ(attach, Command(kAttach));
  for (const auto& bytes : {Pose(10), Pose(38), Pose(19, 2), Frame(kStatus, Bytes(8))}) {
    for (size_t split = 1; split < bytes.size(); ++split) {
      FrameDecoder decoder;
      int frames = 0;
      auto receive = [&](auto frame, uint16_t) {
        EXPECT_EQ(bytes, Bytes(frame.begin(), frame.end()));
        ++frames;
      };
      decoder.Append(std::span(bytes).first(split), receive);
      EXPECT_EQ(0, frames);
      EXPECT_FALSE(decoder.AtFrameBoundary());
      decoder.Append(std::span(bytes).subspan(split), receive);
      EXPECT_EQ(1, frames);
      EXPECT_TRUE(decoder.AtFrameBoundary());
    }
  }
}

TEST(RfcSensorTest, RejectsBadLengthCrcAndTerminatorAndRecoversAtBound) {
  FrameDecoder decoder;
  int frames = 0;
  auto receive = [&](auto frame, uint16_t) {
    EXPECT_EQ(kStatus, frame[3]);
    ++frames;
  };
  auto bad = Pose(10);
  bad[5] ^= 1;
  decoder.Append(bad, receive);
  bad = Pose(10);
  bad.back() = 0;
  decoder.Append(bad, receive);
  decoder.Append(Bytes{kStart, 2, 0, kStart, 4, 0x80}, receive);
  EXPECT_FALSE(decoder.AtFrameBoundary());
  // A plausible but corrupt length must not grow the buffer or stall the next frame.
  decoder.Append(Bytes{kStart, 0xff, 3}, receive);
  const auto good = Frame(kStatus, Bytes(8));
  decoder.Append(good, receive);
  EXPECT_EQ(0, frames);
  decoder.Append(Bytes(kLengthMask + kEnvelopeSize, 0), receive);
  EXPECT_EQ(1, frames);
  decoder.Append(good, receive);
  EXPECT_EQ(2, frames);
  EXPECT_TRUE(decoder.AtFrameBoundary());
}

TEST(RfcSensorTest, OwnerCommandsAndPartialWritesProtectTheStream) {
  Stream stream;
  const auto start = Stream::Clock::time_point{} + 1s;
  Bytes writes;
  auto write = [&](uint8_t op) {
    writes.push_back(op);
    return true;
  };
  stream.demand = true;
  const auto attach = Command(kAttach);
  stream.ObserveOwner(std::span(attach).first(5), start);
  stream.Update(start, write);
  stream.ObserveOwner(std::span(attach).subspan(5), start);
  stream.Update(start + 4s, write);
  stream.ObserveOwner(Command(kKeepAlive), start + 4s);
  stream.Update(start + 5s, write);
  EXPECT_TRUE(writes.empty());
  stream.ObserveOwner(Command(kDetach), start + 6s);
  stream.Update(start + 6s, write);
  stream.Update(start + 8s, write);
  stream.Update(start + 9s, write);
  EXPECT_EQ((Bytes{kAttach, kKeepAlive, kAttach}), writes);
  stream.ObserveOwner(attach, start + 10s);
  stream.demand = false;
  stream.detach_deadline = start + 12s;
  stream.Update(start + 11s, write);
  EXPECT_EQ(3u, writes.size());
}

TEST(RfcSensorTest, InvalidAndFragmentedWritesNeverTriggerCommands) {
  Stream stream;
  const auto now = Stream::Clock::time_point{} + 1s;
  stream.demand = true;
  auto bad = Command(kDetach);
  bad[5] ^= 1;
  stream.ObserveOwner(bad, now);
  auto unexpected = [](uint8_t) {
    ADD_FAILURE() << "Wrote at an unverified boundary";
    return true;
  };
  stream.Update(now, unexpected);
  stream.ObserveOwner(Frame(kControl, {kAttach}, kFragmentFlag), now);
  stream.Update(now, unexpected);
  stream.ObserveOwner(Frame(kControl, {kAttach}, kResponseFlag), now);
  stream.Update(now, [](uint8_t op) {
    EXPECT_EQ(kAttach, op);
    return false;
  });
  EXPECT_FALSE(stream.started);
  stream.Update(now, [](uint8_t) { return true; });
  EXPECT_TRUE(stream.started);
  stream.demand = false;
  stream.detach_deadline = now + 2s;
  stream.Update(now, [](uint8_t op) {
    EXPECT_EQ(kDetach, op);
    return false;
  });
  EXPECT_TRUE(stream.started);
  stream.Update(now + 2s, unexpected);
  EXPECT_FALSE(stream.started);
}

constexpr int kSecure = BTSOCK_FLAG_ENCRYPT | BTSOCK_FLAG_AUTH;
constexpr int kTap = kSecure | BTSOCK_FLAG_RFCOMM_HEAD_TRACKER;
constexpr int kYield = BTSOCK_FLAG_RFCOMM_PREEMPTIBLE;
constexpr int kChannel = 7;
const RawAddress kPeer("11:22:33:44:55:66");
const Uuid kControlService = Uuid::FromString("2e73a4ad-332d-41fc-90e2-16bef06523f2").value();
const Uuid kLegacy = Uuid::FromString("00001102-0000-1000-8000-00805f9b34fd").value();
const Uuid kSerial = Uuid::FromString("00001101-0000-1000-8000-00805f9b34fb").value();

class RfcTapTest : public ::testing::Test {
protected:
  void SetUp() override {
    get_btm_client_interface().peer.BTM_GetConnectedTransportAddress = [](RawAddress addr) {
      return std::make_pair(addr, addr);
    };
    uids_ = uid_set_create();
    ASSERT_TRUE(btsock_rfc_init(0, uids_).isSuccess());
  }

  void TearDown() override {
    btsock_rfc_cleanup();
    for (int fd : fds_) {
      close(fd);
    }
    uid_set_destroy(uids_);
    get_btm_client_interface().peer.BTM_GetConnectedTransportAddress = previous_address_;
  }

  RfcTestSocket Open(const Uuid& service, int flags, int channel = kChannel,
                     const RawAddress& addr = kPeer) {
    auto socket = bluetooth::testing::open_rfc_socket_for_test(addr, service, channel, flags);
    if (socket.id) {
      fds_.push_back(socket.app_fd);
    }
    return socket;
  }

  static Bytes Read(int fd, size_t size) {
    Bytes bytes(size);
    const auto count = recv(fd, bytes.data(), size, MSG_DONTWAIT);
    EXPECT_EQ(static_cast<ssize_t>(size), count);
    return bytes;
  }

  static void ExpectIdle(int fd) {
    uint8_t byte;
    EXPECT_EQ(-1, recv(fd, &byte, 1, MSG_DONTWAIT));
    EXPECT_EQ(EAGAIN, errno);
  }

  static void ExpectClosed(int fd) {
    uint8_t byte;
    EXPECT_EQ(0, recv(fd, &byte, 1, MSG_DONTWAIT));
  }

  static void Close(RfcTestSocket socket) {
    btsock_rfc_signaled(socket.fd, SOCK_THREAD_FD_EXCEPTION, socket.id);
    ExpectClosed(socket.app_fd);
  }

  void Connect() {
    owner = Open(kControlService, kSecure);
    ASSERT_NE(0u, owner.id);
    Read(owner.app_fd, sizeof(int));
    tap = Open(kControlService, kTap);
    ASSERT_NE(0u, tap.id);
    Read(tap.app_fd, sizeof(int) + sizeof(sock_connect_signal_t));
  }

  void Incoming(const Bytes& data) {
    auto* packet = static_cast<BT_HDR*>(osi_calloc(sizeof(BT_HDR) + data.size()));
    packet->len = data.size();
    std::memcpy(packet->data, data.data(), data.size());
    ASSERT_EQ(1, bta_co_rfc_data_incoming(owner.id, packet));
    EXPECT_EQ(data, Read(owner.app_fd, data.size()));
  }

  void Demand(uint8_t command) {
    ASSERT_EQ(1, send(tap.app_fd, &command, 1, MSG_NOSIGNAL));
    ASSERT_TRUE(bluetooth::testing::read_rfc_demand_for_test(tap.id));
  }

  RfcTestSocket owner;
  RfcTestSocket tap;

private:
  decltype(get_btm_client_interface().peer.BTM_GetConnectedTransportAddress) previous_address_ =
          get_btm_client_interface().peer.BTM_GetConnectedTransportAddress;
  uid_set_t* uids_ = nullptr;
  std::vector<int> fds_;
};

TEST_F(RfcTapTest, OlderServicesYieldToRegularClientsAndNeverShare) {
  for (const auto& service : {kLegacy, kSerial}) {
    auto helper = Open(service, kYield);
    ASSERT_NE(0u, helper.id);
    Read(helper.app_fd, sizeof(int));
    EXPECT_EQ(0u, Open(service, kTap).id);
    auto regular = Open(service, kSecure);
    ASSERT_NE(0u, regular.id);
    ExpectClosed(helper.app_fd);
    ExpectIdle(regular.app_fd);
    EXPECT_EQ(0u, Open(service, kYield).id);
    bluetooth::testing::resume_rfc_yield_for_test(regular.id);
    Read(regular.app_fd, sizeof(int));
    EXPECT_EQ(0u, Open(service, kYield).id);
    EXPECT_EQ(0u, Open(kControlService, kTap).id);
    Close(regular);
  }
}

TEST_F(RfcTapTest, RequiresMatchingSecureSoftwarePortAndUuid) {
  for (const auto& service : {Uuid::kEmpty, kLegacy, kSerial, kControlService}) {
    auto existing = Open(service, service == kControlService ? 0 : kSecure);
    ASSERT_NE(0u, existing.id);
    Read(existing.app_fd, sizeof(int));
    EXPECT_EQ(0u, Open(kControlService, kTap).id);
    Close(existing);
  }
  ASSERT_NO_FATAL_FAILURE(Connect());
  EXPECT_EQ(0u, Open(kControlService, kTap).id);
  Close(tap);
  EXPECT_EQ(0u, Open(kControlService, kTap, kChannel + 1).id);
  EXPECT_EQ(0u, Open(kControlService, kTap, kChannel, RawAddress::kEmpty).id);
  EXPECT_EQ(0u, Open(Uuid::kEmpty, kTap).id);
  EXPECT_EQ(0u, Open(kControlService, BTSOCK_FLAG_RFCOMM_HEAD_TRACKER).id);
  EXPECT_EQ(0u, Open(kControlService, kTap | BTSOCK_FLAG_LE_COC).id);
  EXPECT_EQ(0u, Open(kControlService, kTap | BTSOCK_FLAG_L2CAP_TAP).id);
  EXPECT_EQ(0u, Open(kControlService, kTap | BTSOCK_FLAG_L2CAP_PREEMPTIBLE).id);
  EXPECT_EQ(0u, Open(kControlService, kTap | kYield).id);
  int fd = -1;
  EXPECT_FALSE(btsock_rfc_connect(kPeer, &kControlService, -1, &fd, kTap, 10001,
                                  BTSOCK_DATA_PATH_HARDWARE_OFFLOAD, "", 0, 0, 0)
                       .isSuccess());
  EXPECT_FALSE(btsock_rfc_connect(kPeer, &kControlService, kChannel, &fd, kTap, 10001,
                                  BTSOCK_DATA_PATH_NO_OFFLOAD, "", 0, 0, 0)
                       .isSuccess());
}

TEST_F(RfcTapTest, OwnerGetsAllBytesTapGetsOnlyValidatedReports) {
  ASSERT_NO_FATAL_FAILURE(Connect());
  const auto status = Frame(kStatus, Bytes(8));
  const auto extended = Frame(kExtendedStatus, Bytes(32), kResponseFlag);
  Incoming(Pose(10));
  Incoming(Frame(kStatus, Bytes(7)));
  Incoming(Frame(kExtendedStatus, Bytes(8), kFragmentFlag));
  const auto outer = Frame(0x77, status);
  Incoming(Bytes(outer.begin(), outer.end() - 3));
  Incoming(Bytes(outer.end() - 3, outer.end()));
  ExpectIdle(tap.app_fd);
  Incoming(status);
  Incoming(extended);
  EXPECT_EQ(status, Read(tap.app_fd, status.size()));
  EXPECT_EQ(extended, Read(tap.app_fd, extended.size()));
  Demand(kPoseOn);
  Incoming(Pose(9));
  Incoming(Pose(18, 2));
  Incoming(Pose(11, 0));
  Incoming(Frame(kEvent, Bytes(10)));
  auto corrupt = Pose(38);
  corrupt[5] ^= 1;
  Incoming(corrupt);
  ExpectIdle(tap.app_fd);
  auto poses = Pose(38);
  for (const auto& next : {Pose(10), Pose(19, 2)}) {
    poses.insert(poses.end(), next.begin(), next.end());
  }
  Incoming(Bytes(poses.begin(), poses.begin() + 6));
  ExpectIdle(tap.app_fd);
  Incoming(Bytes(poses.begin() + 6, poses.end()));
  EXPECT_EQ(poses, Read(tap.app_fd, poses.size()));
  Demand(kPoseOff);
  Incoming(Pose(38));
  ExpectIdle(tap.app_fd);
  Incoming(status);
  EXPECT_EQ(status, Read(tap.app_fd, status.size()));
}

TEST_F(RfcTapTest, RotatingEventHeadersPreserveCrcAndDemandChecks) {
  ASSERT_NO_FATAL_FAILURE(Connect());
  auto pose = Pose(38);
  pose[2] = 0xd4;
  Incoming(pose);
  ExpectIdle(tap.app_fd);
  Demand(kPoseOn);
  for (uint8_t high : {0x10, 0xd0, 0x90, 0x50, 0x94, 0xd4}) {
    pose[2] = high;
    Incoming(Bytes(pose.begin(), pose.begin() + 3));
    ExpectIdle(tap.app_fd);
    Incoming(Bytes(pose.begin() + 3, pose.end()));
    EXPECT_EQ(pose, Read(tap.app_fd, pose.size()));
  }
  auto bad = pose;
  bad[5] ^= 1;
  Incoming(bad);
  for (uint8_t high : {0x80, 0x98, 0xf4}) {
    pose[2] = high;
    Incoming(pose);
  }
  Incoming(Frame(kStatus, Bytes(8), 0xd400));
  ExpectIdle(tap.app_fd);
}

TEST_F(RfcTapTest, ClientFirstClearsDemandAndPartialFrame) {
  ASSERT_NO_FATAL_FAILURE(Connect());
  Demand(kPoseOn);
  const auto status = Frame(kStatus, Bytes(8));
  Incoming(Bytes(status.begin(), status.begin() + 5));
  Close(tap);
  tap = Open(kControlService, kTap);
  ASSERT_NE(0u, tap.id);
  Read(tap.app_fd, sizeof(int) + sizeof(sock_connect_signal_t));
  Incoming(Bytes(status.begin() + 5, status.end()));
  Incoming(Pose(38));
  ExpectIdle(tap.app_fd);
  Incoming(status);
  EXPECT_EQ(status, Read(tap.app_fd, status.size()));
}

TEST_F(RfcTapTest, OwnerFirstClosesClient) {
  ASSERT_NO_FATAL_FAILURE(Connect());
  Demand(kPoseOn);
  Close(owner);
  ExpectClosed(tap.app_fd);
  EXPECT_EQ(0u, Open(kControlService, kTap).id);
}

TEST_F(RfcTapTest, InvalidDemandCannotReachPeerOrChangeOrdinaryWrites) {
  ASSERT_NO_FATAL_FAILURE(Connect());
  const std::array<uint8_t, 3> invalid{kPoseOn, 2, kPoseOff};
  ASSERT_EQ(3, send(tap.app_fd, invalid.data(), invalid.size(), MSG_NOSIGNAL));
  btsock_rfc_signaled(tap.fd, SOCK_THREAD_FD_RD, tap.id);
  ExpectClosed(tap.app_fd);
  ExpectIdle(owner.fd);
  const std::array<uint8_t, 4> ordinary{0, 1, 2, 3};
  ASSERT_EQ(4, send(owner.app_fd, ordinary.data(), ordinary.size(), MSG_NOSIGNAL));
  std::array<uint8_t, 4> sent{};
  ASSERT_EQ(4, bta_co_rfc_data_outgoing(owner.id, sent.data(), sent.size()));
  EXPECT_EQ(ordinary, sent);
  Incoming(Bytes{0, 1, 2, 3});
}

TEST_F(RfcTapTest, BlockedTapClosesWithoutAffectingOwner) {
  ASSERT_NO_FATAL_FAILURE(Connect());
  const int size = 4096;
  ASSERT_EQ(0, setsockopt(tap.fd, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size)));
  std::array<uint8_t, 1024> block{};
  ssize_t total = 0;
  while (total < 1024 * 1024) {
    const auto n = send(tap.fd, block.data(), block.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
    if (n < 0) {
      ASSERT_EQ(EAGAIN, errno);
      break;
    }
    ASSERT_GT(n, 0);
    total += n;
  }
  ASSERT_LT(total, 1024 * 1024);
  Incoming(Frame(kStatus, Bytes(8)));
  Read(tap.app_fd, total);
  ExpectClosed(tap.app_fd);
  Incoming(Pose(10));
}
}  // namespace
