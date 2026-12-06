// SPDX-License-Identifier: GPL-3.0-only
// The game-side adapter of the 3DMigoto logic core (migoto/): an animation model's INI files run in the game, and
// what its draws select picks the prebuilt frame (experiments.logicCore; the old FrameLoop otherwise, and when this
// fails). No Unity or JNI here: runtime.cpp asks for a frame index and applies it the way it applies FrameLoop's.
//
// Order, as on PC: the draws of a frame, then its Present ([Present] pre, input, transitions, post). Each engine frame
// the game presents is one Present followed by the next frame's draws, so the selection read after a tick is what
// the coming frame draws. The draws replayed are the ones model.json "logic.passes" states (the converter's GIMI
// layout); their order of slot checks is an assumption about the host d3dx.ini, stated there.
#pragma once
#include "migoto/adapters.hpp"
#include "migoto/tex_fx.hpp"
#include "model.hpp"
#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>

namespace ms {

inline std::string logicPersistFile(const std::string& shared,const std::string& name){
 return shared+"/logic-persist/"+name+".json";
}
inline std::map<std::string,float> readLogicPersist(const std::string& file,const std::string& main,std::string* different=nullptr,
                                                  std::map<std::string,uint64_t>* appEdits=nullptr){
 if(!exists(file))return {};
 const auto j=JsonParser(text(file)).parse();
 require(j.type==Json::Object&&j.at("format").type==Json::String&&j.at("format").string=="gibox-logic-persist","不是持久变量文件");
 const auto& ns=j.at("main");
 if(ns.type!=Json::String||ns.string!=main){if(different){*different=ns.type==Json::String?ns.string:"?";}return {};}
 const auto& values=j.at("values");
 require(values.type==Json::Object&&values.object.size()<=4096,"持久变量列表无效");
 std::map<std::string,float> out;
 for(const auto& kv:values.object){
  require(kv.first.size()>1&&kv.first[0]=='$'&&kv.second.type==Json::Number&&
          std::fabs(kv.second.number)<=std::numeric_limits<float>::max(),"持久变量无效："+kv.first);
  out[kv.first]=float(kv.second.number);
 }
 if(appEdits){
  for(const auto& [var,rev]:j.at("appEdits").object){
   if(rev.type==Json::Number&&rev.number>0&&rev.number<=9007199254740991.&&std::floor(rev.number)==rev.number){
    appEdits->emplace(var,uint64_t(rev.number));
   }
  }
 }
 return out;
}
inline std::string logicPersistText(const std::string& main,const std::map<std::string,float>& values,
                                    const std::map<std::string,uint64_t>& appEdits={}){
 std::string out="{\"format\":\"gibox-logic-persist\",\"version\":1,\"main\":"+quote(main)+",\"values\":{";
 bool first=true;
 for(const auto& kv:values){
  if(!std::isfinite(kv.second))continue;
  char number[32];std::snprintf(number,sizeof number,"%.9g",double(kv.second));
  out+=(first?"":",")+quote(kv.first)+":"+number;first=false;
 }
 out+="}";
 if(!appEdits.empty()){
  out+=",\"appEdits\":{";
  bool firstEdit=true;
  for(const auto& [var,rev]:appEdits){out+=(firstEdit?"":",")+quote(var)+":"+std::to_string(rev);firstEdit=false;}
  out+="}";
 }
 return out+"}\n";
}

class LogicDriver {
public:
 enum class Source {Replay,Live,VulkanModel};
 struct IndexedInstances {
  uint32_t count=1,first=0;
  bool fromCaller=false,callerGeometry=false;
  std::optional<migoto::DrawArguments> procedural{};
  bool packedGeometry()const{return !callerGeometry&&!procedural;}
 };
 struct ShaderDraw {migoto::IssuedDraw issued;std::vector<std::string> deferredSlots;};
 struct TransparencyDraw {
  size_t beforeDraw=0,pairedDraws=0;
  bool afterCaller=false,nativeGeometry=false;
  migoto::IssuedDraw issued;
  std::string packedSignature;
 };
 struct LiveDraw {std::string signature;size_t pre=0,total=0,packed=0;bool original=true;std::vector<migoto::ShaderRegexInputs> effects;
                  std::vector<std::string> shaderCalls{};std::vector<std::vector<std::string>> shaderStacks{};
                  migoto::ShaderRegexInputs callerEffect;std::vector<std::string> unsupported;
                  std::vector<TransparencyDraw> texFxRequests{};
                  std::vector<migoto::AttachmentClear> clears{};
                  std::vector<migoto::ResourceCopy> copies{};std::vector<migoto::AttachmentBinding> outputs{};std::vector<IndexedInstances> instances{};
                  std::map<size_t,ShaderDraw> shaderResources{};
                  std::map<size_t,migoto::IssuedDraw> dispatches{};
                  std::vector<size_t> packedSignatureEnds{};};
 using Bindings=std::map<std::string,migoto::Ref>;
 struct RelatedDraw {Bindings original;Bindings selected;std::vector<std::string> unsupported{};};
 struct Stats {uint64_t presents=0,gaps=0,misses=0,changes=0,keys=0,stepUs=0,maxStepUs=0;};
 // Refuses logic data it cannot match by (spec.unsupported); the runtime then keeps FrameLoop and logs why.
 // persisted: the persist variables saved for this model, by full name (persistent()); others are ignored, as upstream
 // ignores d3dx_user.ini lines for variables that are not persist.
 explicit LogicDriver(const LogicSpec& s,const std::map<std::string,float>& persisted={},Source source=Source::Replay,
                      const std::vector<migoto::IniFile>& libraries={},std::shared_ptr<migoto::Engine> publicScope={}):spec(s){
  if(!spec.unsupported.empty())throw std::runtime_error(spec.unsupported);
  std::vector<migoto::IniFile> files;for(auto& f:spec.files)files.push_back({f.ns,f.text});
  if(source==Source::Replay){migoto::texFx::addComponentGeometry(files);}
  files.insert(files.end(),libraries.begin(),libraries.end());
  engine.linkPublic(std::move(publicScope));
  engine.materialCalls=spec.materialCalls;engine.load(files,source==Source::VulkanModel);engine.start(persisted);
  for(auto& p:persisted){auto g=engine.globals.find(p.first);if(g!=engine.globals.end()&&(g->second.flags&migoto::VarPersist))restored.insert(p.first);}
  for(auto& r:engine.resources)if(!spec.resources.count(r.first)&&!engine.materialResources.count(r.first))unknown.push_back(r.second.name);
  if(source==Source::Replay){
   for(auto& p:spec.passes){migoto::Session::Pass x;x.name=p.name;for(auto& b:p.bindings)x.draw.bindings[b.first]=migoto::Ref::game(b.second);x.draw.checks=p.checks;x.draw.call=p.call;passes.push_back(std::move(x));}
   draws();
  }}
 void present(double seconds,bool preHandled=false){engine.frame(seconds,preHandled);stats.presents++;}
 void releasePublicReferences(){engine.releasePublicReferences();}
 // A related pass (for example skinning) can supply resource bindings for the indexed draw.
 RelatedDraw observe(const migoto::DrawInfo& d,migoto::DrawUndo* undo=nullptr){
  auto r=engine.draw(d,undo);
  if(!r.customShaders.empty()||!r.shaderCalls.empty()||!r.clears.empty()||!r.copies.empty()||!r.outputs.empty()||r.unsupported){
   auto problems=std::move(r.unsupportedCommands);
   for(const auto& shader:r.shaderCalls){problems.push_back("run = "+shader+"：蒙皮关联阶段无法执行 CustomShader");}
   for(const auto& shader:r.customShaders){problems.push_back("run = "+shader+"：蒙皮关联阶段无法执行 CustomShader");}
   if(!r.clears.empty()||!r.copies.empty()||!r.outputs.empty()){problems.push_back("蒙皮关联阶段无法操作绘制附件");}
   if(problems.empty()){problems.push_back("蒙皮关联的 INI 命令无法执行");}
   return {{},{},std::move(problems)};
  }
  if(r.draws.empty())return {d.bindings,std::move(r.bindings)};
  // GIMI's Blend override issues one non-indexed draw for skinning. The converter takes the bindings at
  // that draw; Vulkan already computes the packed vertices with its own dispatch.
  if(r.draws.size()!=1)return {};
  auto& draw=r.draws.front();
  if(draw.kind!="draw"||(!draw.automatic&&!draw.fromCaller&&
     (draw.args.size()!=2||!std::isfinite(draw.args[0])||draw.args[0]<=0||draw.args[1]!=0)))return {};
  return {d.bindings,std::move(draw.bindings)};}
 void useRelated(const std::string& name,const RelatedDraw& related){
  liveBindings[name]=related.original;
  current[name].bindings=related.selected;}
 LiveDraw drawLive(const std::string& part,const migoto::DrawInfo& d,migoto::DrawUndo* undo=nullptr){
  migoto::DrawUndo local;
  auto result=engine.draw(d,undo?undo:&local);
  if(result.unsupported){
   LiveDraw fallback;
   fallback.unsupported=std::move(result.unsupportedCommands);
   return fallback;
  }
  auto effectSlot=[&](const std::string& slot){return d.shaderRegex&&(slot=="ps-t69"||slot=="ps-t70");};
  auto computeSlot=[](const std::string& slot){return migoto::startsWith(slot,"cs-");};
  auto sameBindings=[&](const Bindings& compared,const std::vector<std::string>& ignored=std::vector<std::string>{},bool ignoreGeometry=false){
   auto same=[&](const Bindings& a,const Bindings& b){
    return std::all_of(a.begin(),a.end(),[&](const auto& item){
     if(ignoreGeometry&&(item.first=="ib"||(migoto::startsWith(item.first,"vb")&&migoto::slotName(item.first))))return true;
     if(effectSlot(item.first)||computeSlot(item.first)||std::find(ignored.begin(),ignored.end(),item.first)!=ignored.end())return true;
     const auto at=b.find(item.first);
     return at!=b.end()&&at->second==item.second;
    });
   };
   return same(compared,d.bindings)&&same(d.bindings,compared);
  };
  if(!result.customShaders.empty()){
   LiveDraw fallback;
   for(const auto& name:result.customShaders){fallback.unsupported.push_back("run = "+name+"：无法执行该 CustomShader 段");}
   return fallback;
  }
  if(!result.skip&&!sameBindings(result.bindings))return {};
  const auto fields=spec.parts.find(part);if(fields==spec.parts.end())return {};
  std::set<std::string> slots;
  for(const auto& field:fields->second){if(field.pass==part){slots.insert(field.slot);}}
  const auto packedBindings=[&](const migoto::IssuedDraw& draw,auto&& defer){
   for(const auto& binding:draw.bindings){
    if(binding.first.rfind("mat-",0)==0&&slots.count(binding.first))continue;
    const auto original=d.bindings.find(binding.first);
    if(original!=d.bindings.end()&&binding.second==original->second)continue;
    if(effectSlot(binding.first)||computeSlot(binding.first))continue;
    if(result.skip&&!slots.count(binding.first)&&capturedPixelBinding(binding,draw.bindings,slots))continue;
    if(!slots.count(binding.first)&&defer(binding.first))continue;
    if(result.skip&&!slots.count(binding.first)&&unusedPixelBinding(binding.first,binding.second))continue;
    if(!slots.count(binding.first)||binding.second.kind!=migoto::Ref::Mod)return false;
   }
   return true;
  };
  LiveDraw plan;plan.original=!result.skip;plan.shaderCalls=std::move(result.shaderCalls);
  std::vector<size_t> precedingDraws;
  if(!result.clears.empty()||!result.copies.empty()||!result.outputs.empty()||!result.texFxRequests.empty()){
   precedingDraws.resize(result.draws.size()+1);
  }
  for(size_t i=0;i<result.draws.size();i++){
   const auto& draw=result.draws[i];
   if(!precedingDraws.empty()){precedingDraws[i]=plan.total;}
   if(emptyIndexed(draw))continue;
   if(draw.kind=="drawauto"){
    LiveDraw fallback;
    fallback.unsupported.push_back(draw.where+"：Vulkan 未跟踪 drawauto 所需的流输出计数");
    return fallback;
   }
   const auto ib=draw.bindings.find("ib");
   const bool instanced=draw.kind=="drawindexedinstanced";
   const bool dispatch=draw.kind=="dispatch";
   IndexedInstances instance;
   const bool customResources=!dispatch&&d.skinShaderResources&&!draw.shaderStack.empty()&&d.skinShaderResources(draw.shaderStack);
   std::vector<std::string> deferred;
   const auto defer=[&](const std::string& slot){
    if(!customResources||!migoto::slotName(slot)||
       (!migoto::startsWith(slot,"ps-")&&!migoto::startsWith(slot,"vs-")))return false;
    deferred.push_back(slot);
    return true;
   };
   const bool procedural=draw.scopedNonIndexed()||draw.autoVertices();
   if(dispatch){
    plan.dispatches.emplace(plan.total,draw);
    instance.count=0;
   }else if(draw.fromCaller||procedural){
    // The packed converter captures only declared MOD index ranges. With game geometry bound, the original
    // command already contains the precise first index, index count, base vertex and instance range.
    if(customResources){
     for(const auto& [slot,ref]:draw.bindings){
      const auto original=d.bindings.find(slot);
      if(!effectSlot(slot)&&(original==d.bindings.end()||original->second!=ref)){defer(slot);}
     }
    }
    if(!sameBindings(draw.bindings,deferred,procedural)){
     LiveDraw fallback;
     fallback.unsupported.push_back(draw.where+"："+draw.line+" 需要原版索引、顶点及材质绑定");
     return fallback;
    }
    if(procedural){
     instance.procedural=draw.autoVertices()?std::optional(migoto::DrawArguments{}):draw.explicitArguments();
     if(!instance.procedural){
      LiveDraw fallback;
      fallback.unsupported.push_back(draw.where+"："+draw.line+" 非索引绘制的顶点或实例参数无效");
      return fallback;
     }
    }else{instance.fromCaller=instance.callerGeometry=true;}
   }else{
    ++plan.packed;
    if((!instanced&&draw.kind!="drawindexed")||ib==draw.bindings.end()||ib->second.kind!=migoto::Ref::Mod)return {};
    if(draw.automatic){instance.fromCaller=instanced;}
    else{
     const auto args=draw.explicitArguments();
     if(!args||args->count>INT32_MAX||args->first>INT32_MAX)return {};
     instance.count=args->instances;instance.first=args->firstInstance;
    }
    if(!packedBindings(draw,defer))return {};
   }
   if(customResources||draw.autoVertices()){
    migoto::IssuedDraw snapshot;
    snapshot.bindings=draw.bindings;snapshot.outputs=draw.outputs;snapshot.shaderParams=draw.shaderParams;
    snapshot.automatic=draw.automatic;snapshot.kind=draw.kind;snapshot.where=draw.where;
    plan.shaderResources.emplace(plan.total,ShaderDraw{std::move(snapshot),std::move(deferred)});
   }
   plan.instances.push_back(instance);
   if(i<result.preDraws){plan.pre++;}
   plan.total++;
   if(!plan.shaderCalls.empty()){plan.shaderStacks.push_back(draw.shaderStack);}
   if(d.shaderRegex){plan.effects.push_back(draw.shaderRegex);}
  }
  if(!precedingDraws.empty()){
   precedingDraws.back()=plan.total;
   const auto remap=[&](auto& commands){
    for(auto& op:commands){
     if(op.beforeDraw>=precedingDraws.size())return false;
     op.beforeDraw=precedingDraws[op.beforeDraw];
    }
    return true;
   };
   if(!remap(result.clears)||!remap(result.copies)||!remap(result.outputs))return {};
   plan.clears=std::move(result.clears);
   plan.copies=std::move(result.copies);
   plan.outputs=std::move(result.outputs);
   for(auto& request:result.texFxRequests){
    auto& draw=request.draw;
    TransparencyDraw layer;
    layer.beforeDraw=precedingDraws.at(request.beforeDraw);
    layer.afterCaller=request.afterCaller;
    layer.pairedDraws=request.pairedDraws;
    const auto ib=draw.bindings.find("ib");
    if(draw.shaderStack.empty()){
     if(sameBindings(draw.bindings)){layer.nativeGeometry=true;}
     else if(!draw.fromCaller&&(draw.kind=="drawindexed"||draw.kind=="drawindexedinstanced")&&
             ib!=draw.bindings.end()&&ib->second.kind==migoto::Ref::Mod&&
             packedBindings(draw,[](const auto&){return false;})){
      appendPackedDraw(layer.packedSignature,part,fields->second,draw,&d.bindings);
     }
    }
    layer.issued=std::move(draw);
    plan.texFxRequests.push_back(std::move(layer));
   }
  }
  plan.callerEffect=std::move(result.shaderRegex);
  plan.signature=signature(part,&result,&d.bindings,plan.packed?&plan.packedSignatureEnds:nullptr);
  if(!undo){local.commit();}
  return plan;}
 // The prebuilt choice (animation frame or outfit) the current selection matches; -1 when it matches none.
 int frame()const{return matched;}
 // engineFrame: the game's frame counter (Time.frameCount); seconds: a monotonic clock. Returns true when the
 // matched frame changed. The first call only starts the clock; a jump of more than 240 frames is not replayed.
 bool tick(uint32_t engineFrame,double seconds){
  if(!clock){clock=true;last=engineFrame;return false;}
  uint32_t elapsed=engineFrame-last;if(!elapsed)return false;last=engineFrame;
  if(elapsed>240){stats.gaps++;return false;}
  auto start=std::chrono::steady_clock::now();int before=matched;
  for(uint32_t n=0;n<elapsed;n++){present(seconds);draws();}
  auto us=uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count());stats.stepUs+=us;stats.maxStepUs=std::max(stats.maxStepUs,us);
  if(matched!=before)stats.changes++;
  return matched!=before;}
 // A part's selection in the converter's signature form (ModelConverter.logicSignature): "hidden" (skipped, no draw
 // of its own), "original" (the game's draw, not replaced), or its issued draws in the order the core issued them,
 // each with its kind, range and the identity of every field; "original|" first when the game's draw is not skipped.
 // A drawindexed of 0 indices, or one with ib = null, draws nothing and is not recorded (the converter's rules,
 // ModelConverter drawCalls).
 std::string signature(const std::string& part,const migoto::DrawResult* live=nullptr,const Bindings* original=nullptr,
                       std::vector<size_t>* packedEnds=nullptr)const{
  auto it=spec.parts.find(part);auto own=current.find(part);if(it==spec.parts.end()||(!live&&own==current.end()))return "?";
  const auto& r=live?*live:own->second;std::vector<const migoto::IssuedDraw*> drawn;
  for(auto& d:r.draws){if(!d.fromCaller&&!d.scopedNonIndexed()&&!d.autoVertices()&&d.kind!="dispatch"&&!emptyIndexed(d)){drawn.push_back(&d);}}
  if(drawn.empty())return r.skip?"hidden":"original";
  std::string out=r.skip?"":"original|";
  for(auto* p:drawn){
   appendPackedDraw(out,part,it->second,*p,live?original:nullptr);
   if(packedEnds){packedEnds->push_back(out.size());}
  }
  return out;}
private:
 void appendPackedDraw(std::string& out,const std::string& part,const std::vector<LogicSpec::Field>& fields,
                       const migoto::IssuedDraw& d,const Bindings* original)const{
   const bool instanced=d.kind=="drawindexedinstanced";
   const bool indexed=instanced||d.kind=="drawindexed";
   out+="kind="+std::string(indexed?"drawindexed":d.kind)+";";
   if(indexed&&d.automatic)out+="count=auto;start=0;base=0;";
   else if(indexed&&d.args.size()==(instanced?5u:3u))out+="count="+number(d.args[0])+";start="+number(d.args[instanced?2:1])+";base="+number(d.args[instanced?3:2])+";";
   else{out+="args=";for(size_t i=0;i<d.args.size();i++)out+=(i?",":"")+number(d.args[i]);out+=d.automatic?";auto":"";out+=";";}
   for(auto& f:fields){const std::map<std::string,migoto::Ref>* b=&d.bindings;
    if(f.pass!=part){auto other=current.find(f.pass);b=nullptr;if(other!=current.end())b=other->second.draws.empty()?&other->second.bindings:&other->second.draws.front().bindings;}
    migoto::Ref ref;if(b){auto x=b->find(f.slot);if(x!=b->end())ref=x->second;}
    if(original&&ref.kind==migoto::Ref::Game){
     const auto initial=liveBindings.find(f.pass);
     const auto* bindings=f.pass==part?original:initial==liveBindings.end()?nullptr:&initial->second;
     if(bindings){
      const auto slot=bindings->find(f.slot);if(slot!=bindings->end()&&slot->second==ref){ref={};}
     }
    }
    out+=f.name+"="+identity(ref)+";";}
   out+="|";
 }
public:
 // An outside choice (the App's outfit selection, until keys reach the core): the variable as the main INI names it.
 // False when the logic has no such variable. The next tick's draws see it.
 bool set(const std::string& name,int value){std::string low=name;for(auto& c:low)if(c>='A'&&c<='Z')c=char(c-'A'+'a');migoto::Var* v=engine.privateGlobal(low,spec.mainNs);if(!v)return false;
  if(v->value!=float(value)){v->value=float(value);if(v->flags&migoto::VarPersist)engine.persistDirty=true;}return true;}
 // A press of a [Key] the model lists (cycle or toggle): down and up, dispatched in the next Present after its pre list,
 // as upstream dispatches input; the key's condition, run lists, transitions and assignments are the core's. False
 // when the model lists no such key. Presses before the next Present all go in, in order.
 // back: the key's back event (a cycle's previous preset), for a key the converter lists with back =.
 // One App input for a [Key] of the model (control.json "keys"): a press (down and up; a hold's down or up alone), the
 // previous preset of a cycle with back =, or a cycle's preset by index (the App's direct choice, as PC tools offer).
 enum class KeyInput {Press,Back,Select,HoldDown,HoldUp};
 migoto::KeySection* keyOf(const LogicSpec::Key& k){if(k.file>=spec.files.size())return nullptr;std::string full=k.section;
  const auto& ns=spec.files[k.file].ns;
  if(!ns.empty()){migoto::namespacedSection(k.section,ns,full);}
  full=migoto::lower(full);
  for(auto& key:engine.keys){if(migoto::lower(key.name)==full)return key.type==k.type?&key:nullptr;}
  return nullptr;}
 bool input(const LogicSpec::Key& k,KeyInput in,int index=-1){auto* key=keyOf(k);if(!key)return false;
  switch(in){
   case KeyInput::Back:if(!k.back||key->type!="cycle")return false;engine.keyBack(key->name);break;
   case KeyInput::Select:{
    if(key->type!="cycle"||index<0||size_t(index)>=key->presets.size())return false;
    const auto& first=key->presets.front();
    const auto sameTargets=[](const auto& a,const auto& b){
     return a.size()==b.size()&&std::equal(a.begin(),a.end(),b.begin(),[](const auto& x,const auto& y){return x.first==y.first;});
    };
    if(first.vars.empty()&&first.params.empty())return false;
    if(std::any_of(key->presets.begin(),key->presets.end(),[&](const auto& preset){
        return preset.conditional||preset.run||!sameTargets(first.vars,preset.vars)||!sameTargets(first.params,preset.params);
       }))return false;
    engine.keySelect(key->name,index);break;}
   case KeyInput::HoldDown:if(key->type!="hold")return false;engine.keyDown(key->name);break;
   case KeyInput::HoldUp:if(key->type!="hold")return false;engine.keyUp(key->name);break;
   case KeyInput::Press:if(key->type=="hold")return false;engine.keyDown(key->name);engine.keyUp(key->name);break;}
  stats.keys++;return true;}
 bool press(const LogicSpec::Key& k,bool back=false){return input(k,back?KeyInput::Back:KeyInput::Press);}
 // The state of each of the model's keys (spec order), for the App: see migoto::Engine::keyStates.
 std::vector<migoto::Engine::KeyState> keyStates(){std::vector<migoto::Engine::KeyState> out;auto all=engine.keyStates();
  for(auto& k:spec.keys){migoto::Engine::KeyState st;st.name=k.section;st.type=k.type;auto* key=keyOf(k);
   if(key){for(auto& x:all)if(x.name==key->name){st=x;st.name=k.section;break;}}out.push_back(st);}
  return out;}
 // Persist variables by full name, with their current values (what the runtime saves); changed(): one of them
 // changed since the last call.
 std::map<std::string,float> persistent()const{return engine.persistent();}
 size_t restoredCount()const{return restored.size();}
 bool persistChanged(){bool d=engine.persistDirty;engine.persistDirty=false;return d;}
 // Whether a variable the main INI names got its value from the saved persist values at start.
 bool restoredVar(const std::string& name){migoto::Var* v=engine.global(migoto::lower(name),spec.mainNs);if(v)for(auto& g:engine.globals)if(&g.second==v)return restored.count(g.first)>0;return false;}
 // Whether the main INI has this variable (a global).
 bool has(const std::string& name){return engine.global(migoto::lower(name),spec.mainNs)!=nullptr;}
 std::optional<float> value(const std::string& name){
  auto* var=engine.global(migoto::lower(name),spec.mainNs);
  return var?std::optional<float>(var->value):std::nullopt;
 }
 struct FrameScope {
  std::map<migoto::Var*,float> previous;
  ~FrameScope(){for(const auto& [var,value]:previous){var->value=value;}}
 };
 bool pinFrame(const Assignment& state,migoto::DrawUndo& undo,FrameScope& scope){
  undo.begin(engine);
  for(const auto& [name,value]:state){
   auto* var=engine.global(migoto::lower(name),spec.mainNs);
   if(!var)return false;
   if(var->value==float(value))continue;
   if(!scope.previous.try_emplace(var,var->value).second)return false;
   undo.vars.try_emplace(var,var->value);
   var->value=float(value);
  }
  return true;
 }
 // Draws again now (after set), without a Present; true when the matched choice changed.
 bool reselect(bool describeMiss=true){int before=matched;draws(describeMiss);if(matched!=before)stats.changes++;return matched!=before;}
 // The finite-state analysis of the loaded logic (it sets variables while it runs and puts them back).
 migoto::ImportScan scan(){return migoto::ImportScan(engine);}
 std::string miss;            // why the last miss matched nothing: per differing part, what the closest frame has and what is selected
 std::vector<std::string> unknown;   // [Resource] sections the core has that the converter did not list
 Stats stats;
 const migoto::Diagnostics& diagnostics()const{return engine.diag;}
 migoto::Engine& core(){return engine;}
 const migoto::Engine& core()const{return engine;}
 std::string summary()const{size_t lim=engine.diag.count(migoto::Diagnostic::Limitation),warn=engine.diag.count(migoto::Diagnostic::Warning);
  return "INI "+std::to_string(spec.files.size())+" 个，全局变量 "+std::to_string(engine.globals.size())+" 个，资源 "+std::to_string(spec.resources.size())+" 个，每帧绘制 "+std::to_string(passes.size())+" 次，预先转换的选项 "+std::to_string(spec.choices.size())+" 个；"
   +"警告 "+std::to_string(warn)+" 条，限制 "+std::to_string(lim)+" 条";}
private:
 const LogicSpec& spec;migoto::Engine engine;std::vector<migoto::Session::Pass> passes;
 std::map<std::string,Bindings> liveBindings;
 std::map<std::string,migoto::DrawResult> current;int matched=-1;bool clock=false;uint32_t last=0;std::set<std::string> restored;
 static bool emptyIndexed(const migoto::IssuedDraw& d){
  if(d.kind!="drawindexed"&&d.kind!="drawindexedinstanced")return false;
  if(!d.automatic&&!d.args.empty()&&d.args[0]==0)return true;
  const auto ib=d.bindings.find("ib");return ib!=d.bindings.end()&&ib->second.kind==migoto::Ref::Null;}
 // The packed material retains diffuse, lightmap and normal textures. Extra PC pixel slots whose resources have
 // no such role keep the existing Vulkan material effect; slots that may supply a packed role require a signature.
 bool capturedPixelBinding(const Bindings::value_type& binding,const Bindings& issued,const std::set<std::string>& slots)const{
  if(binding.second.kind!=migoto::Ref::Mod||binding.first.rfind("ps-t",0)!=0)return false;
  for(const auto& call:spec.materialCalls)for(const auto& [field,source]:call.second){
   if(source!=binding.first||!slots.count(field))continue;
   auto snapshot=issued.find(field);
   if(snapshot!=issued.end()&&snapshot->second==binding.second)return true;
  }
  return false;
 }
 bool unusedPixelBinding(const std::string& slot,const migoto::Ref& ref)const{
  if(slot.rfind("ps-t",0)!=0||slot.size()==4||slot.find_first_not_of("0123456789",4)!=slot.npos)return false;
  if(ref.kind==migoto::Ref::Null)return true;
  if(ref.kind!=migoto::Ref::Mod)return false;
  const auto resource=engine.resources.find(ref.resource);
  const auto id=spec.resources.find(ref.resource);
  if(resource==engine.resources.end()||id==spec.resources.end()||id->second.rfind("file:",0)!=0)return false;
  const auto file=resource->second.values.find("filename");
  if(file==resource->second.values.end())return false;
  auto hasRole=[](const std::string& name){
   return name.find("diffuse")!=name.npos||name.find("lightmap")!=name.npos||name.find("normal")!=name.npos;};
  const auto name=migoto::lower(file->second);
  return !hasRole(name.substr(name.find_last_of("/\\")+1))&&!hasRole(migoto::lower(resource->second.shortName));}
 static std::string number(float v){if(std::fabs(v)<1e15f&&v==float(int64_t(v)))return std::to_string(int64_t(v));char b[32];std::snprintf(b,sizeof b,"%.9g",double(v));return b;}
 // What the converter calls a ref: a [Resource] by its identity (file and layout; aliases of one file are one), a game
 // resource by its hash, "null", or "-" when nothing is bound.
 std::string identity(const migoto::Ref& r)const{switch(r.kind){case migoto::Ref::None:return "-";case migoto::Ref::Null:return "null";
   case migoto::Ref::Attachment:case migoto::Ref::Buffer:return migoto::describe(engine,r);
   case migoto::Ref::Game:{char b[16];std::snprintf(b,sizeof b,"game:%08x",r.hash);return b;}
   case migoto::Ref::Mod:{auto it=spec.resources.find(r.resource);return it==spec.resources.end()?"unknown:"+r.resource:it->second;}}
  return "?";}
 void draws(bool describeMiss=true){
  for(auto& p:passes)current[p.name]=engine.draw(p.draw);
  // The frame shown now stays while it still matches (identical frames are common); else the first that matches.
  std::map<std::string,std::string> now;for(auto& d:spec.parts)now[d.first]=signature(d.first);
  auto fits=[&](size_t f){for(auto& d:spec.choices[f])if(now[d.first]!=d.second)return false;return true;};
  if(matched>=0&&fits(size_t(matched)))return;
  for(size_t f=0;f<spec.choices.size();f++)if(fits(f)){matched=int(f);return;}
  // No frame has this selection: name the closest frame (most parts equal) and each part that differs.
  stats.misses++;
  if(!describeMiss)return;
  size_t best=0,bestSame=0;for(size_t f=0;f<spec.choices.size();f++){size_t same=0;for(auto& d:spec.choices[f])same+=now[d.first]==d.second;if(same>bestSame||f==0){best=f;bestSame=same;}}
  miss="最接近的预先转换帧为第 "+std::to_string(best)+" 帧（"+std::to_string(now.size())+" 个部件中 "+std::to_string(bestSame)+" 个相同）";
  if(!spec.choices.empty())for(auto& d:spec.choices[best])if(now[d.first]!=d.second){auto shorten=[](const std::string& t){return t.size()>400?t.substr(0,400)+"...":t;};miss+="；"+d.first+"：预先转换的为 "+shorten(d.second)+"，当前选中 "+shorten(now[d.first]);}}
};

}  // namespace ms
