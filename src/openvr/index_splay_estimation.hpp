#pragma once
// Index Splay Estimation: a C++ adaptation for Valve Index controllers in Openhouse.
// Based on Frame Finger Tuning v1.0.0 by WhitefoxQAQ, itself a fork of
// Frame Finger Correction by wassan0330. Copyright (c) 2026 wassan (MIT).
// Sources: https://github.com/WhitefoxQAQ/frame-finger-tuning
//          https://github.com/wassan0330/frame-finger-correction
// Adapted from src/curl/smoothing.rs and thumb.rs; see index_splay_estimation_LICENSE.txt.
// Index reports four 8-bit finger proximities, trigger travel/touch and thumb contact.
// There is no separate sideways sensor: two different poses can give the same input.
#include <algorithm>
#include <array>
#include <cmath>
#include "lh/session.hpp"
#include "finger_calibration.hpp"

namespace lh::openvr::index_splay_estimation {
constexpr float kTau = 6.283185307179586f;
constexpr float Unit(double v) {
  return float(std::clamp(v, 0.0, 1.0));
}
inline float SafeUnit(double v) { return std::isfinite(v) ? Unit(v) : 0.f; }
inline float Smooth(float lo, float hi, float value) {
  const float x = std::clamp((value - lo) / (hi - lo), 0.f, 1.f);
  return x*x*(3.f-2.f*x);
}
inline float Alpha(float dt, float hz) { const float a = kTau * dt * hz; return a / (1.f + a); }

// Frame's One Euro filter: reject brief spikes and smooth less as the finger moves faster.
struct Axis {
  bool ready = false;
  float input = 0, older = 0, direction = 0, velocity = 0, output = 0;
  float Sample(float x, float dt, float amount = 0.4f) {
    x = SafeUnit(x);
    amount = SafeUnit(amount);
    if (!ready || amount == 0 || !std::isfinite(dt) || dt < 0 || dt >= 0.09f) {
      *this = {true,x,x,0,0,x};
      return x;
    }
    if (dt == 0) return output;
    dt = std::max(dt, 0.0001f);
    const float original = x, margin = 3.f * dt / amount;
    x = std::clamp(x, std::min(input, older)-margin, std::max(input, older)+margin);
    const auto sign = [](float v) { return v < 0.f ? -1.f : 1.f; };
    direction = sign(direction) * std::max(0.f, std::abs(direction)-dt);
    const float raw = std::clamp((x-input)/dt,-8.f,8.f);
    velocity += Alpha(dt,3.f)*(raw-velocity);
    const float tau = 0.100f*amount*amount + 0.015f*amount;
    const float hz = 1.f/(kTau*tau) + (1.7f-1.15f*amount)*std::abs(velocity);
    const float error = x-output, distance = std::abs(error);
    float response = 1.f/(kTau*hz);
    const float limit = 0.12f+amount*0.18f;
    if (distance > 0.10f && (direction*error >= 0 || distance >= limit))
      direction = sign(error)*(0.06f+0.20f*amount);
    const bool endpoint = (x == 0 || x == 1) && x == input;
    if (!endpoint) {
      if (direction*error < 0 && distance < limit)
        response += 0.42f*amount*std::min(std::abs(direction)/0.05f,1.f);
      else if (distance > 0.10f && ((output < 0.42f && x < 0.10f) ||
                                  (output > 0.58f && x > 0.90f)))
        response = std::max(response,0.115f*amount);
    }
    output += dt/(dt+response)*error;
    if (std::abs(x-output) < 0.00005f) output = x;
    output = std::clamp(output,0.f,1.f);
    older = input;
    input = original;
    return output;
  }
};

struct Sample {
  std::array<float,4> curl{};    // index, middle, ring, pinky (0=extended, 1=closed)
  std::array<std::array<float,3>,4> jointCurl{}; // closure of each joint
  std::array<float,4> splay{};   // radians, positive toward pinky; half Frame range by default
  float fanRatio = 0.f;        // estimated fan width (0..1)
  float openCueWeight = 0.f;   // weight of the open-hand cue
  float indexApproach = 0.f;   // index approach cue (0..1)
  std::array<float,4> neighborTarget{}; // neighbor contribution before smoothing (radians)
  std::array<float,4> splayTarget{};    // unscaled, unsmoothed estimate in radians
  float thumbTip = 0.5f;        // 0=straight, 1=bent
  float thumbWeight = 0.f;      // leave the stock thumb alone without face-button contact
};

inline float Normalize(float raw, float lo, float hi) {
  return std::clamp((raw-lo)/(hi-lo),0.f,1.f);
}
inline std::array<float,4> Curls(const ControllerInput& in) {
  // The Knuckles sends normalized proximity. Widen the ends and leave room for the index to approach the trigger.
  return {std::max(Normalize(SafeUnit(in.fingerIndex),0.12f,0.93f),
                   Normalize(SafeUnit(in.trigger),0.02f,1.f)),
          Normalize(SafeUnit(in.fingerMiddle),0.04f,0.93f),
          Normalize(SafeUnit(in.fingerRing),0.04f,0.93f),
          Normalize(SafeUnit(in.fingerPinky),0.04f,0.93f)};
}

// Openhouse's original experimental joint curl: filter each finger on its own.
// Grip force presses the middle and end joints in only as that finger curls.
inline std::array<float,4> OpenhouseCurlTargets(const ControllerInput& in) {
  // The index starts curling at .12, leaving the lower range for splay. The other
  // fingers keep Openhouse's .04-.93 range; trigger travel is handled separately.
  return {Normalize(SafeUnit(in.fingerIndex),.12f,.93f),
          Normalize(SafeUnit(in.fingerMiddle),.04f,.93f),
          Normalize(SafeUnit(in.fingerRing),.04f,.93f),
          Normalize(SafeUnit(in.fingerPinky),.04f,.93f)};
}
inline void JointSpring(float target,float dt,float omega,float& value,float& velocity) {
  if(!(dt>0.f)) return;
  const float e=std::exp(-dt*omega), x=value-target, v=omega*x+velocity;
  const float nx=(dt*v+x)*e;
  velocity=e*v-omega*nx;
  value=nx+target;
}
struct OpenhouseJointCurl {
  bool ready=false;
  std::array<float,4> curl{},speed{};
  std::array<std::array<float,3>,4> joint{},velocity{};
  float squeeze=0.f,squeezeV=0.f;
  void Update(const ControllerInput& in,float dt,const std::array<float,4>& x) {
    dt=std::isfinite(dt)?std::clamp(dt,0.f,.25f):0.f;
    for(int f=0;f<4;++f) {
      if(!ready){curl[f]=x[f];speed[f]=0.f;}
      else if(dt>0.f){
        const float v=(x[f]-curl[f])/dt;
        speed[f]+=Alpha(dt,2.f)*(v-speed[f]);
        curl[f]+=Alpha(dt,1.6f+2.5f*std::abs(speed[f]))*(x[f]-curl[f]);
      }
    }
    const float force=SafeUnit(in.gripForce);
    JointSpring(Smooth(0.f,.8f,force),dt,20.f,squeeze,squeezeV);
    constexpr float rest[4]={0.f,.05f,.09f,.14f},rates[3]={38.f,32.f,26.f};
    for(int f=0;f<4;++f){
      const float c=curl[f],knuckle=Smooth(0.f,.78f,c),middle=Smooth(.12f,1.f,c);
      const float target[3]={std::max(knuckle,.5f*rest[f]),
                            std::max(middle,rest[f])+.10f*squeeze*c,
                            std::max(std::pow(middle,1.25f),1.2f*rest[f])+.14f*squeeze*c};
      for(int k=0;k<3;++k){
        if(!ready) joint[f][k]=target[k];
        else JointSpring(target[k],dt,rates[k],joint[f][k],velocity[f][k]);
      }
    }
    ready=true;
  }
};

// Frame compares bumper and trigger proximity. Index has no bumper reading, so use
// the index/middle contrast as a rough cue instead. Touching or pulling the trigger narrows the fan.
inline float FanRatio(const ControllerInput& in) {
  const float i = SafeUnit(in.fingerIndex), m = SafeUnit(in.fingerMiddle);
  const float total = i+m;
  const float confidence = Smooth(0.025f,0.16f,total) * (1-Smooth(0.42f,0.75f,std::max(i,m)));
  const float contrast = total > 0.0001f ? (m-i)/total : 0.f;
  const float trigger = SafeUnit(in.trigger);
  return std::clamp(0.85f + 0.15f*confidence*contrast -
                    0.35f*float(in.triggerTouch) - 0.45f*trigger,0.f,1.f);
}
// An approaching index gives a useful cue while the other fingers are extended.
// When any of them curls or grips, fall back to the wider-range estimate.
struct FanCue { float ratio; float weight; };
inline FanCue OpenHandFanCue(const ControllerInput& in) {
  const float legacy = FanRatio(in);
  const float i = SafeUnit(in.fingerIndex);
  const float other = std::max({SafeUnit(in.fingerMiddle),SafeUnit(in.fingerRing),SafeUnit(in.fingerPinky)});
  float weight = (1.f-Smooth(20.f/255.f,65.f/255.f,other)) *
                 (1.f-Smooth(45.f/255.f,115.f/255.f,i)) *
                 (1.f-Smooth(0.02f,0.12f,SafeUnit(in.gripForce))) *
                 (1.f-Smooth(0.01f,0.05f,SafeUnit(in.trigger)));
  if (in.triggerTouch || in.triggerClick || in.gripClick) weight = 0.f;
  // Narrow the fan as the index approaches the trigger; low proximity favors a wider fan.
  const float width = 0.18f + 0.82f*(1.f-Smooth(4.f/255.f,42.f/255.f,i));
  return {std::clamp(legacy + weight*(width-legacy),0.f,1.f),weight};
}
inline std::array<float,4> Fan(const ControllerInput& in, const std::array<float,4>& curl,
                              bool calibrated = true) {
  // Frame's index..pinky FAN = 22,+4,-10,-24 degrees, local positive toward
  // thumb. Openhouse positive is toward pinky, so reverse the sign. Half range.
  constexpr std::array<float,4> angle = {-11.f,-2.f,5.f,12.f};
  std::array<float,4> openness{};
  for (int f=0;f<4;++f) openness[f] = Smooth(0.22f,0.91f,1.f-curl[f]);
  const float ratio = calibrated ? OpenHandFanCue(in).ratio : FanRatio(in);
  std::array<float,4> out{};
  for (int f=0;f<4;++f) {
    // Limit spread on curled or isolated pointing fingers and while gripping.
    const float neighbor = f==0 ? openness[1] : f==3 ? openness[2] :
                            std::max(openness[f-1],openness[f+1]);
    const float gripGate = 1.f - 0.6f*Smooth(0.1f,0.65f,SafeUnit(in.gripForce));
    const float triggerGate = f==0 && in.triggerTouch ? 0.35f : 1.f;
    out[f] = angle[f]*(kTau/360.f)*ratio*openness[f]*neighbor*gripGate*triggerGate;
  }
  return out;
}

// Estimate how a curling finger affects the spread of its neighbors, without changing
// their curls. Positive angles turn toward the pinky on either hand.
struct BioPose {
  std::array<float,4> angles{}, coupling{}; // radians
  float indexApproach = 0.f;
};
inline BioPose BiomechanicalPose(const ControllerInput& in, const std::array<float,4>& curl) {
  constexpr std::array<float,4> rest={-9.5f,-1.f,2.5f,6.5f};
  // Each row gives the receiving finger's angle in degrees for each flexing finger.
  // Middle/ring affect each other more; index does not directly affect pinky.
  constexpr float weights[4][4]={
    {0.f, 2.6f, .75f, .25f},
    {-1.4f, 0.f, 3.0f, .9f},
    {-.5f, -3.2f, 0.f, 2.9f},
    {0.f, -1.2f, -3.4f, 0.f}
  };
  constexpr std::array<float,4> lo={-11.f,-4.f,-3.5f,-1.5f}, hi={3.f,3.5f,7.f,11.f};
  constexpr float rad=kTau/360.f;
  BioPose out;
  std::array<float,4> engage{}, open{};
  for(int f=0;f<4;++f) {
    const float c=SafeUnit(curl[f]);
    engage[f]=Smooth(.10f,.75f,c);
    open[f]=1.f-Smooth(.13f,.88f,c);
  }
  // Respond to index approach before it curls, but reduce index splay once it touches the trigger.
  const float proximity=Smooth(.015f,.165f,SafeUnit(in.fingerIndex));
  const float travel=Smooth(.015f,.22f,SafeUnit(in.trigger));
  const float contact=in.triggerTouch||in.triggerClick?1.f:travel;
  out.indexApproach=std::max(proximity,contact);
  // Grip reduces splay. Fingers curling by the same amount add no neighbor correction.
  const float grip=1.f-.70f*Smooth(.10f,.65f,SafeUnit(in.gripForce));
  for(int f=0;f<4;++f) {
    float coupled=0;
    for(int n=0;n<4;++n)
      coupled+=weights[f][n]*std::max(0.f,engage[n]-engage[f]);
    // Move the middle slightly as the index approaches, fading as the index curls.
    if(f==1) coupled-=1.1f*out.indexApproach*(1-engage[0]);
    const float gate=open[f]*grip*(f==0?1.f-.80f*contact:1.f);
    const float base=rest[f]+(f==0?8.5f*out.indexApproach:0.f);
    out.angles[f]=std::clamp((base+coupled)*gate,lo[f],hi[f])*rad;
    out.coupling[f]=(out.angles[f]-std::clamp(base*gate,lo[f],hi[f])*rad);
  }
  return out;
}

// Hybrid estimate with earlier response to curl and stronger ring coupling.
// The angles are additional knuckle rotations, not measured finger positions.
inline BioPose BiomechanicalPoseV2(const ControllerInput& in,const std::array<float,4>& curl, float indexReading = -1.f) {
  constexpr std::array<float,4> rest={-9.5f,-1.f,2.5f,6.5f};
  constexpr std::array<float,4> triggerShift={8.5f,1.6f,-2.1f,-3.6f};
  constexpr float weights[4][4]={
    {0.f, 2.8f, .8f, .4f},
    {-1.3f, 0.f, 5.5f, 1.1f},
    {-.4f, -3.4f, 0.f, 3.2f},
    {0.f, -1.6f, -7.5f, 0.f}
  };
  constexpr std::array<float,4> lo={-11.f,-4.f,-4.f,-4.5f},hi={3.f,5.f,7.f,11.f};
  constexpr float rad=kTau/360.f;
  BioPose out;
  std::array<float,4> engage{},open{};
  for(int f=0;f<4;++f){
    const float c=SafeUnit(curl[f]);
    engage[f]=.85f*Smooth(.015f,.30f,c)+.15f*c;
    open[f]=1.f-Smooth(.13f,.88f,c);
  }
  const float proximity=Smooth(.015f,.165f,indexReading < 0.f ? SafeUnit(in.fingerIndex) : indexReading);
  const float travel=Smooth(.015f,.22f,SafeUnit(in.trigger));
  const float contact=in.triggerTouch||in.triggerClick?1.f:travel;
  out.indexApproach=std::max(proximity,contact);
  // The trigger cue shifts each finger by a different amount without changing its curl.
  const float grip=1.f-.70f*Smooth(.10f,.65f,SafeUnit(in.gripForce));
  for(int f=0;f<4;++f){
    float coupled=0;
    for(int n=0;n<4;++n)coupled+=weights[f][n]*std::max(0.f,engage[n]-engage[f]);
    const float gate=open[f]*grip*(f==0?1.f-.80f*contact:1.f);
    const float base=rest[f]+triggerShift[f]*out.indexApproach;
    out.angles[f]=std::clamp((base+coupled)*gate,lo[f],hi[f])*rad;
    out.coupling[f]=out.angles[f]-std::clamp(base*gate,lo[f],hi[f])*rad;
  }
  return out;
}

// Close the fan earlier as the index approaches. The reference pose already has
// some spread, so added inward rotations can overlap in angle without the fingers crossing.
// Actual finger spacing depends on the reference pose and avatar.
inline BioPose BiomechanicalPoseV3(const ControllerInput& in,const std::array<float,4>& curl,bool precisionClose=false, float indexReading = -1.f) {
  constexpr std::array<float,4> rest={-9.5f,-1.f,2.5f,6.5f};
  constexpr std::array<float,4> together={2.5f,-.5f,-4.5f,-7.5f};
  // Close the remaining gap, especially between middle and ring, only at strong approach.
  constexpr std::array<float,4> finalCorrection={3.f,1.5f,-2.f,-2.f};
  // A curling pinky brings the ring toward the middle. Ring still affects both neighbors.
  constexpr float weights[4][4]={
    {0.f, 3.4f, 1.0f, .4f},
    {-1.3f, 0.f, 5.5f, .5f},
    {-.4f, -4.5f, 0.f, -7.5f},
    {0.f, -2.0f, -8.5f, 0.f}
  };
  constexpr std::array<float,4> lo={-11.f,-4.f,-8.5f,-10.f},hi={4.f,5.f,7.f,11.f};
  constexpr float rad=kTau/360.f;
  BioPose out;
  std::array<float,4> engage{},open{};
  for(int f=0;f<4;++f){
    const float c=SafeUnit(curl[f]);
    engage[f]=.90f*Smooth(.003f,.17f,c)+.10f*c;
    open[f]=1.f-Smooth(.065f,.83f,c);
  }
  // The default raw cue reaches full approach at .115, before default curl at .12.
  const float proximity=Smooth(.012f,.115f,indexReading < 0.f ? SafeUnit(in.fingerIndex) : indexReading);
  const float travel=Smooth(.01f,.16f,SafeUnit(in.trigger));
  const float contact=in.triggerTouch||in.triggerClick?1.f:travel;
  out.indexApproach=std::max(proximity,contact);
  // Add the final correction only toward the end of the approach.
  const float finalClose=precisionClose?Smooth(.55f,1.f,out.indexApproach):0.f;
  const float grip=1.f-.70f*Smooth(.10f,.65f,SafeUnit(in.gripForce));
  for(int f=0;f<4;++f){
    float coupled=0;
    for(int n=0;n<4;++n)coupled+=weights[f][n]*std::max(0.f,engage[n]-engage[f]);
    // Even light flexion narrows the fan.
    const float close=std::max(out.indexApproach,.7f*engage[f]);
    const float base=rest[f]+(together[f]-rest[f])*close+finalCorrection[f]*finalClose;
    // Reduce the neighbor correction as the fan closes to avoid counting both cues twice.
    coupled*=1.f-.45f*out.indexApproach-.20f*finalClose;
    const float gate=open[f]*grip*(f==0?1.f-.80f*contact:1.f);
    const float upper=hi[f]+(f==0?2.f*finalClose:0.f);
    out.angles[f]=std::clamp((base+coupled)*gate,lo[f],upper)*rad;
    out.coupling[f]=out.angles[f]-std::clamp(base*gate,lo[f],upper)*rad;
  }
  return out;
}

// Experimental corroborated fan correction. Only change the splay target when
// both edge fingers register and the intervening fingers remain near extension.
// A real trigger contact/travel, grip or ambiguous signal always retains Biomech4.
// Confidence must stay positive briefly; isolated noisy samples do not move the fan.
struct CorroboratedFan {
  bool previous = false;
  float age = 0.f;
  void Reset() { previous = false; age = 0.f; }
  float Update(const ControllerInput& in, float dt) {
    if (!std::isfinite(dt) || dt < 0.f || dt > .18f) { Reset(); return 0.f; }
    if (in.triggerTouch || in.triggerClick || in.gripClick ||
        SafeUnit(in.trigger) >= .055f || SafeUnit(in.gripForce) >= .10f) {
      Reset(); return 0.f;
    }
    const float i = 255.f*SafeUnit(in.fingerIndex);
    const float m = 255.f*SafeUnit(in.fingerMiddle);
    const float r = 255.f*SafeUnit(in.fingerRing);
    const float p = 255.f*SafeUnit(in.fingerPinky);
    const float safe = (1.f-Smooth(.01f,.055f,SafeUnit(in.trigger))) *
                       (1.f-Smooth(.015f,.10f,SafeUnit(in.gripForce)));
    const float openNeighbors = (1.f-Smooth(12.f,27.f,m))*(1.f-Smooth(3.f,14.f,r));
    const float pinky = Smooth(16.f,39.f,p)*(1.f-Smooth(106.f,155.f,p));
    const float confidence = safe*openNeighbors*pinky*Smooth(50.f,82.f,i);
    if (!(confidence > .10f)) { Reset(); return 0.f; }
    if (previous) age = std::min(.115f, age+dt);
    else { previous = true; age = 0.f; }
    return confidence*Smooth(.075f,.115f,age);
  }
  static BioPose Blend(BioPose pose,const std::array<float,4>& curl,float w) {
    if (!(w>0.f)) return pose;
    constexpr std::array<float,4> rest={-9.5f,-1.f,2.5f,6.5f};
    constexpr float rad=kTau/360.f;
    for (int f=0;f<4;++f) {
      const float openness=1.f-Smooth(.065f,.83f,SafeUnit(curl[f]));
      pose.angles[f]=std::lerp(pose.angles[f],rest[f]*rad*openness,w);
      pose.coupling[f]*=1.f-w;
    }
    return pose;
  }
};

inline float BinaryIndexCurl(const ControllerInput& in) {
  return in.triggerTouch || in.triggerClick || SafeUnit(in.trigger) > .05f ? 1.f : 0.f;
}

class Solver {
 public:
  void ResetMapping() {
    // Keep filters alive; crossfade only the input mapping, not live tracking.
    if (!originalCurl_.ready) return;
    transitionFrom_ = lastRaw_;
    transitionRemaining_ = kMappingTransition;
  }
  Sample Update(const ControllerInput& in, float dt, float amount = 0.4f, float scale = 1.f, bool calibrated = true, bool biomechanical = false, bool hybrid = false, bool closeFan = false, bool precisionClose = false, const FingerProfile* profile = nullptr, bool triggerTouchOnly = false) {
    Sample s;
    auto raw = !hybrid ? Curls(in) : profile
        ? profile->Targets({in.fingerIndex, in.fingerMiddle, in.fingerRing, in.fingerPinky})
        : OpenhouseCurlTargets(in);
    if(hybrid){
      if (triggerTouchOnly) {
        raw[0] = BinaryIndexCurl(in);
      }
      if (transitionRemaining_ > 0.f) {
        const float elapsed = std::isfinite(dt) ? std::clamp(dt, 0.f, .25f) : 0.f;
        transitionRemaining_ = std::max(0.f, transitionRemaining_ - elapsed);
        const float t = 1.f - transitionRemaining_ / kMappingTransition;
        for (int f = 0; f < 4; ++f) raw[f] = std::lerp(transitionFrom_[f], raw[f], t);
      }
      lastRaw_ = raw;
      originalCurl_.Update(in,dt,raw);
      s.curl=originalCurl_.curl;
      s.jointCurl=originalCurl_.joint;
    } else for (int f=0;f<4;++f) s.curl[f] = curls_[f].Sample(raw[f],dt,amount);
    // Use unsmoothed proximity for splay, then smooth the resulting angles once.
    std::array<float,4> angles;
    if (biomechanical || hybrid) {
      // Biomech4's original fixed targets and processed proximity are independent
      // of the user calibration and its mapping transition. Only an explicit
      // faulty-index override replaces that input; real trigger contact remains.
      auto splayCurl = hybrid ? OpenhouseCurlTargets(in) : raw;
      if (hybrid && triggerTouchOnly) splayCurl[0] = BinaryIndexCurl(in);
      const float indexReading = hybrid && triggerTouchOnly ? 0.f : -1.f;
      auto pose = hybrid ? (closeFan ? BiomechanicalPoseV3(in,splayCurl,precisionClose,indexReading) :
                                           BiomechanicalPoseV2(in,splayCurl,indexReading)) : BiomechanicalPose(in,raw);
      if (hybrid && closeFan && precisionClose && !triggerTouchOnly) {
        const float confidence=corroboratedFan_.Update(in,dt);
        pose=CorroboratedFan::Blend(pose,splayCurl,confidence);
      } else {
        corroboratedFan_.Reset();
      }
      angles=pose.angles;
      s.indexApproach=pose.indexApproach;
      s.neighborTarget=pose.coupling;
    } else {
      corroboratedFan_.Reset();
      const auto cue = calibrated ? OpenHandFanCue(in) : FanCue{FanRatio(in),0.f};
      s.fanRatio = cue.ratio;
      s.openCueWeight = cue.weight;
      angles = Fan(in,raw,calibrated);
    }
    s.splayTarget=angles;
    constexpr float maxRad = 12.f*kTau/360.f;
    scale = std::isfinite(scale) ? std::clamp(scale,0.f,2.f) : 1.f;
    for (int f=0;f<4;++f) {
      const float normalized = 0.5f + angles[f]/(2.f*maxRad);
      s.splay[f] = 2.f*maxRad*(splay_[f].Sample(normalized,dt,amount)-0.5f)*scale;
    }
    if (biomechanical || hybrid) {
      // Report the fan width from the estimated angles.
      s.fanRatio=SafeUnit((s.splay[3]-s.splay[0])/(23.f*kTau/360.f));
    }
    // Adapt Frame's thumb tip to A/B touch. Other thumb contacts keep the stock pose.
    const bool a = in.aTouch || in.aClick, b = in.bTouch || in.bClick;
    const bool usable = (a || b) && !(in.thumbstickTouch || in.thumbstickClick || in.trackpadTouch || in.systemTouch || in.systemClick);
    const float target = usable ? float(a)/(float(a)+float(b)) : 0.5f;
    s.thumbTip = tip_.Sample(target,dt,amount);
    s.thumbWeight = weight_.Sample(usable ? 1.f : 0.f,dt,amount);
    return s;
  }
 private:
  std::array<Axis,4> curls_{}, splay_{};
  Axis tip_, weight_;
  OpenhouseJointCurl originalCurl_;
  CorroboratedFan corroboratedFan_;
  static constexpr float kMappingTransition = .15f;
  std::array<float,4> lastRaw_{}, transitionFrom_{};
  float transitionRemaining_ = 0.f;
};
}  // namespace lh::openvr::index_splay_estimation
