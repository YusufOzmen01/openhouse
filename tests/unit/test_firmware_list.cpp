#include <gtest/gtest.h>

#include "../../apps/openhouse-overlay/firmware_list.hpp"

namespace {
using openhouse::overlay::OldFirmwareIn;
using openhouse::viewer::Receiver;

Receiver Slot(const char* dongle, int slot, const char* device, bool linked) {
  Receiver r;
  r.serial = std::string(dongle) + "/" + std::to_string(slot);
  r.slot = slot;
  r.connected = device;
  r.linked = linked;
  r.firmware = 0x38;
  r.radio = 0x6A00002B;
  r.firmwareOld = r.radioOld = true;
  return r;
}

TEST(FirmwareList, CountsWhatIsOnAndKeepsTheRestApart) {
  const auto list = OldFirmwareIn({Slot("A", 0, "", false), Slot("A", 1, "ONE", true), Slot("B", 0, "TWO", true), Slot("B", 1, "", false)});
  ASSERT_EQ(list.on.size(), 4u);  // each dongle once, first
  EXPECT_EQ(list.on[0].dongle, "A");
  EXPECT_EQ(list.on[0].slot, -1);
  EXPECT_EQ(list.on[0].version, 0x38u);
  EXPECT_EQ(list.on[1].dongle, "B");
  EXPECT_EQ(list.on[2].device, "ONE");
  EXPECT_EQ(list.on[2].version, 0x6A00002Bu);
  EXPECT_EQ(list.on[3].device, "TWO");
  ASSERT_EQ(list.off.size(), 2u);
  EXPECT_EQ(list.off[0].dongle, "A");
  EXPECT_EQ(list.off[0].slot, 0);
  EXPECT_EQ(list.off[1].dongle, "B");
}

TEST(FirmwareList, FollowsADeviceTurnedOnOffAndUpdated) {
  Receiver r = Slot("A", 0, "", false);
  r.firmwareOld = false;
  EXPECT_TRUE(OldFirmwareIn({r}).on.empty());
  EXPECT_EQ(OldFirmwareIn({r}).off.size(), 1u);
  r.linked = true;
  EXPECT_EQ(OldFirmwareIn({r}).on.size(), 1u);
  EXPECT_TRUE(OldFirmwareIn({r}).off.empty());
  r.radioOld = false;
  EXPECT_TRUE(OldFirmwareIn({r}).on.empty());
  EXPECT_TRUE(OldFirmwareIn({r}).off.empty());
}

TEST(FirmwareList, LeavesOutOtherDonglesEmptySlotsAndUnknownVersions) {
  Receiver valve = Slot("V", 0, "ONE", true), empty = Slot("A", 0, "", false), unknown = Slot("A", 1, "TWO", true);
  valve.slot = -1;
  empty.paired = false;
  empty.firmwareOld = false;
  unknown.firmware = 0;
  unknown.radio = 0;
  const auto list = OldFirmwareIn({valve, empty, unknown});
  EXPECT_TRUE(list.on.empty());
  EXPECT_TRUE(list.off.empty());
}
}  // namespace
