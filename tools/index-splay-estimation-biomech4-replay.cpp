// Compare the estimates from recorded 20 Hz inputs, not measured joint angles.
// The recording does not contain every skeleton update.
#include "openvr/index_splay_estimation.hpp"
#include <iostream>
#include <iomanip>
#include <fstream>
#include <sstream>
#include <map>
#include <vector>
#include <string>
using namespace lh::openvr::index_splay_estimation;
struct Track{Solver a,b;double last=-1;};
int main(int argc,char** argv){
  if(argc!=2)return 1;
  std::ifstream input(argv[1]);std::string line;
  if(!std::getline(input,line))return 1;
  std::map<std::string,Track> tracks;
  std::cout<<"report,t,hand,p_index,p_middle,p_ring,p_pinky,trigger,touch,grip,v3_index,v3_middle,v3_ring,v3_pinky,v4_index,v4_middle,v4_ring,v4_pinky,v3_c_index,v3_c_middle,v3_c_ring,v3_c_pinky,v4_c_index,v4_c_middle,v4_c_ring,v4_c_pinky,indexApproach,neighbor_index,neighbor_middle,neighbor_ring,neighbor_pinky\n";
  std::cout<<std::fixed<<std::setprecision(7);
  size_t rows=0;
  while(std::getline(input,line)){
    std::istringstream ss(line);std::vector<std::string> v;std::string cell;
    while(std::getline(ss,cell,','))v.push_back(cell);
    if(v.size()!=10)return 2;
    const auto t=std::stod(v[1]);auto &st=tracks[v[0]+":"+v[2]];
    const float dt=st.last<0?0.f:float(t-st.last);st.last=t;
    lh::ControllerInput in;in.fingerIndex=std::stod(v[3]);in.fingerMiddle=std::stod(v[4]);in.fingerRing=std::stod(v[5]);in.fingerPinky=std::stod(v[6]);
    in.trigger=std::stod(v[7]);in.triggerTouch=std::stoi(v[8])!=0;in.gripForce=std::stod(v[9]);
    const auto a=st.a.Update(in,dt,.4f,1.f,true,true,true,true),b=st.b.Update(in,dt,.4f,1.f,true,true,true,true,true);
    if(b.indexApproach<=.55f && a.splayTarget!=b.splayTarget)return 5;
    if(a.thumbTip!=b.thumbTip||a.thumbWeight!=b.thumbWeight||a.curl!=b.curl||a.jointCurl!=b.jointCurl)return 3;
    std::cout<<line;
    for(float x:a.splay)std::cout<<','<<x*360/kTau;
    for(float x:b.splay){if(!std::isfinite(x)||std::abs(x)*360/kTau>11.001f)return 4;std::cout<<','<<x*360/kTau;}
    for(float x:a.curl)std::cout<<','<<x;
    for(float x:b.curl)std::cout<<','<<x;
    std::cout<<','<<b.indexApproach;
    for(float x:b.neighborTarget)std::cout<<','<<x*360/kTau;
    std::cout<<'\n';++rows;
  }
  std::cerr<<"PASS: "<<rows<<" rows, "<<tracks.size()<<" independent report/hand tracks; exact curl/joint/thumb and low-cue splay target equivalence, bounded finite splay\n";
}
