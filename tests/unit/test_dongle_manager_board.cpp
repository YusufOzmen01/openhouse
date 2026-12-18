#include <gtest/gtest.h>

#include "../../apps/doorman-dongle-manager/dongle.hpp"
#include "../../src/common/valve_radio.hpp"
#include "../../apps/openhouse-updater/sw3.hpp"
#include "../../src/common/nordic_dfu.hpp"

namespace {
using openhouse::dongle::BoardName;
using openhouse::dongle::DongleState;

TEST(DongleManagerBoardTest, Sw3HasItsOwnUpdatePackage) {
  DongleState state;
  std::array<uint8_t, 61> info{};
  info[6] = 1;
  info[57] = 25;
  info[59] = 2;
  state.ReadBoardInfo(info);
  state.hubPort = 4;
  ASSERT_TRUE(state.Sw3Radio());
  EXPECT_TRUE(state.ReceiverRadio());
  EXPECT_FALSE(state.NekoRadio());
  EXPECT_FALSE(state.ValveSingleImage());
  EXPECT_EQ(lh::doorman_boards::ZipName(*state.FirmwareBoard()), "sw3.zip");
  EXPECT_STREQ(lh::doorman_boards::BankEntry(state.bank), "bank-a.bin");
}

TEST(DongleManagerBoardTest, Sw3InstallRequiresTheTestedHubAndAllThreePorts) {
  using openhouse::updater::CanInstallSw3;
  DongleState a, b, c;
  std::vector<const DongleState*> group{&a, &b, &c};
  for (auto* r : {&a, &b, &c}) {
    r->open = r->softdeviceVariant = r->tundraHub = true;
    r->bank = 1;
    r->board = 24;
    r->firmware = 0x58;
    r->hub = "hub";
  }
  a.serial = "A"; b.serial = "B"; c.serial = "C";
  a.hubPort = 1; b.hubPort = 2; c.hubPort = 4;
  EXPECT_TRUE(CanInstallSw3(group));
  EXPECT_FALSE(CanInstallSw3({&a, &b}));
  for (auto parent : {"1a86:8091", "1a86:809e", "1a40:0201"}) {
    EXPECT_EQ(lh::dfu::ParseNekoVrHubPort(parent, "1-2.4", &c.tundraHub), 4);
    EXPECT_FALSE(CanInstallSw3(group));
  }
  EXPECT_EQ(lh::dfu::ParseNekoVrHubPort("1a40:0101", "1-2.4", &c.tundraHub), 4);
  EXPECT_TRUE(CanInstallSw3(group));
  c.hubPort = 2;
  EXPECT_FALSE(CanInstallSw3(group));
  c.hubPort = 4;
  c.hub = "other";
  EXPECT_FALSE(CanInstallSw3(group));
  c.hub = a.hub;
  c.bank = 0;
  EXPECT_FALSE(CanInstallSw3(group));
  c.bank = 2;
  c.board = 23;
  EXPECT_FALSE(CanInstallSw3(group));
  c.board = 25;
  EXPECT_TRUE(CanInstallSw3(group));  // retry one interrupted conversion
  a.board = b.board = 25;
  EXPECT_FALSE(CanInstallSw3(group));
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
