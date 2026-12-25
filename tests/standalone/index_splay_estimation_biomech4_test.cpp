#include "openvr/index_splay_estimation.hpp"
#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>
#include <random>
using namespace lh::openvr::index_splay_estimation;
using lh::ControllerInput;
constexpr float deg=360.f/kTau;
static Sample Pose(const ControllerInput& in,bool v4=true) {
  return Solver{}.Update(in,.01f,0.f,1.f,true,true,true,true,v4);
}
static void SetFinger(ControllerInput& in,int f,double x){
  switch(f){case 0:in.fingerIndex=x;break;case 1:in.fingerMiddle=x;break;case 2:in.fingerRing=x;break;case 3:in.fingerPinky=x;break;}
}
int main(){
  ControllerInput zero;
  const auto base=Pose(zero);
  auto approach=zero;approach.fingerIndex=.115;
  const auto v4=Pose(approach),v3=Pose(approach,false);
  assert(v4.indexApproach==1.f && v4.curl==base.curl && v4.jointCurl==base.jointCurl);
  const float increments[]={3.f,1.5f,-2.f,-2.f};
  for(int f=0;f<4;f++)assert(std::abs((v4.splay[f]-v3.splay[f])*deg-increments[f])<.001f);
  assert((v4.splay[3]-v4.splay[0])*deg<-14.99f);
  float last=base.splay[3]-base.splay[0];
  for(int n=0;n<=115;n++){
    approach.fingerIndex=n*.001;
    const auto a=Pose(approach),b=Pose(approach,false);
    assert(a.curl==base.curl && a.jointCurl==base.jointCurl);
    assert(a.splay[3]-a.splay[0]<=last+.000001f);
    if(a.indexApproach<=.55f)assert(a.splay==b.splay);
    last=a.splay[3]-a.splay[0];
  }
  auto pinky=zero;pinky.fingerPinky=.40;
  assert(Pose(pinky).splay==Pose(pinky,false).splay);
  assert(Pose(pinky).neighborTarget[2]*deg<-6.9f);
  pinky.triggerTouch=true;
  const auto p=Pose(pinky);assert(p.neighborTarget[2]<0.f);
  assert(p.curl[2]==0.f && p.jointCurl[2]==base.jointCurl[2]);
  auto closed=zero;for(int f=0;f<4;f++)SetFinger(closed,f,1.);
  for(float x:Pose(closed).splay)assert(std::abs(x)<1e-6f);
  std::mt19937 rng(19301);std::uniform_real_distribution<double> u(-.1,1.1);
  for(int receiver=0;receiver<4;receiver++){
    Solver old,next,other,scaled;
    for(int k=0;k<5000;k++){
      ControllerInput x,y;
      SetFinger(x,receiver,u(rng));y=x;
      for(int f=0;f<4;f++)if(f!=receiver)SetFinger(y,f,u(rng));
      x.gripForce=y.gripForce=u(rng);x.trigger=y.trigger=u(rng);
      x.triggerTouch=y.triggerTouch=k%15==0;x.aTouch=y.aTouch=k%11==0;x.bTouch=y.bTouch=k%17==0;
      // With no index cue, the extension targets must stay the same.
      if(k%3==0) { x.fingerIndex=y.fingerIndex=0; x.trigger=y.trigger=0; x.triggerTouch=y.triggerTouch=false; }
      if(k%29==0)x.gripForce=y.gripForce=std::numeric_limits<double>::quiet_NaN();
      if(k%67==0)SetFinger(y,(receiver+1)%4,std::numeric_limits<double>::infinity());
      const float dt=k%31==0?.23f:k%41==0?0.f:.01f;
      const auto a=old.Update(y,dt,.4f,1.f,true,true,true,true),
        b=next.Update(y,dt,.4f,1.f,true,true,true,true,true),
        c=other.Update(x,dt,.4f,1.f,true,true,true,true,true),
        z=scaled.Update(y,dt,.4f,0.f,true,true,true,true,true);
      assert(a.curl==b.curl&&a.jointCurl==b.jointCurl&&a.thumbTip==b.thumbTip&&a.thumbWeight==b.thumbWeight);
      assert(b.curl[receiver]==c.curl[receiver]&&b.jointCurl[receiver]==c.jointCurl[receiver]);
      assert(z.curl==b.curl&&z.jointCurl==b.jointCurl);
      if(b.indexApproach<=.55f)assert(a.splayTarget==b.splayTarget);
      for(int f=0;f<4;f++){
        assert(std::isfinite(b.splay[f])&&std::abs(b.splay[f])*deg<=11.001f);
        assert(z.splay[f]==0.f);
        if(f==2)assert(b.splayTarget[f]*deg>=-8.501f);
        if(f==3)assert(b.splayTarget[f]*deg>=-10.001f);
      }
    }
  }
  std::cout<<"PASS: 20,000 paired histories, exact v3 curl/joints/thumb, exact low-cue splay targets, monotonic full pre-curl closure, unchanged no-cue neighbor coupling and old ring/pinky limits\n";
}
