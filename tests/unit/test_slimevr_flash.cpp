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
  // The nRF52840 MDK USB Dongle: one id, the build picked by what its bootloader reports.
  EXPECT_TRUE(ValidateUf2Layout(27, "not found", &chosen, &err));
  EXPECT_STREQ(chosen->name, "mdk840");
  EXPECT_TRUE(chosen->dfuByButton);
  EXPECT_TRUE(ValidateUf2Layout(27, "S140 6.1.1", &chosen, &err));
  EXPECT_STREQ(chosen->name, "mdk840_sd");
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
  // an early Tundra SW3 on a Microchip USB2513 (3-port, #382)
  EXPECT_EQ(ParseNekoVrHubPort("USB\\VID_0424&PID_2513\\6&c1a2e2f&0&2", "PCIROOT(0)#PCI(0801)#USBROOT(0)#USB(3)#USB(2)"), 2);
  EXPECT_EQ(ParseNekoVrHubPort("0424:2513", "/sys/devices/pci0000:00/0000:00:14.0/usb1/1-3/1-3.1"), 1);
  // other Microchip hub chips are not receivers
  EXPECT_EQ(ParseNekoVrHubPort("USB\\VID_0424&PID_2514\\6&c1a2e2f&0&2", "PCIROOT(0)#PCI(0801)#USBROOT(0)#USB(3)#USB(2)"), 0);
  EXPECT_EQ(ParseNekoVrHubPort("0424:2514", "/sys/devices/pci0000:00/0000:00:14.0/usb1/1-3/1-3.1"), 0);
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
