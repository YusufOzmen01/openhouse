#include "openvr/index_splay_estimation.hpp"
#include "common/touch_map.hpp"
#include "runtime/index_input.hpp"
#include "openvr/finger_calibration.hpp"
#include "transport/usb/report_parser.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>
#include <random>

using namespace lh;
using namespace lh::openvr::index_splay_estimation;
using lh::runtime::ControllerInputDecoder;

static bool Near(float a, float b, float e=1e-5f) { return std::abs(a-b)<e; }

struct Sink : InputSinkBase {
  ControllerInputDecoder decoder;
  int reports = 0;
  void OnInput(const DeviceId&, const InputReport& r) override {
    decoder.Apply(r,++reports);
  }
};

static ControllerInput Decode(uint8_t index, uint8_t middle, uint8_t ring, uint8_t pinky,
                              uint8_t flags=0, uint8_t trigger=0, uint8_t force=0) {
  // Synthetic 0x0700 report in the exact layout Doorman's 'n' path forwards.
  Sink sink;
  auto device = std::make_shared<usb::DeviceState>();
  device->id = "test";
  usb::ButtonsReportParser parser(device,&sink);
  std::array<uint8_t,64> report{};
  report[0]=1; report[2]=7; report[12]=trigger;
  report[20]=0xa1; report[21]=flags;
  report[22]=middle; report[23]=ring; report[24]=pinky; report[25]=index;
  report[26]=force;
  assert(parser.Parse(0,report.data(),report.size()));
  assert(sink.reports==1);
  return sink.decoder.State();
}

static void DecodeAndFan() {
  const auto open = Decode(0,0,0,0);
  assert(open.fingerIndex==0 && open.fingerPinky==0);
  const auto full = Decode(255,255,255,255);
  Solver s;
  auto o=s.Update(open,0.01f);
  assert(o.splay[0]<-0.15f && o.splay[3]>0.15f);
  assert(o.splay[1]<0 && o.splay[2]>0);
  for (int k=0;k<200;++k) o=s.Update(full,0.01f);
  for (int f=0;f<4;++f) assert(Near(o.curl[f],1) && Near(o.splay[f],0));
  const auto p=Decode(0,255,255,255);
  for (int k=0;k<200;++k) o=s.Update(p,0.01f);
  assert(Near(o.curl[0],0) && Near(o.splay[0],0)); // pointing
  const auto mixed=Decode(30,60,90,120,0x01|0x10,120,40);
  assert(Near(float(mixed.fingerIndex),30.f/255.f));
  assert(Near(float(mixed.fingerMiddle),60.f/255.f));
  assert(Near(float(mixed.fingerRing),90.f/255.f));
  assert(Near(float(mixed.fingerPinky),120.f/255.f));
  assert(mixed.triggerTouch && mixed.aTouch && !mixed.bTouch);
  assert(Near(float(mixed.trigger),120.f/255.f));
  assert(Near(float(mixed.gripForce),40.f/255.f));
  // Trigger touch narrows the fan even with identical finger proximities.
  Solver untouched,touched;
  const auto u=untouched.Update(open,0.01f), t=touched.Update(Decode(0,0,0,0,1),0.01f);
  assert(std::abs(t.splay[0])<std::abs(u.splay[0])*0.5f);
  assert((Solver{}.Update(open,0.01f,0.4f,0).splay==std::array<float,4>{}));
}

static void RatioThumbAndIndex() {
  const auto a=Decode(20,40,0,0,0x10), b=Decode(40,20,0,0,0x20);
  assert(FanRatio(a)>FanRatio(b));
  // Splay can change below the curl deadzones, without changing curl.
  const auto lowA=Decode(3,9,0,0), lowB=Decode(26,3,0,0);
  assert(Curls(lowA)==Curls(lowB));
  assert(Solver{}.Update(lowA,0.01f).splay != Solver{}.Update(lowB,0.01f).splay);

  assert(Solver{}.Update(a,0.01f).thumbTip==1);
  assert(Solver{}.Update(b,0.01f).thumbTip==0);
  assert(Solver{}.Update(Decode(0,0,0,0,0x30),0.01f).thumbTip==0.5f);
  assert(Solver{}.Update(Decode(0,0,0,0,0x50),0.01f).thumbWeight==0);
  assert(Solver{}.Update(Decode(20,0,0,0),0.01f).curl[0]==0);
  const auto partial=Solver{}.Update(Decode(120,0,0,0),0.01f);
  assert(partial.curl[0]>0 && partial.curl[0]<1);
  const auto pull=Solver{}.Update(Decode(0,0,0,0,1,100),0.01f);
  assert(pull.curl[0]>0 && pull.curl[0]<1);
}

static void LiveCaptureFanCue() {
  // Proximity samples from closer and wider hand poses in a recording.
  // Check estimates against each other, not against measured angles.
  const auto close=Decode(36,1,3,0), spread=Decode(7,1,3,3);
  auto c=OpenHandFanCue(close), o=OpenHandFanCue(spread);
  assert(c.weight>.95f && o.weight>.95f && c.ratio<.30f && o.ratio>.95f);
  Solver v1,v2;
  const auto near1=v1.Update(close,.01f,0.f,1.f,false), far1=v1.Update(spread,.01f,0.f,1.f,false);
  const auto near2=v2.Update(close,.01f,0.f), far2=v2.Update(spread,.01f,0.f);
  assert(near1.curl==near2.curl && far1.curl==far2.curl);
  const auto gap=[](const Sample& s){return s.splay[3]-s.splay[0];};
  assert(gap(far2)-gap(near2)>0.25f); // >14 degrees of additional estimated fan separation
  assert(gap(far2)-gap(near2)>3.f*(gap(far1)-gap(near1)));
  // Curl, trigger contact and grip disable the open-hand cue.
  for (const auto& in : {Decode(0,0,0,180),Decode(36,1,3,0,1),Decode(36,1,3,0,0,140),
                         Decode(36,1,3,0,0,0,160),Decode(180,180,180,180)}) {
    auto cue=OpenHandFanCue(in);
    assert(Near(cue.weight,0.f) && Near(cue.ratio,FanRatio(in)));
    auto a=Solver{}.Update(in,.01f,0.f,1.f,false), b=Solver{}.Update(in,.01f,0.f);
    assert(a.curl==b.curl && a.splay==b.splay);
  }
  // Check that the estimate moves smoothly and settles.
  Solver live;
  auto a=live.Update(close,.01f);
  auto b=live.Update(spread,.01f);
  assert(gap(b)>gap(a) && gap(b)<gap(far2));
  for(int i=0;i<200;++i) b=live.Update(spread,.01f);
  assert(Near(gap(b),gap(far2),.001f));
}

static void FilterAndBounds() {
  Axis x;
  assert(x.Sample(0,0.01f)==0);
  assert(x.Sample(1,0.01f,0.4f)<0.2f); // one-sample spike
  for (int k=0;k<200;++k) x.Sample(1,0.01f);
  assert(x.output==1);
  assert(x.Sample(0.25f,0.25f)==0.25f); // long gap reset
  assert(x.Sample(0.77f,0.01f,0)==0.77f); // bypass
  assert(x.Sample(0.75f,std::numeric_limits<float>::quiet_NaN())==0.75f);
  Solver left,right,legacy;
  left.Update(Decode(255,255,255,255),0.01f);
  legacy.Update(Decode(255,255,255,255),0.01f,0.4f,1.f,false);
  assert(right.Update(Decode(0,0,0,0),0.01f).curl[0]==0); // isolated state
  std::mt19937 rng(217u);
  std::uniform_real_distribution<double> input(-0.2,1.2);
  for(int n=0;n<10000;++n) {
    ControllerInput in;
    in.fingerIndex=input(rng); in.fingerMiddle=input(rng);
    in.fingerRing=input(rng); in.fingerPinky=input(rng);
    in.trigger=input(rng); in.gripForce=input(rng);
    if(n%31==0) in.fingerIndex=std::numeric_limits<double>::quiet_NaN();
    auto sample=left.Update(in,0.01f,0.4f,2.f);
    auto old=legacy.Update(in,0.01f,0.4f,2.f,false);
    assert(sample.curl==old.curl && sample.thumbTip==old.thumbTip && sample.thumbWeight==old.thumbWeight);
    for(int f=0;f<4;++f) {
      assert(std::isfinite(sample.curl[f]) && sample.curl[f]>=0 && sample.curl[f]<=1);
      assert(std::isfinite(sample.splay[f]) && std::abs(sample.splay[f])<=0.42f);
    }
  }
}

static void Calibration() {
  ControllerInputDecoder d;
  InputReport packet;
  packet.hasTrigger = true;
  d.Apply(packet, 0);
  assert(!d.FingerSequence());
  packet.hasExtended = true;
  packet.extended[0] = 0xa1;
  d.Apply(packet, 1);
  assert(!d.Apply(packet, 2) && d.FingerSequence() == 2);
  packet.hasExtended = false;
  d.Apply(packet, 3);
  assert(d.FingerSequence() == 2);

  openvr::FingerCalibration c;
  runtime::FingerReport r{};
  auto hold = [&](double value, int curled = -1) {
    c.Begin(r.time + .1);
    r.proximity.fill(value);
    if (curled >= 0) r.proximity[curled] = .8;
    for (int i = 0; i < 5; ++i) {
      ++r.sequence;
      r.time = c.start + .3 + .125*i;
      assert(c.Receive(r) && c.Receive(r));
      assert(c.count == size_t(i+1));
    }
  };
  c.Begin(0);
  r.time = .4;
  assert(c.Receive(r) && !c.count);
  c.Tick(4);
  assert(!c.measuring && c.step == 0);
  hold(.5);
  hold(.8);
  hold(.7);
  assert(c.step == 2 && c.failedFinger == 0);
  hold(0);
  assert(c.step == 3);
  for (int i = 0; i < 4; ++i) {
    hold(0, i);
    hold(0);
  }
  assert(c.step == c.kVerified && !c.neighbours);
  assert(!c.Receive({}));
  for (double invalid : {NAN, INFINITY, -1.f, 2.f}) {
    c.Begin(r.time);
    ++r.sequence;
    r.time += .4;
    r.proximity[1] = invalid;
    assert(c.Receive(r) && !c.measuring && !c.haveRaw);
  }
  c.step = 5; // verify the middle finger, not an already completed setup
  c.Begin(r.time);
  for (int i = 0; i < 6; ++i) {
    r.proximity[1] = i % 2;
    ++r.sequence;
    r.time += .2;
    assert(c.Receive(r));
  }
  c.Tick(c.start + 4.01);
  assert(c.failedFinger == 1);
}

static void CalibratedSplayAndMappingTransitions() {
  using lh::openvr::FingerProfile;
  FingerProfile shifted{{.2,.15,.25,.3},{.45,.45,.5,.5},{.65,.65,.7,.75}};
  assert(shifted.InvalidFinger() < 0);
  auto in = lh::ControllerInput{};
  in.fingerIndex = .2; in.fingerMiddle = .15; in.fingerRing = .25; in.fingerPinky = .3;
  auto update = [&](Solver& solver, const FingerProfile* p, float dt=.005f) {
    return solver.Update(in,dt,.4f,1.f,true,true,true,true,true,p);
  };
  Solver solver;
  auto open = update(solver,&shifted);
  assert(open.indexApproach == 1.f && open.curl[0] == 0.f); // raw proximity is intentionally independent
  in.fingerIndex += .065;
  auto near = update(solver,&shifted);
  assert(near.indexApproach > .99f);
  in.fingerIndex = .2;
  in.triggerTouch = true;
  assert(update(solver,&shifted).indexApproach == 1.f);
  in.triggerTouch = false;
  in.fingerIndex = in.fingerMiddle = in.fingerRing = in.fingerPinky = .45;
  Solver transition;
  auto before = update(transition,nullptr);
  FingerProfile narrow{{0,0,0,0},{.1,.1,.1,.1},{.2,.2,.2,.2}};
  transition.ResetMapping();
  auto after = update(transition,&narrow);
  for (int f=0; f<4; ++f) assert(std::abs(after.curl[f]-before.curl[f]) < .05f);
  for (int i=0; i<200; ++i) after=update(transition,&narrow);
  for (float v : after.curl) assert(Near(v,1.f));
  transition.ResetMapping();
  before=after;
  after=update(transition,nullptr);
  for (int f=0; f<4; ++f) assert(std::abs(after.curl[f]-before.curl[f]) < .05f);
  std::cout << "PASS: independent raw cue, trigger contact, smooth curl mapping transitions\n";
}

static void BinaryIndexOverride() {
  auto in = lh::ControllerInput{};
  in.fingerIndex = .9;
  in.fingerMiddle = .2;
  in.fingerRing = .6;
  in.fingerPinky = .8;
  auto sample = [&](bool binary) {
    Solver solver;
    return solver.Update(in,.005f,.4f,1.f,true,true,true,true,true,nullptr,binary);
  };
  auto normal = sample(false), rescued = sample(true);
  assert(normal.indexApproach == 1.f && rescued.indexApproach == 0.f && rescued.curl[0] == 0.f);
  for (int i=1; i<4; ++i) assert(normal.curl[i] == rescued.curl[i]);
  in.triggerTouch = true;
  rescued = sample(true);
  assert(rescued.indexApproach == 1.f && rescued.curl[0] == 1.f);
  in.triggerTouch = false;
  in.trigger = .1;
  assert(sample(true).curl[0] == 1.f);
  std::cout << "PASS: binary index rescue ignores proximity, preserves other curls and trigger contact\n";
}

static void IndependentBiomech4() {
  using lh::openvr::FingerProfile;
  const FingerProfile user{{0,0,0,0},{0,0,0,0},{188./255,215./255,214./255,174./255}};
  const FingerProfile shifted{{.2,.15,.25,.3},{.45,.45,.5,.5},{.65,.65,.7,.75}};
  assert(user.InvalidFinger()<0 && shifted.InvalidFinger()<0);
  Solver stock, calibrated, other;
  lh::ControllerInput in{};
  bool curlsDiffer=false;
  for(int i=0;i<2000;++i) {
    in.fingerIndex = (i%100)/255.;
    in.fingerMiddle = (i%251)/255.;
    in.fingerRing = (i%171)/255.;
    in.fingerPinky = (i%197)/255.;
    in.triggerTouch = i%79==0;
    auto a=stock.Update(in,.005f,.4f,1.f,true,true,true,true,true);
    auto b=calibrated.Update(in,.005f,.4f,1.f,true,true,true,true,true,&user);
    if(i==1000) other.ResetMapping();
    auto c=other.Update(in,.005f,.4f,1.f,true,true,true,true,true,i<1000?&shifted:&user);
    assert(a.splay==b.splay && a.splay==c.splay && a.splayTarget==b.splayTarget && a.splayTarget==c.splayTarget);
    assert(a.indexApproach==b.indexApproach && a.indexApproach==c.indexApproach);
    curlsDiffer |= a.curl!=b.curl;
  }
  assert(curlsDiffer);
  Solver hold;
  in={}; in.fingerIndex=.04;
  auto first=hold.Update(in,.005f,.4f,1.f,true,true,true,true,true,&user);
  assert(first.indexApproach>.16f && first.indexApproach<.20f);
  for(int i=0;i<100;++i) {
    auto s=hold.Update(in,.005f,.4f,1.f,true,true,true,true,true,&user);
    assert(s.indexApproach==first.indexApproach);
  }
  in.fingerIndex=.08;
  auto next=hold.Update(in,.005f,.4f,1.f,true,true,true,true,true,&user);
  assert(next.indexApproach>.70f && next.indexApproach<.75f);
  std::cout << "PASS: original proportional splay independent of calibration, holds and mapping changes\n";
}

static void TouchMapParserAndLayout() {
  using namespace lh::touch_map;
  std::array<int,42> pads{};
  std::string block = "Fingers Norm:\r\n";
  for(int i=0;i<42;++i) block += std::to_string(i*6) + " ";
  std::string part = block.substr(0, block.size()-2);
  assert(ConsumePadBlocks(part,&pads)==0);
  part += block.substr(block.size()-2);
  assert(ConsumePadBlocks(part,&pads)==1);
  for(int i=0;i<42;++i) assert(pads[i]==i*6);
  std::string invalid = block;
  invalid.replace(invalid.find("246"),3,"256");
  assert(ConsumePadBlocks(invalid,&pads)==1 && pads[41]==256); // original compatibility
  std::string ignored = block;
  ignored.replace(0,13,"Fingers Raw:");
  assert(ConsumePadBlocks(ignored,&pads)==1); // same header variants as Godzilla
  std::string pair = block + block;
  assert(ConsumePadBlocks(pair,&pads)==2);
  for(bool right: {false,true}) {
    std::array<bool,32> seen{};
    for(int r=0;r<8;++r) for(int c=0;c<4;++c) {
      const auto ch = CapsensePadLayout::GripChannel(right,r,c);
      assert(ch>=0 && ch<32 && !seen[ch]); seen[ch]=true;
      assert(CapsensePadLayout::GripChannel(true,r,c)==CapsensePadLayout::GripChannel(false,7-r,3-c));
    }
  }
  // Physical test feedback: middle and pinky were reversed. Flip the
  // vertical axis on both hands without changing the wrap direction.
  constexpr int grip[8][4] = {
    {5,8,6,7}, {3,10,4,9}, {1,12,2,11}, {15,14,0,13},
    {18,31,17,16}, {20,29,19,30}, {22,27,21,28}, {24,25,23,26},
  };
  for(int r=0;r<8;++r) for(int c=0;c<4;++c) {
    assert(CapsensePadLayout::GripChannel(false,r,c)==grip[r][c]);
    assert(CapsensePadLayout::GripChannel(true,r,c)==grip[7-r][3-c]);
  }
  std::cout << "PASS: Godzilla-compatible 42-pad parser and corrected mirrored layout\n";
}

int main() {
  CalibratedSplayAndMappingTransitions();
  IndependentBiomech4();
  TouchMapParserAndLayout();
  BinaryIndexOverride();
  Calibration();
  DecodeAndFan(); std::cout<<"PASS: native 0x0700 parser -> Index decoder -> fan (synthetic Doorman-format reports)\n";
  RatioThumbAndIndex(); std::cout<<"PASS: ratio, continuous index, thumb distal targets and touch gating\n";
  LiveCaptureFanCue(); std::cout<<"PASS: capture-derived open-hand cue, preserved curl, fallback and smoothing\n";
  FilterAndBounds(); std::cout<<"PASS: Index Splay Estimation filter spike/settle/reset, independent state, 10,000 random samples\n";
}
