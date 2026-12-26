// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "migoto/engine.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <deque>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace ms {

struct UiPointer {
 unsigned width=0,height=0;
 float screenX=0,screenY=0,x=0,y=0;
 bool valid=false,mouse=false,visible=false;
 unsigned dpi=96;
 std::array<unsigned,4> insets{};

 void apply(migoto::Engine& engine,unsigned renderWidth,unsigned renderHeight)const{
  auto& host=engine.host;
  if(renderWidth&&renderHeight){host["res_width"]=float(renderWidth);host["res_height"]=float(renderHeight);}
  host["window_width"]=float(width?width:renderWidth);host["window_height"]=float(height?height:renderHeight);
  host["effective_dpi"]=float(dpi);
  host["cursor_hotspot_x"]=0;host["cursor_hotspot_y"]=0;
  host["cursor_showing"]=valid&&mouse&&visible?1.f:0.f;
  if(valid&&width&&height){
   host["cursor_screen_x"]=screenX;host["cursor_screen_y"]=screenY;
   host["cursor_window_x"]=x;host["cursor_window_y"]=y;
   host["cursor_x"]=x/float(width);host["cursor_y"]=y/float(height);
  }else{
   for(const auto* name:{"cursor_screen_x","cursor_screen_y","cursor_window_x","cursor_window_y","cursor_x","cursor_y"}){
    host.erase(name);
   }
  }
 }
};

struct UiRect {
 float left,top,right,bottom;
 bool contains(float x,float y)const{return x>=left&&x<right&&y>=top&&y<bottom;}
};
// A fixed-aspect panel and its controls share the same normalized canvas.
// Only shrink the long axis and keep the edge nearest the panel anchored.
struct UiCanvas {
 float sx=1,sy=1,dx=0,dy=0;
 static UiCanvas fit(UiRect r,unsigned w,unsigned h,unsigned texW,unsigned texH){
  if(!w||!h||!texW||!texH||r.right<=r.left||r.bottom<=r.top)return {};
  const float ratio=float(texW)/texH*(r.bottom-r.top)/(r.right-r.left)*float(h)/w;
  if(!std::isfinite(ratio)||ratio<.5f||ratio>2.f||std::abs(1-ratio)<.02f)return {};
  const auto anchor=[](float sum){return sum<.9f?0.f:sum>1.1f?1.f:.5f;};
  if(ratio<1)return {ratio,1,anchor(r.left+r.right)*(1-ratio),0};
  return {1,1/ratio,0,anchor(r.top+r.bottom)*(1-1/ratio)};
 }
 void inverse(migoto::Engine& engine)const{
  auto& host=engine.host;
  if(auto x=host.find("cursor_x");x!=host.end())x->second=(x->second-dx)/sx;
  if(auto y=host.find("cursor_y");y!=host.end())y->second=(y->second-dy)/sy;
 }
};
struct UiAction {
 UiRect rect;
 uint64_t target;
 unsigned action;
};

class UiInput {
 struct Edge {uint64_t number;double time;migoto::Buttons buttons;bool reset=false;};
 std::mutex mutex;
 std::deque<Edge> recent;
 migoto::Buttons buttons;
 UiPointer pointer;
 std::vector<UiRect> regions;
 std::vector<UiAction> actions;
 std::optional<UiAction> pendingAction;
 bool ownsButton=false;
 uint64_t sequence=0;
 uint64_t focus=0;
 uint64_t viewport=0;
 static constexpr size_t capacity=128;
 static double clock(){return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();}
 void remember(bool reset=false){
  if(recent.size()==capacity)recent.pop_front();
  recent.push_back({++sequence,clock(),buttons,reset});
 }
public:
 struct Layout {uint64_t focus=0,viewport=0;};
 struct Frame {
  UiPointer pointer;
  std::vector<Edge> changes;
  migoto::Buttons held;
  bool lost=false;
  double time=0;
  void dispatch(migoto::Engine& engine)const{
   if(lost){engine.physicalInput({},time,true);}
   for(const auto& change:changes){engine.physicalInput(change.buttons,change.time,change.reset);}
   engine.physicalInput(held,time);
  }
 };
 void captureIfCurrent(Layout layout,std::vector<UiRect> drawn,std::vector<UiAction> controls={}){
  std::lock_guard<std::mutex> lock(mutex);
  if(layout.focus==focus&&layout.viewport==viewport){regions=std::move(drawn);actions=std::move(controls);}
 }
 void clearCapture(){
  std::lock_guard<std::mutex> lock(mutex);
  regions.clear();
  actions.clear();pendingAction.reset();
 }
 void key(unsigned code,bool pressed){
  if(!code||code>=buttons.size())return;
  std::lock_guard<std::mutex> lock(mutex);
  if(code==1&&ownsButton){
   if(!pressed){ownsButton=false;}
   return;
  }
  if(code==1&&pressed&&pointer.valid&&pointer.width&&pointer.height){
   const auto hit=std::find_if(actions.rbegin(),actions.rend(),[&](const auto& item){
    return item.rect.contains(pointer.x/float(pointer.width),pointer.y/float(pointer.height));
   });
   if(hit!=actions.rend()){pendingAction=*hit;ownsButton=true;return;}
  }
  if(buttons[code]!=pressed){buttons[code]=pressed;remember();}
 }
 void window(unsigned width,unsigned height,unsigned dpi=96,std::array<unsigned,4> insets={}){
  std::lock_guard<std::mutex> lock(mutex);
  if(pointer.width!=width||pointer.height!=height||pointer.dpi!=(dpi?dpi:96)||pointer.insets!=insets){
   ++viewport;pointer.valid=false;regions.clear();actions.clear();pendingAction.reset();
  }
  pointer.width=width;pointer.height=height;
  pointer.dpi=dpi?dpi:96;
  pointer.insets=insets;
 }
 bool motion(float sx,float sy,float x,float y,bool mouse,bool visible,bool requireHit=false){
  if(!std::isfinite(sx)||!std::isfinite(sy)||!std::isfinite(x)||!std::isfinite(y))return false;
  std::lock_guard<std::mutex> lock(mutex);
  const bool hit=pointer.width&&pointer.height&&([&]{
   const auto X=x/float(pointer.width),Y=y/float(pointer.height);
   return std::any_of(regions.begin(),regions.end(),[&](const auto& area){return area.contains(X,Y);})||
          std::any_of(actions.begin(),actions.end(),[&](const auto& item){return item.rect.contains(X,Y);});
  })();
  if(requireHit&&!hit)return false;
  pointer.screenX=sx;pointer.screenY=sy;pointer.x=x;pointer.y=y;
  pointer.valid=true;pointer.mouse=mouse;pointer.visible=visible;
  return hit;
 }
 void reset(){
  std::lock_guard<std::mutex> lock(mutex);
  ++focus;pointer.valid=false;buttons.reset();remember(true);
  regions.clear();actions.clear();pendingAction.reset();ownsButton=false;
 }
 UiPointer position(Layout& layout){
  std::lock_guard<std::mutex> lock(mutex);
  layout={focus,viewport};
  return pointer;
 }
 std::optional<UiAction> takeAction(){
  std::lock_guard<std::mutex> lock(mutex);
  return std::exchange(pendingAction,std::nullopt);
 }
 Frame frame(uint64_t& seen){
  std::lock_guard<std::mutex> lock(mutex);
  Frame result;result.pointer=pointer;result.held=buttons;result.time=clock();
  if(!recent.empty()){
   result.lost=seen+1<recent.front().number;
   for(const auto& edge:recent){if(edge.number>seen)result.changes.push_back(edge);}
  }
  seen=sequence;
  return result;
 }
};
inline UiInput& uiInput(){static UiInput input;return input;}

} // namespace ms
