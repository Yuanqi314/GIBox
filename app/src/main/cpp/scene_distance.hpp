#pragma once
#include "runtime.hpp"
#include <array>
#include <atomic>
#include <cmath>
#include <utility>

namespace ms::sceneDistance {
inline int percent(double value){
 return value>=100&&value<=2000&&std::floor(value)==value?int(value):100;
}

inline std::atomic<bool> installed{false};
inline std::atomic<int> activePercent{100};

// JFNAFMMNDLP.JFEOEMGGPNH: None=0, LOD=1, HLOD=2. Count changes of
// the committed sector state separately from queries for a prospective state.
// Streaming jobs must never allocate, log, or keep managed pointers here.
struct Counters {
 std::atomic<unsigned> updates{0},queries{0},extended{0},toLod{0},fromHlod{0},toHlod{0},furthest{0};

 void observe(int before,int after,float distance){
  updates.fetch_add(1,std::memory_order_relaxed);
  if(after==1){
   if(before!=1)toLod.fetch_add(1,std::memory_order_relaxed);
   if(before==2)fromHlod.fetch_add(1,std::memory_order_relaxed);
   if(distance>0&&distance<1.e8f){
    auto value=unsigned(distance),old=furthest.load(std::memory_order_relaxed);
    while(value>old&&!furthest.compare_exchange_weak(old,value,std::memory_order_relaxed)){}
   }
  }else if(after==2&&before!=2)toHlod.fetch_add(1,std::memory_order_relaxed);
 }

 void clear(){
  updates=0;queries=0;extended=0;toLod=0;fromHlod=0;toHlod=0;furthest=0;
 }
 std::string report(){
  return "区块更新="+std::to_string(updates.exchange(0))+" 独立判定="+std::to_string(queries.exchange(0))+
   " 局部上限调整="+std::to_string(extended.exchange(0))+" 转入LOD="+std::to_string(toLod.exchange(0))+
   " 其中HLOD转LOD="+std::to_string(fromHlod.exchange(0))+" 转入HLOD="+std::to_string(toHlod.exchange(0))+
   " LOD最远判定距离="+std::to_string(furthest.exchange(0));
 }
};
inline Counters counters;

// Both the inlined update and the standalone decision clamp the scaled
// threshold to KGAGHANIJHI when positive. Extend only that sector during
// evaluation. A nested or overlapping call must never compound a live cap.
// On a slot collision retain the game's stricter limit instead of waiting.
class SectorLimit {
 inline static std::array<std::atomic<bool>,1024> busy{};
 std::atomic<bool>* slot=nullptr;
 Ptr address=0;
 float original=0,written=0;
 public:
 SectorLimit(Ptr sector,int scale){
  if(!sector||scale<=100||!abi::sector.limit)return;
  auto& guard=busy[(sector>>4)%busy.size()];
  if(guard.exchange(true,std::memory_order_acquire))return;
  slot=&guard;
  const Ptr field=sector+abi::sector.limit;
  original=load<float>(field);
  written=original*(scale/100.f);
  if(original>0&&written>original&&std::isfinite(written)){
   address=field;
   store<float>(address,written);
   counters.extended.fetch_add(1,std::memory_order_relaxed);
  }
 }
 SectorLimit(const SectorLimit&)=delete;
 SectorLimit& operator=(const SectorLimit&)=delete;
 ~SectorLimit(){
  if(address&&load<float>(address)==written)store<float>(address,original);
  if(slot)slot->store(false,std::memory_order_release);
 }
};

// IFPJDMEPANA contains two inlined sector decisions. AEJJAJDFKAN is also
// called separately, but its return alone does not mean an actual transition.
template<class F> inline void updateSector(Ptr sector,F run){
 const int scale=activePercent.load(std::memory_order_relaxed);
 if(scale==100||!sector)return run();
 const int before=load<int32_t>(sector+abi::sector.state);
 {
  SectorLimit limit(sector,scale);
  run();
 }
 counters.observe(before,load<int32_t>(sector+abi::sector.state),load<float>(sector+abi::sector.distance));
}
template<class F> inline int32_t decideSector(Ptr sector,F run){
 const int scale=activePercent.load(std::memory_order_relaxed);
 if(scale==100||!sector)return run();
 counters.queries.fetch_add(1,std::memory_order_relaxed);
 SectorLimit limit(sector,scale);
 return run();
}

// The game first compares the sector distance to loadMaxDistance, then
// computes its HLOD threshold. GetLodLevelRatio separately scales the detail
// test for scene objects. Leave layer preload, activation and physics alone.
class Override {
 struct Field {
  uintptr_t offset;
  float base=0,written=0;
  bool owned=false;
 };
 std::array<Field,4> fields{{{0x34},{0x40},{0x44},{0x58}}}; // object LOD, layer HLOD, city/sector HLOD, sector range
 uint64_t reportAt=0;
 Ptr profile=0,native=0;
 uint32_t handle=0;
 int applied=100;

 public:
 void reset(Engine& e){
  activePercent.store(100,std::memory_order_relaxed);
  reportAt=0;
  if(!profile)return;
  if(load<Ptr>(profile+0x10)==native){
   for(auto& f:fields)if(f.owned&&load<float>(profile+f.offset)==f.written)
    store<float>(profile+f.offset,f.base);
  }
  profile=native=0;
  applied=100;
  for(auto& f:fields)f.owned=false;
  e.call<void>(abi::unpin,std::exchange(handle,0));
 }

 bool reportDue(uint64_t now){
  if(!profile||now<reportAt)return false;
  const bool due=reportAt!=0;
  reportAt=now+10000;
  return due;
 }

 // True on a transition, for one diagnostic per profile or slider change.
 bool update(Engine& e,int requested){
  if(requested==100||!abi::streamingProfileSlot||!installed.load(std::memory_order_acquire)){
   if(!profile)return false;
   reset(e);
   return true;
  }
  const Ptr root=load<Ptr>(e.base+abi::at(abi::manager));
  const Ptr current=root?load<Ptr>(root+abi::streamingProfileSlot):0;
  const Ptr object=current?load<Ptr>(current+0x10):0;
  if(profile&&(current!=profile||object!=native))reset(e);
  if(!object)return false;
  if(!profile){
   handle=e.call<uint32_t>(abi::pin,current,2,Ptr(0));
   if(!handle)return false;
   profile=current;
   native=object;
  }
  for(auto& f:fields){
   const float value=load<float>(profile+f.offset);
   // A quality change can rewrite just one field on the same profile.
   if(!f.owned||value!=f.written)f.base=value;
   const float scaled=f.base*(requested/100.f);
   f.owned=f.base>0&&std::isfinite(scaled);
   if(!f.owned)continue;
   if(value!=scaled)store<float>(profile+f.offset,scaled);
   f.written=scaled;
  }
  if(applied==requested)return false;
  applied=requested;
  reportAt=0;
  counters.clear();
  activePercent.store(applied,std::memory_order_relaxed);
  return true;
 }
};
}
