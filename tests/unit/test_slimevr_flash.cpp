#include <gtest/gtest.h>

#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "common/doorman_boards.hpp"
#include "common/nordic_dfu.hpp"
#include "common/slimevr_flash.hpp"

namespace {
using namespace lh::doorman_boards;
using namespace lh::slimevr_flash;

TEST(SlimeVrFlashTest, XiaoBleRemovedAndMarkedUnsupported) {
  for (const auto& b : kBoards) {
    EXPECT_STRNE(b.name, "xiao_ble");
    EXPECT_STRNE(b.name, "xiao_ble_sd");
  }
  EXPECT_EQ(BySlimeVrBoard("xiao_ble", "xiao_ble/nrf52840"), nullptr);
  const std::string reason = SlimeVrUnsupportedReason("xiao_ble", "xiao_ble/nrf52840");
  EXPECT_FALSE(reason.empty());
  EXPECT_NE(reason.find("0x27000"), std::string::npos);
}

TEST(SlimeVrFlashTest, BySlimeVrBoardExactTokenMatchingOnly) {
  const Board* fox = BySlimeVrBoard("foxdongle_uf2", "");
  ASSERT_NE(fox, nullptr);
  EXPECT_STREQ(fox->name, "foxdongle");

  // Unrecognized board revision must not match via substring.
  EXPECT_EQ(BySlimeVrBoard("foxdongle_uf2_rev2", ""), nullptr);
  EXPECT_EQ(BySlimeVrBoard("sk_cheesecake_recv33_v2", "sk_cheesecake_recv33_v2/nrf52833/uf2"), nullptr);

  // Target prefix before '/' should match exact token.
  const Board* sk33 = BySlimeVrBoard("", "sk_cheesecake_recv33/nrf52833/uf2");
  ASSERT_NE(sk33, nullptr);
  EXPECT_STREQ(sk33->name, "sk_cheesecake_recv33");
  EXPECT_STREQ(sk33->soc, "nrf52833");

  const Board* proMicro = BySlimeVrBoard("promicro_uf2", "promicro_uf2/nrf52840");
  ASSERT_NE(proMicro, nullptr);
  EXPECT_STREQ(proMicro->name, "nosd");

  const Board* pca = BySlimeVrBoard("nrf52840dongle_nrf52840", "");
  ASSERT_NE(pca, nullptr);
  EXPECT_STREQ(pca->name, "pca10059");

  const Board* pcaV4 = BySlimeVrBoard("nrf52840dongle", "nrf52840dongle/nrf52840");
  ASSERT_NE(pcaV4, nullptr);
  EXPECT_STREQ(pcaV4->name, "pca10059");

  EXPECT_EQ(BySlimeVrBoard("butterfly_p1_uf2", ""), nullptr);
  EXPECT_FALSE(SlimeVrUnsupportedReason("butterfly_p1_uf2", "").empty());
  EXPECT_EQ(BySlimeVrBoard("butterfly_p3", ""), nullptr);
  EXPECT_FALSE(SlimeVrUnsupportedReason("butterfly_p3", "").empty());
}

TEST(SlimeVrFlashTest, AutoDetectsAllSlimeVrBoardsRegardlessOfMenuOrLayout) {
  for (const auto& board : kBoards) {
    if (!board.slimevrBoard[0]) continue;
    const std::string target = std::string(board.slimevrBoard) + "/" + board.soc;
    const auto* detected = AutoDetectBoard(board.slimevrBoard, target);
    ASSERT_NE(detected, nullptr) << target;
    EXPECT_EQ(detected->id, board.id) << target;  // SoftDevice variant is chosen later from the bootloader.
  }
  EXPECT_EQ(AutoDetectBoard("legacy_name", "sk_cheesecake_recv33/nrf52833/uf2"), Named("sk_cheesecake_recv33"));
}

TEST(SlimeVrFlashTest, AutoDetectionRejectsIncompleteUnsupportedOrConflictingInfo) {
  EXPECT_EQ(AutoDetectBoard("sk_cheesecake_recv33", ""), nullptr);
  EXPECT_EQ(AutoDetectBoard("", "promicro_uf2/nrf52840"), nullptr);
  EXPECT_EQ(AutoDetectBoard("unknown", "unknown/nrf52833"), nullptr);
  EXPECT_EQ(AutoDetectBoard("butterfly_p3", "sk_cheesecake_recv33/nrf52833"), nullptr);
  EXPECT_EQ(AutoDetectBoard("sk_cheesecake_recv33", "foxdongle33_uf2/nrf52833"), nullptr);
  EXPECT_EQ(AutoDetectBoard("sk_cheesecake_recv33", "sk_cheesecake_recv33/nrf52840/uf2"), nullptr);
  EXPECT_EQ(AutoDetectBoard("promicro_uf2", "promicro_uf2/NRF52833"), nullptr);
}

TEST(SlimeVrFlashTest, ValidateUf2LayoutRefusesUnknownOrMissingSoftDeviceVariant) {
  const Board* sk33 = BySlimeVrBoard("sk_cheesecake_recv33", "");
  ASSERT_NE(sk33, nullptr);
  EXPECT_EQ(FindExact(sk33->id, true), nullptr);
  ASSERT_NE(FindExact(sk33->id, false), nullptr);

  const Board* chosen = nullptr;
  std::string err;
  // Unknown SoftDevice status from INFO_UF2.TXT must fail.
  EXPECT_FALSE(ValidateUf2Layout(sk33->id, "", &chosen, &err));
  EXPECT_FALSE(err.empty());

  // SoftDevice present on a board without a packaged _sd variant must fail (no fallback).
  err.clear();
  EXPECT_FALSE(ValidateUf2Layout(sk33->id, "S140 6.1.1", &chosen, &err));
  EXPECT_FALSE(err.empty());

  // Exact no-SD match succeeds.
  err.clear();
  EXPECT_TRUE(ValidateUf2Layout(sk33->id, "not found", &chosen, &err));
  ASSERT_NE(chosen, nullptr);
  EXPECT_STREQ(chosen->name, "sk_cheesecake_recv33");
  EXPECT_FALSE(chosen->softdevice);

  // Any SoftDevice version: the installer jumps from its end to the stub.
  EXPECT_TRUE(ValidateUf2Layout(0, "S140 7.3.0", &chosen, &err));
  EXPECT_TRUE(ValidateUf2Layout(5, "S132 5.1.0", &chosen, &err));
  EXPECT_TRUE(ValidateUf2Layout(6, "S140 7.2.0", &chosen, &err));
  EXPECT_TRUE(ValidateUf2Layout(6, "S140 6.1.1", &chosen, &err));
  // Seeed's XIAO bootloader says "S140 version 6.1.1"
  EXPECT_TRUE(ValidateUf2Layout(0, "S140 version 6.1.1", &chosen, &err));
  EXPECT_TRUE(ValidateUf2Layout(0, "S140 VERSION 6.1.1", &chosen, &err));

  // Pro Micro has both variants: exact match selects the requested variant.
  EXPECT_TRUE(ValidateUf2Layout(0, "not found", &chosen, &err));
  ASSERT_NE(chosen, nullptr);
  EXPECT_STREQ(chosen->name, "nosd");
  EXPECT_FALSE(chosen->softdevice);

  EXPECT_TRUE(ValidateUf2Layout(0, "S140 6.1.1", &chosen, &err));
  ASSERT_NE(chosen, nullptr);
  EXPECT_STREQ(chosen->name, "sd");
  EXPECT_TRUE(chosen->softdevice);
}

TEST(SlimeVrFlashTest, SelectNewUf2DriveDisambiguatesBySerialAndChecksSoc) {
  const std::vector<Uf2Candidate> before = {{"D:\\", "0000000000000001", false, true}};
  size_t idx = 99;
  std::string err;

  // Unrelated dongle with different serial entering UF2 must be ignored (Wait, never flash wrong device).
  const std::vector<Uf2Candidate> wrongSerial = {
      {"D:\\", "0000000000000001", false, true},
      {"E:\\", "BBBBBBBBBBBBBBBB", true, false},
  };
  EXPECT_EQ(SelectNewUf2Drive(before, wrongSerial, "AAAAAAAAAAAAAAAA", "nrf52833", &idx, &err), PickStatus::Wait);

  // Two simultaneous bootloaders where one matches expected serial: pick ONLY the matching one.
  const std::vector<Uf2Candidate> twoWithMatch = {
      {"D:\\", "0000000000000001", false, true},
      {"E:\\", "BBBBBBBBBBBBBBBB", true, false},
      {"F:\\", "AAAAAAAAAAAAAAAA", true, false},
  };
  EXPECT_EQ(SelectNewUf2Drive(before, twoWithMatch, "aaaaaaaaaaaaaaaa", "nrf52833", &idx, &err), PickStatus::Matched);
  EXPECT_EQ(idx, 2u);

  // Two simultaneous bootloaders without serial info: fail instead of guessing.
  const std::vector<Uf2Candidate> twoAmbiguous = {
      {"D:\\", "0000000000000001", false, true},
      {"E:\\", "", true, false},
      {"F:\\", "", true, false},
  };
  EXPECT_EQ(SelectNewUf2Drive(before, twoAmbiguous, "AAAAAAAAAAAAAAAA", "nrf52833", &idx, &err), PickStatus::Wait);
  std::vector<Uf2Candidate> arrivals = {twoAmbiguous.back()};
  EXPECT_EQ(SelectNewUf2Drive(before, arrivals, "AAAAAAAAAAAAAAAA", "nrf52833", &idx, &err), PickStatus::Wait);
  arrivals.push_back(twoWithMatch.back());
  EXPECT_EQ(SelectNewUf2Drive(before, arrivals, "AAAAAAAAAAAAAAAA", "nrf52833", &idx, &err), PickStatus::Matched);
  EXPECT_EQ(idx, 1u);

  // Swapped 32-bit DEVICEID halves still match.
  const std::vector<Uf2Candidate> swapped = {
      {"E:\\", "5566778811223344", true, false},
  };
  EXPECT_EQ(SelectNewUf2Drive({}, swapped, "1122334455667788", "nrf52833", &idx, &err), PickStatus::Matched);
  EXPECT_EQ(idx, 0u);

  // SoC mismatch must fail even if serial matches.
  err.clear();
  const std::vector<Uf2Candidate> wrongSoc = {
      {"E:\\", "AAAAAAAAAAAAAAAA", false, true},
  };
  EXPECT_EQ(SelectNewUf2Drive({}, wrongSoc, "AAAAAAAAAAAAAAAA", "nrf52833", &idx, &err), PickStatus::Error);
  EXPECT_FALSE(err.empty());
}

TEST(SlimeVrFlashTest, SelectNewNordicDfuPortDisambiguatesAndHandlesDeviceAddr) {
  const std::vector<SerialCandidate> before = {{"COM3", "111111111111"}};
  size_t idx = 99;
  std::string err;

  // Single new Nordic DFU port exposing 12-char DEVICEADDR while SlimeVR CDC exposed 16-char DEVICEID.
  const std::vector<SerialCandidate> singleDeviceAddr = {
      {"COM3", "111111111111"},
      {"COM9", "E1A2B3C4D5F6", "usb/1"},
  };
  EXPECT_EQ(SelectNewNordicDfuPort(before, singleDeviceAddr, "1122334455667788", "usb/1", &idx, &err), PickStatus::Matched);
  EXPECT_EQ(idx, 1u);

  // Without a matching physical port, wait for the intended device.
  const std::vector<SerialCandidate> twoDeviceAddr = {
      {"COM3", "111111111111"},
      {"COM9", "E1A2B3C4D5F6"},
      {"COM10", "AABBCCDDEEFF"},
  };
  EXPECT_EQ(SelectNewNordicDfuPort(before, twoDeviceAddr, "1122334455667788", "usb/1", &idx, &err), PickStatus::Wait);
  std::vector<SerialCandidate> arrivals = {{"COM10", "AABBCCDDEEFF", "usb/2"}};
  EXPECT_EQ(SelectNewNordicDfuPort({}, arrivals, "1122334455667788", "usb/1", &idx, &err), PickStatus::Wait);
  arrivals.push_back(singleDeviceAddr.back());
  EXPECT_EQ(SelectNewNordicDfuPort({}, arrivals, "1122334455667788", "usb/1", &idx, &err), PickStatus::Matched);
  EXPECT_EQ(idx, 1u);

  // Unrelated same-length serial is ignored.
  const std::vector<SerialCandidate> unrelatedSameLen = {
      {"COM9", "BBBBBBBBBBBBBBBB"},
  };
  EXPECT_EQ(SelectNewNordicDfuPort({}, unrelatedSameLen, "AAAAAAAAAAAAAAAA", "usb/1", &idx, &err), PickStatus::Wait);

  // Two ports where one matches exact serial: pick ONLY the matching one.
  const std::vector<SerialCandidate> twoWithExact = {
      {"COM9", "BBBBBBBBBBBBBBBB"},
      {"COM10", "AAAAAAAAAAAAAAAA"},
  };
  EXPECT_EQ(SelectNewNordicDfuPort({}, twoWithExact, "AAAAAAAAAAAAAAAA", "usb/1", &idx, &err), PickStatus::Matched);
  EXPECT_EQ(idx, 1u);
}

TEST(SlimeVrFlashTest, MatchesExpectedDoormanRequiresTargetIdentityBoardAndVersion) {
  const std::set<std::string> before = {"EXISTING00000001"};

  // Pre-existing healthy dongle stays plugged in while flashed target never returns: must NOT pass!
  const DoormanProbe existing = {"EXISTING00000001", 9, 0x0033};
  EXPECT_FALSE(MatchesExpectedDoorman(existing, "TARGET0000000002", 9, 0x0033, before));
  EXPECT_FALSE(MatchesExpectedDoorman(existing, "", 9, 0x0033, before));

  // Target returns with wrong board ID or wrong firmware version or firmware == 0: must NOT pass.
  EXPECT_FALSE(MatchesExpectedDoorman({"TARGET0000000002", 9, 0}, "TARGET0000000002", 9, 0x0033, before));
  EXPECT_FALSE(MatchesExpectedDoorman({"TARGET0000000002", 0, 0x0033}, "TARGET0000000002", 9, 0x0033, before));
  EXPECT_FALSE(MatchesExpectedDoorman({"TARGET0000000002", 9, 0x0032}, "TARGET0000000002", 9, 0x0033, before));

  // Exact match (both raw and OHDG- prefixed) passes.
  EXPECT_TRUE(MatchesExpectedDoorman({"TARGET0000000002", 9, 0x0033}, "target0000000002", 9, 0x0033, before));
  EXPECT_TRUE(MatchesExpectedDoorman({"OHDG-TARGET0000000002", 9, 0x0033}, "TARGET0000000002", 9, 0x0033, before));

  // A new dongle with the right board and version must also be at the selected physical port.
  const DoormanProbe newlyConnected = {"NEWDONGLE0000003", 9, 0x0033};
  EXPECT_FALSE(MatchesExpectedDoorman(newlyConnected, "", 9, 0x0033, before));
  EXPECT_FALSE(MatchesExpectedDoorman(newlyConnected, "", 9, 0x0033, before, "usb/1", "usb/2"));
  EXPECT_TRUE(MatchesExpectedDoorman(newlyConnected, "", 9, 0x0033, before, "usb/1", "usb/1"));
  EXPECT_FALSE(MatchesExpectedDoorman(existing, "", 9, 0x0033, before, "usb/1", "usb/1"));
}

TEST(SlimeVrFlashTest, ParseSlimeVrInfoRequiresCompleteTerminatedLines) {
  std::string board, target;
  bool complete = false;

  // Segmented chunk without trailing newline must not mark complete.
  ParseSlimeVrInfo("Board: sk_cheesecake", &board, &target, &complete);
  EXPECT_FALSE(complete);

  // Complete Board line, truncated Target line (missing '\n'): still incomplete.
  ParseSlimeVrInfo("Board: sk_cheesecake_recv33\r\nTarget: sk_cheesecake_recv33/nrf528", &board, &target, &complete);
  EXPECT_FALSE(complete);

  EXPECT_TRUE(board.empty());
  EXPECT_TRUE(target.empty());
  EXPECT_EQ(BySlimeVrBoard(board, target), nullptr);

  // Both lines terminated with '\n': complete and parsed cleanly.
  ParseSlimeVrInfo(
      "*** SlimeVR nRF Receiver ***\r\n"
      "Board: sk_cheesecake_recv33\r\n"
      "Target: sk_cheesecake_recv33/nrf52833/uf2\r\n",
      &board, &target, &complete);
  EXPECT_TRUE(complete);
  EXPECT_EQ(board, "sk_cheesecake_recv33");
  EXPECT_EQ(target, "sk_cheesecake_recv33/nrf52833/uf2");
}

TEST(SlimeVrFlashTest, HasVerificationIdentityRejectsMissingIdentityBeforeWrite) {
  const Board* sk33 = BySlimeVrBoard("sk_cheesecake_recv33", "");
  ASSERT_NE(sk33, nullptr);
  const Board* pca = FindExact(2, false);
  ASSERT_NE(pca, nullptr);
  const Board* idx = Find(4, true);
  ASSERT_NE(idx, nullptr);

  std::string err;
  // Manual UF2 drive without serial and without location must be rejected before copying.
  EXPECT_FALSE(HasVerificationIdentity("", "", *sk33, &err));
  EXPECT_FALSE(err.empty());

  // Manual Nordic DFU port without serial and without physical location must be rejected before flashing.
  err.clear();
  EXPECT_FALSE(HasVerificationIdentity("", "   ", *pca, &err));
  EXPECT_FALSE(err.empty());

  // Serial or physical location satisfies pre-write verification identity.
  EXPECT_TRUE(HasVerificationIdentity("AE7E8D2A14AB5532", "", *sk33, &err));
  EXPECT_TRUE(HasVerificationIdentity("", "PCIROOT(0)#PCI(1400)#USBROOT(0)#USB(5)", *pca, &err));

  // Valve Index radio conversion is exempt because its identity changes on conversion.
  EXPECT_TRUE(HasVerificationIdentity("", "", *idx, &err));
}

TEST(NekoVrHubTest, PortFromTheReceiverHubOnly) {
  using lh::dfu::ParseNekoVrHubPort;
  // Windows: the hub's instance id, the radio's location path.
  EXPECT_EQ(ParseNekoVrHubPort("USB\\VID_1A86&PID_8091\\5&2A3B1C&0&3", "PCIROOT(0)#PCI(1400)#USBROOT(0)#USB(2)#USB(3)"), 3);
  EXPECT_EQ(ParseNekoVrHubPort("usb\\vid_1a86&pid_809e\\5&1&0&2", "PCIROOT(0)#PCI(1400)#USBROOT(0)#USB(2)#USB(7)"), 7);
  // A Terminus FE 2.1 7-radio receiver (a user's, from their USB device dump).
  EXPECT_EQ(ParseNekoVrHubPort("USB\\VID_1A40&PID_0201\\6&1abbe2eb&0&2", "PCIROOT(0)#PCI(0801)#PCI(0003)#USBROOT(0)#USB(2)#USB(6)"), 6);
  // Linux: the parent's idVendor:idProduct, the radio's sysfs dir (dots in the PCI part don't count).
  EXPECT_EQ(ParseNekoVrHubPort("1a86:8091", "/sys/devices/pci0000:00/0000:00:14.0/usb1/1-2/1-2.4"), 4);
  // a Tundra SW receiver on a Microchip USB2517
  EXPECT_EQ(ParseNekoVrHubPort("USB\\VID_0424&PID_2517\\6&c1a2e2f&0&3", "PCIROOT(0)#PCI(0801)#USBROOT(0)#USB(3)#USB(5)"), 5);
  EXPECT_EQ(ParseNekoVrHubPort("0424:2517", "/sys/devices/pci0000:00/0000:00:14.0/usb1/1-3/1-3.7"), 7);
  EXPECT_EQ(ParseNekoVrHubPort("1a86:809e", "/sys/devices/pci0000:00/0000:00:14.0/usb1/1-2/1-2.1/1-2.1.6"), 6);
  EXPECT_EQ(ParseNekoVrHubPort("1a40:0201", "/sys/devices/pci0000:00/0000:00:14.0/usb1/1-2/1-2.3"), 3);
  // Any other parent: not a NekoVR radio.
  EXPECT_EQ(ParseNekoVrHubPort("USB\\VID_05E3&PID_0610\\5&1&0&2", "PCIROOT(0)#USBROOT(0)#USB(2)#USB(3)"), 0);
  EXPECT_EQ(ParseNekoVrHubPort("1d6b:0002", "/sys/devices/pci0000:00/0000:00:14.0/usb1/1-2"), 0);
  EXPECT_EQ(ParseNekoVrHubPort("1a86:8091", "/sys/devices/pci0000:00/0000:00:14.0/usb1/1-2"), 0);
  EXPECT_EQ(ParseNekoVrHubPort("1a86:8091", ""), 0);
}

}  // namespace

namespace {
std::vector<uint8_t> Block(uint32_t addr, uint32_t no, uint32_t count, uint8_t fill) {
  std::vector<uint8_t> b(512, 0);
  Wr32(b.data(), 0x0A324655u); Wr32(b.data() + 4, 0x9E5D5157u); Wr32(b.data() + 8, 0x2000);
  Wr32(b.data() + 12, addr); Wr32(b.data() + 16, 256); Wr32(b.data() + 20, no); Wr32(b.data() + 24, count);
  Wr32(b.data() + 28, 0xADA52840u); Wr32(b.data() + 508, 0x0AB16F30u);
  for (int i = 0; i < 256; ++i) b[32 + i] = fill;
  return b;
}
}  // namespace

TEST(SlimeVrFlashTest, SoftDeviceEndReadsTheInfoStruct) {
  std::vector<uint8_t> cur;
  for (uint32_t a = 0x1000; a < 0x4000; a += 256) {
    auto b = Block(a, 0, 0, 0xFF);
    if (a == 0x3000) { Wr32(b.data() + 32 + 4, 0x51B1E5DBu); Wr32(b.data() + 32 + 8, 0x23000); }
    cur.insert(cur.end(), b.begin(), b.end());
  }
  uint32_t end = 0;
  ASSERT_TRUE(SoftDeviceEnd(cur, &end));
  EXPECT_EQ(end, 0x23000u);
  cur[32 * 512 + 32 + 4] = 0;   // magic gone: no SoftDevice
  EXPECT_FALSE(SoftDeviceEnd(cur, &end));
  EXPECT_FALSE(SoftDeviceEnd({}, &end));
}

TEST(SlimeVrFlashTest, AddSoftDeviceJumpCopiesTheStubVectors) {
  std::vector<uint8_t> img;
  for (auto b : {Block(0x27000, 0, 3, 0xAA), Block(0x27100, 1, 3, 0xBB), Block(0x8E000, 2, 3, 0xCC)}) img.insert(img.end(), b.begin(), b.end());
  std::string err;
  auto same = img;
  ASSERT_TRUE(AddSoftDeviceJump(&same, 0x27000, &err));
  EXPECT_EQ(same, img);
  EXPECT_FALSE(AddSoftDeviceJump(&same, 0x28000, &err));
  ASSERT_TRUE(AddSoftDeviceJump(&img, 0x23000, &err));
  ASSERT_EQ(img.size(), 4u * 512);
  EXPECT_EQ(Rd32(img.data() + 12), 0x23000u);
  EXPECT_EQ(img[32], 0xAA);
  for (uint32_t i = 0; i < 4; ++i) {
    EXPECT_EQ(Rd32(img.data() + i * 512 + 20), i);
    EXPECT_EQ(Rd32(img.data() + i * 512 + 24), 4u);
  }
}

// ---- a leftover SoftDevice under a build that has no place for one (issue 319) ----
namespace {

constexpr const char* kAeroModel = "SlimeVR SlimeNRF Receiver AeroRX R1";
constexpr const char* kAeroId = "slimevr-aerorx-receiver-r1";

// The Adafruit UF2 bootloader from 0.4.0 on, as far as an install goes (src/usb/uf2/ghostfat.c write_block,
// src/flash_nrf5x.c, src/main.c, bootloader.c bootloader_app_start): blocks go through a one-page cache, which is
// written when a block for another page comes or the last block is in; which app starts follows the magic at 0x3004.
struct Uf2BootloaderModel {
  std::vector<uint8_t> flash = std::vector<uint8_t>(0x100000, 0xFF);
  uint32_t family = 0xADA52840u;
  uint32_t page = ~0u, count = 0;
  std::vector<uint8_t> cache;
  std::set<uint32_t> written;
  bool done = false;
  bool early = false;   // the SoftDevice's vectors were written with its magic still there

  void Flush() {
    if (page == ~0u) return;
    early |= page < 0x3000 && SoftDevice();
    std::copy(cache.begin(), cache.end(), flash.begin() + page);
    page = ~0u;
  }
  void Write(const uint8_t* b) {
    const uint32_t addr = Rd32(b + 12);
    // is_uf2_block, the family: anything else is passed over without a word
    if (!IsUf2Block(b) || (Rd32(b + 8) & 0x2001) != 0x2000 || Rd32(b + 16) != 256 || (addr & 0xFF) || Rd32(b + 28) != family) return;
    if (addr >= 0x1000 && addr < 0xEA000) {
      if (page != (addr & ~0xFFFu)) {
        Flush();
        page = addr & ~0xFFFu;
        cache.assign(flash.begin() + page, flash.begin() + page + 0x1000);
      }
      std::copy(b + 32, b + 32 + 256, cache.begin() + (addr & 0xFFF));
    }
    count = Rd32(b + 24);
    written.insert(Rd32(b + 20));
    if (written.size() >= count) { Flush(); done = true; }
  }
  bool SoftDevice() const { return Rd32(&flash[0x3004]) == 0x51B1E5DBu; }
  uint32_t AppStart() const { return SoftDevice() ? Rd32(&flash[0x3008]) : 0x1000; }
  // With the magic there the bootloader starts the SoftDevice before the app (the MBR's INIT_SD, by the address at
  // 0x1004) and calls into it, through the vectors at 0x1000.
  bool CallsIntoAnOverwrittenSoftDevice(const std::vector<uint8_t>& before) const {
    return SoftDevice() && !std::equal(flash.begin() + 0x1000, flash.begin() + 0x3000, before.begin() + 0x1000);
  }
  // CURRENT.UF2, its first 64 blocks
  std::vector<uint8_t> Current(uint32_t from = 0x1000, uint32_t appEnd = 0xEA000) const {
    std::vector<uint8_t> out;
    for (uint32_t i = 0; i < 64; ++i) {
      auto b = Block(from + i * 256, i, (appEnd - 0x1000) / 256, 0);
      std::copy(flash.begin() + from + i * 256, flash.begin() + from + i * 256 + 256, b.begin() + 32);
      out.insert(out.end(), b.begin(), b.end());
    }
    return out;
  }
};

// An AeroRX R1 as in the issue: S140 6.1.1 from a Watchman radio image, an app of its own at 0x26000.
Uf2BootloaderModel DongleWithSoftDevice(uint32_t end = 0x26000) {
  Uf2BootloaderModel m;
  std::fill(m.flash.begin() + 0x1000, m.flash.begin() + end, uint8_t(0x5D));
  Wr32(&m.flash[0x3004], 0x51B1E5DBu);
  Wr32(&m.flash[0x3008], end);
  std::fill(m.flash.begin() + end, m.flash.begin() + end + 0x4000, uint8_t(0x0A));
  return m;
}

// aerorx_r1.zip's install.uf2: the stub at 0x1000-0x18FF, its payload from 0xD0000 (stub_std_far.ld).
std::vector<uint8_t> StdImage(uint32_t stubAt = 0x1000, uint32_t stubBlocks = 9, uint32_t payloadBlocks = 182, uint32_t payloadAt = 0xD0000) {
  std::vector<uint8_t> img;
  const uint32_t n = stubBlocks + payloadBlocks;
  for (uint32_t i = 0; i < n; ++i) {
    const auto b = Block(i < stubBlocks ? stubAt + i * 256 : payloadAt + (i - stubBlocks) * 256, i, n, i < stubBlocks ? 0xAA : 0xCC);
    img.insert(img.end(), b.begin(), b.end());
  }
  return img;
}

const Board& Aero() { return *Named("aerorx_r1"); }

}  // namespace

TEST(SlimeVrFlashTest, LeftoverSoftDeviceOnASlimeVrReceiverGetsTheBuildWithoutOne) {
  const Board* chosen = nullptr;
  std::string err;
  ASSERT_EQ(FindExact(Aero().id, true), nullptr);
  ASSERT_TRUE(ChooseUf2Build(Aero().id, "S140 6.1.1", kAeroModel, kAeroId, &chosen, &err)) << err;
  EXPECT_EQ(chosen, &Aero());
  // S140 7.3.0, as in SlimeVR's bootloader releases for etee and Butterfly: there before any app was
  EXPECT_TRUE(ChooseUf2Build(Aero().id, "S140 7.3.0", kAeroModel, kAeroId, &chosen, &err));
  EXPECT_TRUE(ChooseUf2Build(Named("etee_dongle")->id, "S140 7.3.0", "SlimeVR SlimeNRF Receiver eteeDongle",
                             "nRF52840-SlimeNRFReceiver-eteeDongle", &chosen, &err));
  EXPECT_STREQ(chosen->name, "etee_dongle");
  // no SoftDevice: as before
  EXPECT_TRUE(ChooseUf2Build(Aero().id, "not found", kAeroModel, kAeroId, &chosen, &err));
  EXPECT_EQ(chosen, &Aero());
  // a board with a build for each keeps the SoftDevice
  EXPECT_TRUE(ChooseUf2Build(0, "S140 6.1.1", "SlimeVR SlimeNRF Tracker ProMicro", "nRF52840-SlimeNRFTracker-ProMicro", &chosen, &err));
  EXPECT_STREQ(chosen->name, "sd");
}

TEST(SlimeVrFlashTest, LeftoverSoftDeviceIsRefusedWhereItMayBelong) {
  const Board* chosen = nullptr;
  std::string err;
  // Another maker's bootloader (a nice!nano comes with S140 6.1.1), whatever board was picked in the list.
  EXPECT_FALSE(ChooseUf2Build(Aero().id, "S140 6.1.1", "nice!nano", "nRF52840-nicenano", &chosen, &err));
  EXPECT_FALSE(err.empty());
  EXPECT_FALSE(ChooseUf2Build(Aero().id, "S140 6.1.1", "", "", &chosen, &err));
  // No SoftDevice line: a bootloader before 0.4.0, which has its app at 0x26000 and nowhere else.
  err.clear();
  EXPECT_FALSE(ChooseUf2Build(Aero().id, "", kAeroModel, kAeroId, &chosen, &err));
  EXPECT_FALSE(err.empty());
  // Not installed from UF2 at all (Nordic's bootloader), and an id nobody has.
  err.clear();
  EXPECT_FALSE(ChooseUf2Build(Named("holyiot")->id, "S140 6.1.1", kAeroModel, kAeroId, &chosen, &err));
  EXPECT_FALSE(ChooseUf2Build(250, "S140 6.1.1", kAeroModel, kAeroId, &chosen, &err));
  EXPECT_FALSE(err.empty());
}

TEST(SlimeVrFlashTest, InstallOverALeftoverSoftDeviceStartsDoorman) {
  for (const uint32_t end : {0x26000u, 0x27000u}) {
    auto dongle = DongleWithSoftDevice(end);
    ASSERT_EQ(dongle.AppStart(), end);
    // The package as it is: the magic stays, and the bootloader starts the stub in the SoftDevice's place.
    {
      auto naive = dongle;
      const auto img = StdImage();
      for (size_t i = 0; i < img.size(); i += 512) naive.Write(&img[i]);
      ASSERT_TRUE(naive.done);
      EXPECT_TRUE(naive.early);
      EXPECT_TRUE(naive.CallsIntoAnOverwrittenSoftDevice(dongle.flash));
    }
    auto img = StdImage();
    std::string err;
    size_t first = 0;
    ASSERT_TRUE(FitToSoftDevice(&img, dongle.Current(), Aero(), &first, &err)) << err;
    const auto before = dongle.flash;
    for (size_t i = 0; i < img.size(); i += 512) dongle.Write(&img[i]);
    ASSERT_TRUE(dongle.done);
    EXPECT_EQ(dongle.AppStart(), 0x1000u);
    EXPECT_FALSE(dongle.early);
    EXPECT_FALSE(dongle.CallsIntoAnOverwrittenSoftDevice(before));
    EXPECT_EQ(dongle.flash[0x1000], 0xAA);
    EXPECT_EQ(dongle.flash[0x18FF], 0xAA);
    EXPECT_EQ(dongle.flash[0xD0000], 0xCC);
    EXPECT_EQ(dongle.flash[0xD0000 + 182 * 256 - 1], 0xCC);
  }
}

TEST(SlimeVrFlashTest, InstallOverALeftoverSoftDeviceUnpluggedAnywhere) {
  const auto fresh = DongleWithSoftDevice();
  auto img = StdImage();
  std::string err;
  size_t first = 0;
  ASSERT_TRUE(FitToSoftDevice(&img, fresh.Current(), Aero(), &first, &err)) << err;
  const size_t blocks = img.size() / 512;
  ASSERT_GT(first, 0u);
  ASSERT_LT(first, blocks);
  for (size_t cut = 0; cut < blocks; ++cut) {
    auto m = fresh;
    for (size_t i = 0; i < cut; ++i) m.Write(&img[i * 512]);
    ASSERT_FALSE(m.done);
    EXPECT_FALSE(m.CallsIntoAnOverwrittenSoftDevice(fresh.flash)) << "after " << cut;
    // The app that was there still starts for as long as only the payload is in.
    if (cut < first) EXPECT_EQ(m.AppStart(), 0x26000u) << "after " << cut;
  }
  // The host may send blocks out of order, but none from before `first` after one from it on (CopyUf2 waits there):
  // each part backwards.
  auto m = fresh;
  for (size_t i = first; i-- > 0;) m.Write(&img[i * 512]);
  for (size_t i = blocks; i-- > first;) {
    m.Write(&img[i * 512]);
    EXPECT_FALSE(m.CallsIntoAnOverwrittenSoftDevice(fresh.flash));
  }
  EXPECT_TRUE(m.done);
  EXPECT_FALSE(m.early);
  EXPECT_EQ(m.AppStart(), 0x1000u);
}

// The payload is sent while the SoftDevice is still in use.
TEST(SlimeVrFlashTest, PayloadInsideTheLeftoverSoftDeviceIsRefused) {
  std::string err;
  size_t first = 0;
  for (const uint32_t end : {0x26000u, 0x27000u}) {
    const auto dongle = DongleWithSoftDevice(end);
    for (const uint32_t at : {0x4000u, 0x8000u, end - 0x200}) {
      auto img = StdImage(0x1000, 9, 3, at);
      const auto was = img;
      EXPECT_FALSE(FitToSoftDevice(&img, dongle.Current(), Aero(), &first, &err)) << at;
      EXPECT_FALSE(err.empty());
      EXPECT_EQ(img, was);
    }
    auto img = StdImage(0x1000, 9, 3, end);
    EXPECT_TRUE(FitToSoftDevice(&img, dongle.Current(), Aero(), &first, &err)) << err;
  }
}

// Adafruit 0.4.0 to 0.6.0 write up to 0xAD000 and pass over what lies above without a word.
TEST(SlimeVrFlashTest, PayloadPastTheBootloadersAppSpaceIsRefused) {
  const auto dongle = DongleWithSoftDevice();
  std::string err;
  size_t first = 0;
  auto img = StdImage();
  EXPECT_FALSE(FitToSoftDevice(&img, dongle.Current(0x1000, 0xAD000), Aero(), &first, &err));
  EXPECT_FALSE(err.empty());
  auto last = StdImage(0x1000, 9, 3, 0xEA000 - 0x300);   // up to the last byte
  EXPECT_TRUE(FitToSoftDevice(&last, dongle.Current(), Aero(), &first, &err)) << err;
  auto past = StdImage(0x1000, 9, 3, 0xEA000 - 0x200);
  EXPECT_FALSE(FitToSoftDevice(&past, dongle.Current(), Aero(), &first, &err));
}

TEST(SlimeVrFlashTest, NoFlashBlockIsRefused) {   // UF2_FLAG_NOFLASH: passed over as well
  const auto dongle = DongleWithSoftDevice();
  std::string err;
  size_t first = 0;
  auto img = StdImage();
  Wr32(&img[20 * 512 + 8], 0x2001);
  EXPECT_FALSE(FitToSoftDevice(&img, dongle.Current(), Aero(), &first, &err));
  EXPECT_FALSE(err.empty());
}

TEST(SlimeVrFlashTest, FitToSoftDeviceRefusesWhatItCannotVouchFor) {
  const auto dongle = DongleWithSoftDevice();
  std::string err;
  size_t first = 0;
  const auto refused = [&](std::vector<uint8_t> img, const std::vector<uint8_t>& current) {
    const auto was = img;
    const bool ok = FitToSoftDevice(&img, current, Aero(), &first, &err);
    EXPECT_TRUE(ok || img == was);   // nothing half done
    return !ok;
  };
  EXPECT_FALSE(refused(StdImage(), dongle.Current()));
  // The flash doesn't bear out what INFO_UF2.TXT said, or its end makes no sense.
  auto none = dongle;
  Wr32(&none.flash[0x3004], 0);
  EXPECT_TRUE(refused(StdImage(), none.Current()));
  auto odd = dongle;
  Wr32(&odd.flash[0x3008], 0x26010);
  EXPECT_TRUE(refused(StdImage(), odd.Current()));
  EXPECT_TRUE(refused(StdImage(), {}));
  // Its files start above the SoftDevice's first page: that bootloader takes no app at 0x1000.
  EXPECT_TRUE(refused(StdImage(), dongle.Current(0x2000)));
  EXPECT_TRUE(refused(StdImage(), dongle.Current(0x26000)));
  EXPECT_TRUE(err.empty());   // the installer's "couldn't read where the SoftDevice ends"
  // An image that isn't one of ours for 0x1000.
  EXPECT_TRUE(refused(StdImage(0x27000), dongle.Current()));
  EXPECT_FALSE(err.empty());
  EXPECT_TRUE(refused(StdImage(0x0), dongle.Current()));
  EXPECT_TRUE(refused({}, dongle.Current()));
  auto cut = StdImage();
  cut.resize(cut.size() - 100);
  EXPECT_TRUE(refused(cut, dongle.Current()));
  // A block the bootloader would pass over: another family, another size, off its 256 bytes.
  for (const auto& [at, value] : std::vector<std::pair<int, uint32_t>>{{28, 0x621E937Au}, {16, 128}, {12, 0xD0010}, {8, 0}}) {
    auto bad = StdImage();
    Wr32(bad.data() + 20 * 512 + at, value);
    EXPECT_TRUE(refused(bad, dongle.Current())) << at;
  }
}

TEST(SlimeVrFlashTest, FitToSoftDeviceCoversAStubThatGrewIntoTheInfoPage) {
  // 0x1000-0x34FF: the image has its own bytes for 0x3004, sent before the SoftDevice's vectors go.
  const auto fresh = DongleWithSoftDevice();
  auto img = StdImage(0x1000, 0x25);
  std::string err;
  size_t first = 0;
  ASSERT_TRUE(FitToSoftDevice(&img, fresh.Current(), Aero(), &first, &err)) << err;
  EXPECT_EQ(img.size(), StdImage(0x1000, 0x25).size());
  for (size_t cut = 0; cut <= img.size() / 512; ++cut) {
    auto m = fresh;
    for (size_t i = 0; i < cut; ++i) m.Write(&img[i * 512]);
    EXPECT_FALSE(m.CallsIntoAnOverwrittenSoftDevice(fresh.flash)) << "after " << cut;
    if (cut == img.size() / 512) { EXPECT_TRUE(m.done); EXPECT_EQ(m.flash[0x3004], 0xAA); }
  }
}

TEST(SlimeVrFlashTest, FitToSoftDeviceKeepsTheSoftDeviceForABuildThatHasOne) {
  const auto dongle = DongleWithSoftDevice(0x26000);
  std::vector<uint8_t> img;
  for (auto b : {Block(0x27000, 0, 2, 0xAA), Block(0x8E000, 1, 2, 0xCC)}) img.insert(img.end(), b.begin(), b.end());
  auto jumped = img;
  std::string err;
  ASSERT_TRUE(AddSoftDeviceJump(&jumped, 0x26000, &err));
  size_t first = 99;
  ASSERT_TRUE(FitToSoftDevice(&img, dongle.Current(), *Named("sd"), &first, &err));
  EXPECT_EQ(img, jumped);
  EXPECT_EQ(first, 0u);
}
