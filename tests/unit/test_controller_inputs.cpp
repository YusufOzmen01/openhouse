#include <gtest/gtest.h>

#include <vector>

#include "common/controller_inputs.hpp"

namespace {
using namespace lh::inputs;

TEST(ControllerInputs, Names) {
  EXPECT_EQ(ToNames(0), std::vector<std::string>{});
  EXPECT_EQ(ToNames(kTrackpad | kTrigger), (std::vector<std::string>{"trackpad", "trigger"}));
  uint8_t all = 0;
  for (const auto& name : ToNames(kAll)) all |= FromName(name);
  EXPECT_EQ(all, kAll);
  EXPECT_EQ(FromName("buttons"), 0);
}

std::vector<uint8_t> Reply(const std::vector<std::vector<uint8_t>>& entries) {
  std::vector<uint8_t> r = {0x83, uint8_t(entries.size() * 5)};
  for (const auto& e : entries) r.insert(r.end(), e.begin(), e.end());
  return r;
}
const std::vector<uint8_t> kProduct = {0x01, 0x00, 0x23, 0, 0}, kIndex = {0x09, 0x09, 0x00, 0x0B, 0x11}, kWand = {0x09, 0x06, 0x00, 0x02, 0x81};
std::vector<uint8_t> Firmware(uint32_t t) { return {0x04, uint8_t(t), uint8_t(t >> 8), uint8_t(t >> 16), uint8_t(t >> 24)}; }
State Read(const std::vector<uint8_t>& r) { return FromDeviceInfo(r.data(), int(r.size())); }

TEST(ControllerInputs, FromDeviceInfo) {
  auto in = Read(Reply({kProduct, Firmware(1800000000), kIndex, {kInputs, 0x1F, 0x04, 0, 0}}));
  EXPECT_EQ(in.available, kAll);
  EXPECT_FALSE(in.outdated);
  in = Read(Reply({kProduct, kWand, {kInputs, kTrackpad | kTrigger, 0x1F, 0, 0}}));
  EXPECT_EQ(in.available, kTrackpad | kTrigger);
}

TEST(ControllerInputs, OldBorealis) {
  auto in = Read(Reply({kProduct, Firmware(1797974427), kIndex}));
  EXPECT_TRUE(in.outdated);
  EXPECT_EQ(in.available, kAll);
  in = Read(Reply({kProduct, Firmware(1797974427), kWand}));
  EXPECT_TRUE(in.outdated);
  EXPECT_EQ(in.available, kTrackpad | kTrigger);
}

TEST(ControllerInputs, OtherFirmware) {
  const auto none = [](const State& in) { return !in.available && !in.outdated; };
  EXPECT_TRUE(none(Read(Reply({kProduct, Firmware(1697193759), kIndex}))));
  EXPECT_TRUE(none(Read(Reply({kProduct, Firmware(1797974427), {0x09, 0x06, 0x00, 0x02, 0x84}}))));
  EXPECT_TRUE(none(Read(Reply({kProduct, Firmware(1800000000), kIndex, {kInputs, 0, 0, 0, 0}}))));
  EXPECT_TRUE(none(Read(Reply({{0x02, kInputs, kInputs, kInputs, kInputs}}))));
  auto r = Reply({kProduct, {kInputs, 0x1F, 0x1F, 0, 0}});
  EXPECT_TRUE(none(FromDeviceInfo(r.data(), int(r.size()) - 1)));
  r[0] = 0x89;
  EXPECT_TRUE(none(Read(r)));
  EXPECT_TRUE(none(FromDeviceInfo(r.data(), 0)));
}
}  // namespace
