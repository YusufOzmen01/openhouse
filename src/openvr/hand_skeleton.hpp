#pragma once
#include <openvr_driver.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>
#include <Eigen/Core>
#include "lh/session.hpp"

namespace lh::openvr {
// The stock Index hand: thumb poses chosen by what the thumb touches, fingers from
// the capacitive sensors, a real fist without the controller. Estimated, not optical
// joint tracking. Poses are loaded from the user's installed Valve assets; no
// proprietary assets are redistributed.
class HandSkeleton {
 public:
  using Bones = std::array<vr::VRBoneTransform_t, 31>;
  // vr_glove_right_poses.glb (required). SteamVR's resources/anims hand_right_*.glb
  // are found from it (or LH_HAND_ANIMS) for the WithoutController fist.
  bool Load(const std::string& glovePoses, bool left, std::string* error);
  // Advances the smoothing and thumb fades by `seconds` with the latest input.
  void Update(const ControllerInput& input, double seconds);
  // A Vive wand: no finger sensors, so the index bends as far as the trigger is pulled
  // (on an Index any pull closes it all the way: the finger is already round the trigger).
  void SetIndexFromTrigger(bool on) { indexFromTrigger_ = on; }
  // The thumbstick deadzone (radius, 0..1) the thumb pose honours: inside it a stick whose touch
  // sensor reads nothing doesn't count as the thumb on it, so drift doesn't hold the thumb down
  // (stock: any deflection at all does, a "stuck thumb"). The driver passes SteamVR's thumbstick
  // deadzone; never below kMinStickDeadzone, so a drifting stick lifts the thumb without one too.
  static constexpr float kMinStickDeadzone = 0.05f;  // the stock driver's synthesised stick touch
  void SetStickDeadzone(float radius) {
    stickDeadzone_ = std::isfinite(radius) ? std::clamp(radius, kMinStickDeadzone, 0.95f) : kMinStickDeadzone;
  }
  float StickDeadzone() const { return stickDeadzone_; }
  // The thumb is on the stick: touched, clicked, or deflected past `deadzone` (radially, as
  // SteamVR applies its deadzone to the stick's actions). With no deadzone, any deflection.
  static bool ThumbOnStick(const ControllerInput& input, float deadzone);
  // The controller's orientation as apps see it (w, x, y, z; y up), for the open hand's rest pose:
  // stock lets the open hand settle by how the controller is held. Kept until the next valid one.
  void SetOrientation(const std::array<double, 4>& wxyz) { orientation_ = wxyz; haveOrientation_ = true; }
  // The current hand, after Update.
  Bones Current(bool withController) const;
  // Stateless: the hand once settled on this input.
  Bones Evaluate(const ControllerInput& input, bool withController) const;
  const Bones& GripLimit() const { return grip_; }
  // Experimental Index fingers (settings "experimentalIndexFingers"). The same sensors, read
  // better: curls filtered against sensor noise without lag on fast moves, each joint closing
  // at its own pace (the knuckle first, the fingertip last), a relaxed open hand where the
  // pinky rests a little more curled than the index, the grip squeeze pressing the fingertips
  // in, and splay estimated from which fingers are open: open neighbours fan apart, a finger
  // next to a curled one stays beside it. Off: the stock hand.
  void SetExperimental(bool on) { experimental_ = on; }
  bool Experimental() const { return experimental_; }
  // How far the fingers fan out, 1 by default (0 none, up to 2).
  void SetSplayScale(float scale) { splayScale_ = std::isfinite(scale) ? std::clamp(scale, 0.f, 2.f) : 1.f; }
  float SplayScale() const { return splayScale_; }
  // The current splay of index..pinky (rad, toward the pinky side) and each finger's filtered curl.
  float Splay(int finger) const { return state_.exSplay[std::clamp(finger, 0, 3)]; }
  float FilteredCurl(int finger) const { return state_.exCurl[std::clamp(finger, 0, 3)]; }

 private:
  struct State {
    float curl[4] = {}, curlV[4] = {};  // index..pinky, WithController
    float fist[4] = {}, fistV[4] = {};  // biased, WithoutController
    float indexClose = 0, indexCloseV = 0;
    float trigger = 0, squeeze = 0;
    float thumbClose = 0, thumbCloseV = 0;
    float thumbX = 0, thumbY = 0, thumbXV = 0, thumbYV = 0;
    float thumbLiftedFor = 0;  // s with the thumb on nothing
    float thumbRaise = 0, thumbRaiseV = 0;  // 0 on the controller .. 1 the open hand's thumb
    float restUp = 0, restUpV = 0, restSide = 0, restSideV = 0;  // the open hand's rest pose (Update)
    int thumbState = 8;
    float fade = 1;
    float padX = 0, padY = 0, stickX = 0, stickY = 0;
    Bones thumbFrom{};
    // Experimental fingers (UpdateExperimental)
    bool exInit = false;
    float exCurl[4] = {}, exSpeed[4] = {};       // filtered curl and its filtered rate (1/s)
    float exJoint[4][3] = {}, exJointV[4][3] = {};  // closure of the knuckle, middle and end joint
    float exSplay[4] = {}, exSplayV[4] = {};
    float exSqueeze = 0, exSqueezeV = 0;
  };
  int ThumbState(const ControllerInput& input) const;
  Bones ThumbPose(const State& s, bool blended) const;

  std::vector<Bones> glove_, hand_, close_, squeeze_;
  Bones grip_{};
  bool left_ = false;
  State state_;
  bool indexFromTrigger_ = false;
  float stickDeadzone_ = kMinStickDeadzone;
  std::array<double, 4> orientation_{1, 0, 0, 0};
  bool haveOrientation_ = false;
  Bones Rest(const State& s) const;
  void BuildRig();
  void UpdateExperimental(const float fingers[4], float force, float dt);
  void ExperimentalFingers(Bones& out, bool withController) const;
  bool experimental_ = false;
  float splayScale_ = 1;
  bool rigOk_ = false;
  // Each finger's splay axis, in its metacarpal's frame (positive turns it toward the pinky side).
  std::array<Eigen::Vector3f, 4> splayAxis_{};
};
}
