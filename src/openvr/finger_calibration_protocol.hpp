#pragma once
namespace lh::openvr::finger_calibration_protocol {
inline constexpr int kWorkflow = 6;
inline constexpr int kReferenceSteps = 3;
inline constexpr int kCycles = 1;
inline constexpr int kStepsPerFinger = 2 * kCycles;
inline constexpr int kVerified = kReferenceSteps + 4 * kStepsPerFinger;
constexpr int Finger(int step) { return (step - kReferenceSteps) / kStepsPerFinger; }
constexpr bool Curl(int step) { return (step - kReferenceSteps) % 2 == 0; }
constexpr bool LastReturn(int step) { return (step - kReferenceSteps) % kStepsPerFinger == kStepsPerFinger - 1; }
}
