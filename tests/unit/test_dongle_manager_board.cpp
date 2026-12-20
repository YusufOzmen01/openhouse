#include <gtest/gtest.h>

#include "../../apps/doorman-dongle-manager/dongle.hpp"
#include "../../src/common/valve_radio.hpp"

namespace {
using openhouse::dongle::BoardName;
using openhouse::dongle::DongleState;

TEST(DongleManagerBoardTest, WiredSyncNeedsExactlyOneOfEachStrap) {
  struct Radio { DongleState state; };
  std::vector<Radio> group(3);
  group[0].state.wire.id = 4;
  group[1].state.wire.id = 1;
  for (int id : {0, 1, 2, 3, 4, 5, 6, 7, 255}) {
    group[2].state.wire.id = id;
    EXPECT_EQ(DongleState::HasSw3Straps(group), id == 3);
  }
  group[2].state.wire.id = 3;
  group.resize(4);
  EXPECT_FALSE(DongleState::HasSw3Straps(group));
  group.resize(2);
  EXPECT_FALSE(DongleState::HasSw3Straps(group));
}

TEST(DongleManagerBoardTest, WiredSyncNeedsTundraFirmwareAndKnownStraps) {
  DongleState state;
  state.softdeviceVariant = true;
  state.board = 25;
  state.hubPort = 4;
  ASSERT_TRUE(state.Tundra());
  EXPECT_EQ(lh::doorman_boards::ZipName(*state.FirmwareBoard()), "tundra.zip");
  std::array<uint8_t, 61> sync{};
  sync[38] = 1;
  EXPECT_EQ(state.WiredId(sync), 0);
  std::memcpy(sync.data() + 34, "SW3\1", 4);
  for (int id = 0; id < 8; ++id) {
    sync[38] = uint8_t(id);
    EXPECT_EQ(state.WiredId(sync), (id == 1 || id == 3 || id == 4) ? id : 0);
  }
  sync[38] = 1;
  for (int board : {23, 24}) {
    state.board = board;
    EXPECT_EQ(state.WiredId(sync), 0);
  }
}

TEST(DongleManagerBoardTest, Recv33UsesItsOwnBankUpdatePackage) {
  std::array<uint8_t, 61> info{};
  info[57] = 9;
  info[59] = 1;
  DongleState state;
  state.ReadBoardInfo(info);

  EXPECT_EQ(state.board, 9);
  EXPECT_EQ(BoardName(state.board, state.softdeviceVariant), "SK Cheesecake Receiver 33");
  EXPECT_EQ(BoardName(state.board), "SK Cheesecake Receiver 33");  // wireless repeater only reports its ID
  ASSERT_NE(state.FirmwareBoard(), nullptr);
  EXPECT_EQ(lh::doorman_boards::ZipName(*state.FirmwareBoard()), "sk_cheesecake_recv33.zip");
  EXPECT_TRUE(state.Banked());
  EXPECT_STREQ(lh::doorman_boards::BankEntry(state.bank), "bank-b.bin");

  info[6] = 1;
  state.ReadBoardInfo(info);
  EXPECT_EQ(BoardName(state.board, state.softdeviceVariant), "SK Cheesecake Receiver 33");
  EXPECT_EQ(state.FirmwareBoard(), nullptr);
}

TEST(DongleManagerBoardTest, ProMicroKeepsBothSoftDeviceLayouts) {
  std::array<uint8_t, 61> info{};
  DongleState state;
  state.ReadBoardInfo(info);
  EXPECT_EQ(BoardName(state.board, state.softdeviceVariant), "ProMicro nRF52840");
  ASSERT_NE(state.FirmwareBoard(), nullptr);
  EXPECT_EQ(lh::doorman_boards::ZipName(*state.FirmwareBoard()), "nosd.zip");

  info[6] = 1;
  state.ReadBoardInfo(info);
  ASSERT_NE(state.FirmwareBoard(), nullptr);
  EXPECT_EQ(lh::doorman_boards::ZipName(*state.FirmwareBoard()), "sd.zip");
}

TEST(DongleManagerBoardTest, UnreadAndUnrecognizedIdsCannotSelectFirmware) {
  DongleState state;
  EXPECT_EQ(BoardName(state.board), "Unknown board");
  EXPECT_EQ(state.FirmwareBoard(), nullptr);

  std::array<uint8_t, 61> info{};
  info[57] = 255;
  state.ReadBoardInfo(info);
  EXPECT_EQ(BoardName(state.board), "Unknown board (#255)");
  EXPECT_EQ(state.FirmwareBoard(), nullptr);
}

TEST(DongleManagerBoardTest, IndexAndNekoVrRadioBuildsUpdateFromTheInstaller) {
  std::array<uint8_t, 61> info{};
  info[57] = 23;  // nekovr
  info[6] = 1;
  DongleState state;
  state.ReadBoardInfo(info);
  EXPECT_TRUE(state.SingleImageRadio());

  info[57] = 4;  // Index radio
  state.ReadBoardInfo(info);
  EXPECT_TRUE(state.SingleImageRadio());

  info[57] = 9;  // Recv33
  info[6] = 0;
  state.ReadBoardInfo(info);
  EXPECT_FALSE(state.SingleImageRadio());
}

TEST(DongleManagerBoardTest, NekoVrReceiversHaveASyncedAndAnIndexHmdBuild) {
  std::array<uint8_t, 61> info{};
  info[6] = 1;
  info[57] = 23;  // nekovr: an Index HMD receiver's radio
  DongleState state;
  state.ReadBoardInfo(info);
  EXPECT_TRUE(state.NekoRadio());
  EXPECT_FALSE(state.NekoSync());
  ASSERT_NE(state.FirmwareBoard(), nullptr);
  EXPECT_EQ(lh::doorman_boards::ZipName(*state.FirmwareBoard()), "nekovr.zip");

  info[57] = 24;  // nekovr_sync: a synced receiver's radio
  state.ReadBoardInfo(info);
  EXPECT_TRUE(state.NekoRadio());
  EXPECT_TRUE(state.NekoSync());
  EXPECT_TRUE(state.SingleImageRadio());
  ASSERT_NE(state.FirmwareBoard(), nullptr);
  EXPECT_EQ(lh::doorman_boards::ZipName(*state.FirmwareBoard()), "nekovr_sync.zip");
  EXPECT_STREQ(state.FirmwareBoard()->bootloader, "valve_serial");

  // Both builds and the Index's are installed through Valve's bootloader, then update through their banks.
  info[59] = 2;
  state.ReadBoardInfo(info);
  EXPECT_TRUE(state.Banked());
  EXPECT_FALSE(state.ValveSingleImage());
  info[59] = 0;
  state.ReadBoardInfo(info);
  EXPECT_TRUE(state.ValveSingleImage());
}
// A synced receiver's radios all get the sync build's version back (one that lost it mid-install holds the reference's,
// or 0 with no valid application).
TEST(DongleManagerBoardTest, NekoVrSyncedRadiosAreSignedAtTheSyncVersion) {
  using lh::valve_radio::kNekoSyncVersion;
  using lh::valve_radio::NekoSignVersion;
  const std::vector<uint32_t> synced{1558748372, kNekoSyncVersion, 0, 1558748372};
  for (const uint32_t held : synced) {
    EXPECT_EQ(NekoSignVersion(true, held), kNekoSyncVersion);
    EXPECT_EQ(NekoSignVersion(false, held), held);   // an Index HMD receiver's radio: signed at what it holds, as before
  }
}

}  // namespace
