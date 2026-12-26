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
#include <array>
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
  bool probePoint=false;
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
                  std::map<size_t,std::array<std::string,3>> slotMaterials{};
                  std::array<unsigned,3> slotDestinations{~0u,~0u,~0u};
                  std::vector<size_t> packedSignatureEnds{};bool baseSkin=false,missingMaterial=false,reflectedMaterial=false;migoto::Ref deformed{};};
 using Bindings=std::map<std::string,migoto::Ref>;
 struct RelatedDraw {Bindings original;Bindings selected;std::vector<std::string> unsupported{};};
 struct Stats {uint64_t presents=0,gaps=0,misses=0,changes=0,keys=0,stepUs=0,maxStepUs=0;};
 // Refuses logic data it cannot match by (spec.unsupported); the runtime then keeps FrameLoop and logs why.
 // persisted: the persist variables saved for this model, by full name (persistent()); others are ignored, as upstream
 // ignores d3dx_user.ini lines for variables that are not persist.
 explicit LogicDriver(const LogicSpec& s,const std::map<std::string,float>& persisted={},Source source=Source::Replay,
                      const std::vector<migoto::IniFile>& libraries={},std::shared_ptr<migoto::Engine> publicScope={},
                      std::shared_ptr<migoto::Engine> sharedEngine={},bool initialized=false):
  spec(s),state(sharedEngine?std::move(sharedEngine):std::make_shared<migoto::Engine>()),engine(*state){
  if(!spec.unsupported.empty())throw std::runtime_error(spec.unsupported);
  if(!initialized){
   std::vector<migoto::IniFile> files;
   for(auto& f:spec.files){files.push_back({f.ns,f.text});}
   if(source==Source::Replay){migoto::texFx::addComponentGeometry(files);}
   files.insert(files.end(),libraries.begin(),libraries.end());
   engine.linkPublic(std::move(publicScope));
   engine.materialCalls.insert(spec.materialCalls.begin(),spec.materialCalls.end());
   // Replay must see the same nested CustomShader draw lists that
   // drawsJson used to construct the packed signatures at import.
   using Mode=migoto::Engine::LoadMode;
   const auto mode=source==Source::VulkanModel?Mode::Vulkan:
                   source==Source::Replay?Mode::ModelGeometry:Mode::Legacy;
   engine.load(files,mode);engine.start(persisted);
  }else{
   require(source==Source::VulkanModel,"共享 INI 只支持实时模型");
   // A compiled run command cannot be relinked by adding entries after load.
   for(const auto& [name,fields]:spec.materialCalls){
    const auto declared=engine.materialCalls.find(name);
    require(declared!=engine.materialCalls.end()&&declared->second==fields,"共享 INI 尚未登记材质入口："+name);
   }
  }
  if(source==Source::VulkanModel)indexSkinEffects();
  // Only the slot names are fixed. The live INI still selects resources,
  // runs post commands and resolves material overrides on every draw.
  for(const auto& [part,fields]:spec.parts){
   auto& slots=partSlots[part];
   for(const auto& field:fields)if(field.pass==part)slots.insert(field.slot);
  }
  for(auto& p:persisted){auto g=engine.globals.find(p.first);if(g!=engine.globals.end()&&(g->second.flags&migoto::VarPersist))restored.insert(p.first);}
  for(auto& r:engine.resources)if(!spec.resources.count(r.first)&&!engine.materialResources.count(r.first))unknown.push_back(r.second.name);
  if(source==Source::Replay){
   // Keep equal choices in authored order. Vulkan uses its own per-pass index.
   if(spec.choices.size()>256){
    for(size_t i=0;i<spec.choices.size();++i)choiceOrder.push_back(i);
    std::stable_sort(choiceOrder.begin(),choiceOrder.end(),[&](size_t a,size_t b){return spec.choices[a]<spec.choices[b];});
   }
   for(auto& p:spec.passes){migoto::Session::Pass x;x.name=p.name;for(auto& b:p.bindings)x.draw.bindings[b.first]=migoto::Ref::game(b.second);x.draw.checks=p.checks;x.draw.call=p.call;passes.push_back(std::move(x));}
   draws();
  }}
 void present(double seconds,bool preHandled=false){engine.frame(seconds,preHandled);stats.presents++;}
 void releasePublicReferences(){engine.releasePublicReferences();}
 // A related pass (for example skinning) can supply resource bindings for the indexed draw.
 RelatedDraw observe(migoto::DrawInfo d,migoto::DrawUndo* undo=nullptr){
  d.packedSkinInputs=true;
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
 std::string deformationSource(const std::string& pass)const{
  if(skinPolicy.omit.empty()&&skinPolicy.probeTargets.empty())return {};
  const auto row=current.find(pass);
  if(row==current.end())return {};
  const auto position=row->second.bindings.find("vb0");
  if(position==row->second.bindings.end())return {};
  if(const auto* seed=positionSeed(position->second))return *seed;
  return position->second.kind==migoto::Ref::Mod?identity(position->second):std::string{};
 }
 LiveDraw drawLive(const std::string& part,const migoto::DrawInfo& d,migoto::DrawUndo* undo=nullptr,bool emptySegmentOnly=false){
  migoto::DrawUndo local;
  const bool base=d.live&&d.packedMaterials&&(d.deformSkin||!d.bindings.count("vb0"))&&(!skinPolicy.omit.empty()||!skinPolicy.optionalFilters.empty()||!skinPolicy.probeTargets.empty());
  auto result=engine.draw(d,undo?undo:&local,base?&skinPolicy:nullptr);
  if(result.unsupported){
   LiveDraw fallback;
   fallback.unsupported=std::move(result.unsupportedCommands);
   return fallback;
  }
  if(emptySegmentOnly){
   // A sibling slot proves identity only. A skip with no issued draws
   // suppresses the caller even if the INI bound a non-null IB first.
   if(!result.skip||!result.shaderCalls.empty()||!result.customShaders.empty()||
      !result.clears.empty()||!result.copies.empty()||!result.outputs.empty()||!result.texFxRequests.empty())return {};
   for(const auto& issued:result.draws){
    if(issued.fromCaller||!issued.shaderStack.empty()||!emptyIndexed(issued))return {};
   }
  }
  auto effectSlot=[&](const std::string& slot){return (d.shaderRegex&&(slot=="ps-t69"||slot=="ps-t70"))||
    (d.offsetRegex&&(slot=="vs-cb12"||slot=="vs-cb13"));};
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
  const auto& slots=partSlots.at(part);
  const auto packedBindings=[&](const migoto::IssuedDraw& draw,auto&& defer){
   for(const auto& binding:draw.bindings){
    const bool packed=slots.count(binding.first);
    if(packed&&binding.first.rfind("mat-",0)==0)continue;
    const auto original=d.bindings.find(binding.first);
    if(original!=d.bindings.end()&&binding.second==original->second)continue;
    if(effectSlot(binding.first)||computeSlot(binding.first))continue;
    if(result.skip&&!packed&&capturedPixelBinding(binding,draw.bindings,slots))continue;
    if(!packed&&defer(binding.first))continue;
    if(result.skip&&!packed&&unusedPixelBinding(binding.first,binding.second))continue;
    // Explicit PS unbinds are part of the packed identity ("null" vs
    // inherited "-"). Only a row with that exact snapshot may be selected.
    if(result.skip&&packed&&binding.second.kind==migoto::Ref::Null&&
       migoto::startsWith(binding.first,"ps-t")&&migoto::slotName(binding.first))continue;
    if(!packed||binding.second.kind!=migoto::Ref::Mod)return false;
   }
   return true;
  };
  LiveDraw plan;plan.original=!result.skip;plan.shaderCalls=std::move(result.shaderCalls);
  plan.instances.reserve(result.draws.size());
  if(d.shaderRegex||d.offsetRegex)plan.effects.reserve(result.draws.size());
  std::vector<size_t> precedingDraws;
  if(!result.clears.empty()||!result.copies.empty()||!result.outputs.empty()||!result.texFxRequests.empty()){
   precedingDraws.resize(result.draws.size()+1);
  }
  // Only a complete copy of this pose, modified by a dispatch in this
  // command buffer, may become the packed VB. Never accept a stale scratch
  // allocation left over from a different instance or a gated-off draw.
  using Storage=std::pair<uint64_t,uint64_t>;
  const auto storage=[](const migoto::Ref& r)->Storage{return {r.buffer.handle,r.buffer.generation};};
  std::map<Storage,bool> lineage;
  size_t copy=0;
  if(d.deformSkin){
   if(!d.bindings.count("vb0")||!result.skip||!result.texFxRequests.empty())return {};
   lineage.emplace(storage(d.bindings.at("vb0")),false);
   if(d.priorDeformation){
    const auto& prior=d.priorDeformation;
    lineage.emplace(Storage{prior.handle,prior.generation},true);
   }
  }
  for(size_t i=0;i<result.draws.size();i++){
   auto& draw=result.draws[i];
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
       (!migoto::startsWith(slot,"ps-")&&!migoto::startsWith(slot,"vs-")&&!(draw.probePoint&&migoto::startsWith(slot,"gs-"))))return false;
    deferred.push_back(slot);
    return true;
   };
   const bool procedural=draw.scopedNonIndexed()||draw.autoVertices();
   if(d.deformSkin){
    while(copy<result.copies.size()&&result.copies[copy].beforeDraw<=i){
     const auto& op=result.copies[copy++];
     if(!op.destination.buffer||op.afterCaller)continue;
     const auto src=lineage.find(storage(op.source));
     if(src==lineage.end())lineage.erase(storage(op.destination));
     else lineage.insert_or_assign(storage(op.destination),src->second);
    }
    if(dispatch){
     for(const auto& [slot,ref]:draw.bindings)if(migoto::startsWith(slot,"cs-u")&&ref.buffer){
      const auto it=lineage.find(storage(ref));
      if(it!=lineage.end()){
       if(storage(ref)==storage(d.bindings.at("vb0")))return {};
       it->second=true;
      }
     }
    }else if(!procedural&&!draw.fromCaller){
     const auto vb=draw.bindings.find("vb0");
     if(vb==draw.bindings.end())return {};
     const auto& ref=vb->second;
     if(ref!=d.bindings.at("vb0")){
      const auto written=lineage.find(storage(ref));
      if(written==lineage.end()||!written->second||!ref.managed()||!ref.liveOwner()||
         ref.buffer.offset||ref.buffer.stride!=40||ref.buffer.size!=d.bindings.at("vb0").buffer.size||
         (plan.packed&&plan.deformed!=ref))return {};
      plan.deformed=ref;
      vb->second=d.bindings.at("vb0");
     }else if(plan.deformed.buffer)return {};
    }
   }
   if(dispatch){
    plan.dispatches.emplace(plan.total,draw);
    instance.count=0;
   }else if(draw.probePoint){
    auto args=draw.explicitArguments();
    if(!d.deformSkin||!customResources||!args||!args->indexed||args->count!=1||args->instances!=1||
       args->firstInstance||args->baseVertex||!draw.viewport||ib==draw.bindings.end()||ib->second.kind!=migoto::Ref::Mod||
       draw.bindings.find("vb0")==draw.bindings.end()||draw.bindings.at("vb0")!=d.bindings.at("vb0"))return {};
    for(const auto& [slot,ref]:draw.bindings)if(migoto::startsWith(slot,"gs-t")&&ref.kind!=migoto::Ref::Null){
     if(ref!=ib->second||!defer(slot))return {};
    }
    // Resolve the immutable local IB at planning time, without reading back the GPU.
    args->indexed=false;instance.procedural=args;instance.probePoint=true;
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
   if(customResources||draw.autoVertices()||draw.viewport){
    migoto::IssuedDraw snapshot;
    snapshot.bindings=draw.bindings;snapshot.outputs=draw.outputs;snapshot.shaderParams=draw.shaderParams;
    snapshot.viewport=draw.viewport;snapshot.automatic=draw.automatic;snapshot.kind=draw.kind;snapshot.where=draw.where;
    plan.shaderResources.emplace(plan.total,ShaderDraw{std::move(snapshot),std::move(deferred)});
   }
   // Extract only the final packed draw's file bindings, after all INI reads,
   // shader snapshots and post actions. Keep the geometry key independent of
   // which texture filter fired. Unknown references must not match a bare row.
   if(!spec.slotMaterials.empty()&&!dispatch&&!draw.fromCaller&&!procedural&&!draw.probePoint){
    for(unsigned channel=0;channel<3;channel++){
     const auto it=draw.bindings.find("ps-t"+std::to_string(channel));
     if(it==draw.bindings.end()||it->second.kind!=migoto::Ref::Mod)continue;
     const auto name=spec.slotMaterials.find(identity(it->second));
     if(name==spec.slotMaterials.end()||customResources)return {};
     plan.slotMaterials[plan.packed-1][channel]=name->second;
     draw.bindings.erase(it);
    }
   }
   plan.instances.push_back(instance);
   if(i<result.preDraws){plan.pre++;}
   plan.total++;
   if(!plan.shaderCalls.empty()){plan.shaderStacks.push_back(draw.shaderStack);}
   if(d.shaderRegex||d.offsetRegex){plan.effects.push_back(draw.shaderRegex);}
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
  if(plan.deformed.buffer){
   // No late clear/copy may invalidate the version approved for another pass.
   for(const auto& op:plan.copies)if(storage(op.destination)==storage(plan.deformed)&&
      (op.afterCaller||op.beforeDraw>=plan.total))return {};
   for(const auto& clear:plan.clears)if(storage(clear.buffer)==storage(plan.deformed))return {};
  }
  if(spec.bindBySlot&&!plan.slotMaterials.empty()){
   // A hash hit uses the real descriptor. The symmetric fallback already
   // associates each virtual slot with a reflected semantic channel.
   if(result.reflectedMaterial)plan.slotDestinations={0,1,2};
   else plan.slotDestinations=d.sampledRoles;
  }
  plan.missingMaterial=result.missingMaterial;
  plan.reflectedMaterial=result.reflectedMaterial;
  if(result.baseSkin||result.missingMaterial){
   if(!plan.packed||!result.skip||emptySegmentOnly)return {};
   plan.baseSkin=result.baseSkin;
  }
  plan.unsupported=std::move(result.omittedComposites);
  plan.callerEffect=std::move(result.shaderRegex);
  plan.packedSignatureEnds.reserve(plan.packed);
  plan.signature=signature(part,&result,&d.bindings,plan.packed?&plan.packedSignatureEnds:nullptr,
                           d.live&&d.packedMaterials?&plan.baseSkin:nullptr);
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
                       std::vector<size_t>* packedEnds=nullptr,bool* base=nullptr)const{
  const auto it=spec.parts.find(part);
  if(it==spec.parts.end())return "?";
  if(!live){
   const auto own=current.find(part);
   if(own==current.end())return "?";
   live=&own->second;original=nullptr;
  }
  // Append in execution order without allocating a second list of draws.
  std::string out;
  for(const auto& draw:live->draws){
   if(draw.probePoint||draw.fromCaller||draw.scopedNonIndexed()||draw.autoVertices()||
      draw.kind=="dispatch"||emptyIndexed(draw))continue;
   if(out.empty()&&!live->skip)out="original|";
   appendPackedDraw(out,part,it->second,draw,original,base);
   if(packedEnds)packedEnds->push_back(out.size());
  }
  if(out.empty())return live->skip?"hidden":"original";
  return out;}
private:
 // Keep the compute output alive for other consumers. Only packed position
 // lookup can fall back to its immutable seed, subject to exact row matching.
 const std::string* positionSeed(const migoto::Ref& input)const{
  if(input.kind!=migoto::Ref::Buffer||!input.fileSeed||!input.liveOwner()||!input.managed()||
     !input.buffer||input.buffer.stride!=40||input.buffer.offset||!input.buffer.size||input.buffer.size%40)return nullptr;
  auto key=spec.resources.find(*input.fileSeed);
  return key!=spec.resources.end()&&migoto::startsWith(key->second,"file:")?&key->second:nullptr;
 }
 void appendPackedDraw(std::string& out,const std::string& part,const std::vector<LogicSpec::Field>& fields,
                       const migoto::IssuedDraw& d,const Bindings* original,bool* base=nullptr)const{
   const bool instanced=d.kind=="drawindexedinstanced";
   const bool indexed=instanced||d.kind=="drawindexed";
   if(indexed)out+="kind=drawindexed;";
   else{out+="kind=";out+=d.kind;out+=';';}
   if(indexed&&d.automatic)out+="count=auto;start=0;base=0;";
   else if(indexed&&d.args.size()==(instanced?5u:3u)){
    out+="count=";out+=number(d.args[0]);out+=";start=";out+=number(d.args[instanced?2:1]);
    out+=";base=";out+=number(d.args[instanced?3:2]);out+=';';
   }else{
    out+="args=";
    for(size_t i=0;i<d.args.size();i++){if(i)out+=',';out+=number(d.args[i]);}
    if(d.automatic)out+=";auto";
    out+=';';
   }
   // Read the issued snapshot in place. Ref can own GPU leases and long
   // resource names, neither of which needs copying to build a lookup key.
   for(const auto& f:fields){
    out+=f.name;out+='=';
    const auto* bindings=&d.bindings;
    const bool local=f.pass==part;
    if(!local){
     const auto other=current.find(f.pass);
     if(other==current.end()){out+="-;";continue;}
     bindings=other->second.draws.empty()?&other->second.bindings:&other->second.draws.front().bindings;
    }
    const auto at=bindings->find(f.slot);
    if(at==bindings->end()){out+="-;";continue;}
    const auto& ref=at->second;
    if(original&&ref.kind==migoto::Ref::Game){
     const auto* initial=original;
     if(!local){
      const auto prior=liveBindings.find(f.pass);
      initial=prior==liveBindings.end()?nullptr:&prior->second;
     }
     if(initial){
      const auto slot=initial->find(f.slot);
      if(slot!=initial->end()&&slot->second==ref){out+="-;";continue;}
     }
    }
    const auto* seed=base&&f.name=="position"&&!local?positionSeed(ref):nullptr;
    if(seed){*base=true;out+=*seed;}
    else appendIdentity(out,ref);
    out+=';';
   }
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
 using KeyInput=migoto::Engine::KeyInput;
 migoto::KeySection* keyOf(const LogicSpec::Key& k){if(k.file>=spec.files.size())return nullptr;std::string full=k.section;
  const auto& ns=spec.files[k.file].ns;
  if(!ns.empty()){migoto::namespacedSection(k.section,ns,full);}
  full=migoto::lower(full);
  for(auto& key:engine.keys){if(migoto::lower(key.name)==full)return key.type==k.type?&key:nullptr;}
  return nullptr;}
 bool input(const LogicSpec::Key& k,KeyInput in,int index=-1,uint64_t seq=0){
  const auto* key=keyOf(k);
  if(!key||(in==KeyInput::Back&&!k.back)||!engine.appKey(*key,in,index,seq))return false;
  stats.keys++;return true;
 }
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
 bool uniqueCore()const{return state.use_count()==1;}
 migoto::Engine& core(){return engine;}
 const migoto::Engine& core()const{return engine;}
 std::string summary()const{size_t lim=engine.diag.count(migoto::Diagnostic::Limitation),warn=engine.diag.count(migoto::Diagnostic::Warning);
  return "INI "+std::to_string(spec.files.size())+" 个，全局变量 "+std::to_string(engine.globals.size())+" 个，资源 "+std::to_string(spec.resources.size())+" 个，每帧绘制 "+std::to_string(passes.size())+" 次，预先转换的选项 "+std::to_string(spec.choices.size())+" 个；"
   +"警告 "+std::to_string(warn)+" 条，限制 "+std::to_string(lim)+" 条";}
private:
 // A packed skin has no readable PC vb0 at draw time. Prove the reversible
 // copy chain before offering the *undeformed* mesh as a fallback. A compute
 // output with no copy from this input is never an alias for the input.
 struct SkinCompute {
  std::set<std::string> reads,writes;
  std::string output;
 };
 static std::optional<SkinCompute> skinCompute(const migoto::ListSection& shader){
  using namespace migoto;
  SkinCompute effect;
  std::string scratch,uav;
  bool input=false,dispatch=false,returned=false;
  for(const auto* list:{&shader.pre,&shader.post}){
   if(!list->unavailable.empty())return {};
   for(const auto& cmd:list->commands){
    if(cmd->kind()==Kind::Assign){
     const auto& a=static_cast<const Assign&>(*cmd);
     if(!a.param&&(!a.var||(a.var->flags&VarGlobal)))return {};
    }else if(cmd->kind()==Kind::Draw){
     if(dispatch||static_cast<const DrawCmd&>(*cmd).type!="dispatch")return {};
     dispatch=true;
    }else if(cmd->kind()==Kind::Bind){
     const auto& b=static_cast<const Bind&>(*cmd);
     if(b.dstPool||b.srcPool||b.all)return {};
     if(startsWith(b.dst,"cs-")){
      if(b.src=="null")continue;
      if(dispatch)return {};
      if(startsWith(b.dst,"cs-u")){
       if(!startsWith(b.src,"resource"))return {};
       if(b.plainCopy()&&!scratch.empty()&&b.src==scratch)uav=b.dst;
       else if(!b.copies())effect.writes.insert(b.src);
       else return {};
      }else if(b.src=="vb0"&&b.plainCopy()&&startsWith(b.dst,"cs-t"))input=true;
      else if(startsWith(b.src,"resource"))effect.reads.insert(b.src);
      else if(!startsWith(b.src,"vs-cb")||b.copies())return {};
     }else if(b.dstResource&&b.plainCopy()){
      if(!dispatch&&scratch.empty()&&b.src=="vb0")scratch=b.dst;
      else if(dispatch&&!uav.empty()&&b.dst==scratch&&b.src==uav)returned=true;
      else return {};
     }else if(!(dispatch&&b.dst=="vb0"&&b.src=="null"))return {};
    }else return {};
   }
  }
  if(!dispatch||!input)return {};
  if(returned&&effect.writes.empty())effect.output=scratch;
  else if(!scratch.empty()||effect.writes.empty())return {};
  return effect;
 }
 // An unobserved descriptor must not cancel a known indexed draw if its
 // filter is used exclusively for positive, single-slot material overrides.
 // Never substitute zero in an arbitrary INI expression or visibility test.
 // A filter arm may select one of several files under another INI
 // condition. Keep the condition in the symmetry proof, but leave its
 // evaluation to the real command list. Every leaf must write this slot.
 using MaterialTree=std::vector<std::pair<std::string,std::string>>;
 static bool materialWrites(const migoto::CommandList& list,const migoto::Assign& local,
                             MaterialTree& out,unsigned depth=0){
  using namespace migoto;
  if(depth>16||!list.unavailable.empty()||list.commands.size()!=1)return false;
  const auto& command=list.commands.front();
  if(command->kind()==Kind::Bind){
   const auto& bind=static_cast<const Bind&>(*command);
   if(bind.dst!=local.value.root->slot||bind.copies()||!startsWith(bind.src,"resource"))return false;
   out.emplace_back("",bind.src);
   return true;
  }
  if(command->kind()!=Kind::If)return false;
  const auto& nested=static_cast<const If&>(*command);
  const auto pure=[&](auto&& self,const Node* node)->bool{
   if(!node)return false;
   if(node->kind==Node::Value)return true;
   if(node->kind==Node::Variable)return node->var&&(node->var->flags&VarGlobal);
   if(node->kind==Node::Unary)return node->op!=Op::Random&&self(self,node->rhs.get());
   return node->kind==Node::Binary&&self(self,node->lhs.get())&&self(self,node->rhs.get());
  };
  if(!pure(pure,nested.cond.root.get())||nested.cond.text.empty())return false;
  out.emplace_back(nested.cond.text,"");
  return materialWrites(nested.truePre,local,out,depth+1)&&materialWrites(nested.falsePre,local,out,depth+1);
 }
 static bool materialGuard(const migoto::If& branch,const migoto::Assign& local,MaterialTree& tree){
  using namespace migoto;
  const auto* test=branch.cond.root.get();
  if(!test||test->kind!=Node::Binary||test->op!=Op::Eq||!test->lhs||!test->rhs||
     test->lhs->kind!=Node::Variable||test->lhs->var!=local.var||
     test->rhs->kind!=Node::Value||!(test->rhs->value>0)||branch.falsePre.commands.size()>1||
     !materialWrites(branch.truePre,local,tree))return false;
  if(branch.falsePre.commands.empty())return true;
  const auto& next=branch.falsePre.commands.front();
  MaterialTree other;
  return next->kind()==Kind::If&&materialGuard(static_cast<const If&>(*next),local,other);
 }
 void indexMaterialLocals(const std::vector<const migoto::Command*>& commands,const std::set<float>& tags){
  using namespace migoto;
  if(!spec.sampledSlots)return;
  // Some authors repeat the same tag -> resource table for every possible
  // PS slot. Only these permutation-independent tables can use reflection
  // when the mobile texture has no matching PC hash.
  using Table=std::vector<std::pair<float,std::string>>;
  std::array<Table,3> tables;
  std::array<const Command*,3> locals{};
  std::map<unsigned,float> selectors;
  bool symmetric=!tags.empty()&&!spec.slotRoles.empty();
  for(const auto* cmd:commands){
   if(cmd->kind()!=Kind::Assign)continue;
   const auto& local=static_cast<const Assign&>(*cmd);
   if(!local.var||(local.var->flags&VarGlobal)||!local.value.root||local.value.root->kind!=Node::Slot)continue;
   const auto& slot=local.value.root->slot;
   if(slot.size()!=5||!startsWith(slot,"ps-t")||slot[4]<'0'||slot[4]>'2'||!(spec.sampledSlots&(1u<<(slot[4]-'0'))))continue;
   bool safe=true,used=false;
   for(const auto* use:commands){
    if(use==cmd||lower(use->line).find(local.var->name)==std::string::npos)continue;
    MaterialTree tree;
    if(use->kind()!=Kind::If||!materialGuard(static_cast<const If&>(*use),local,tree)){safe=false;break;}
    if(symmetric){
     const auto& guard=static_cast<const If&>(*use);
     const float tag=guard.cond.root->rhs->value;
     for(const auto& [condition,src]:tree){
      if(src.empty()){
       tables[slot[4]-'0'].emplace_back(tag,"if:"+condition);
       continue;
      }
      const auto file=spec.resources.find(src);
      if(file==spec.resources.end()||!tags.count(tag)){symmetric=false;break;}
      const auto role=spec.slotRoles.find(file->second);
      if(role==spec.slotRoles.end()){symmetric=false;break;}
      const auto [at,added]=selectors.emplace(role->second,tag);
      if(!added&&at->second!=tag){symmetric=false;break;}
      tables[slot[4]-'0'].emplace_back(tag,file->second);
     }
    }
    used=true;
   }
   if(safe&&used){
    skinPolicy.optionalFilters.insert(cmd);
    auto& entry=locals[slot[4]-'0'];
    if(entry)symmetric=false;
    entry=cmd;
   }else symmetric=false;
  }
  if(!symmetric||selectors.size()<2)return;
  const Table* first=nullptr;
  std::set<float> unique;
  for(const auto& [role,tag]:selectors){
   if(role>=locals.size()||!locals[role]||!unique.insert(tag).second)return;
   if(first&&*first!=tables[role])return;
   first=&tables[role];
  }
  if(size_t(std::count_if(locals.begin(),locals.end(),[](auto p){return p!=nullptr;}))!=selectors.size())return;
  for(const auto& [role,tag]:selectors)skinPolicy.materialSelectors.emplace(locals[role],std::make_pair(role,tag));
 }
 // Some effects first bake a private image with a GS, then read it
 // in a simulation. A PS without that GS cannot produce the same data.
 // Identify this dependency once, and decline the entire auxiliary branch
 // before publishing a depth ref, advancing its flags or running Compute.
 void indexAuxiliaryProbe(const migoto::If& branch){
  using namespace migoto;
  const auto& list=branch.truePre;
  if(!list.unavailable.empty()||!branch.truePost.commands.empty()||!branch.falsePre.commands.empty()||
     !branch.falsePost.commands.empty())return;
  const ListSection *producer=nullptr,*consumer=nullptr;
  for(const auto& c:list.commands){
   if(c->kind()==Kind::Assign){
    const auto& a=static_cast<const Assign&>(*c);
    if(a.param||!a.var||(a.var->flags&VarPersist))return;
   }else if(c->kind()==Kind::Bind){
    const auto& b=static_cast<const Bind&>(*c);
    if(!b.dstResource||b.src!="od"||b.copies()||b.dstPool||b.srcPool||!engine.resources.count(b.dst))return;
   }else if(c->kind()==Kind::CustomShader){
    const auto* shader=static_cast<const CustomShaderRun&>(*c).target;
    if(!shader||shader->limit.maximum||consumer)return;
    (producer?consumer:producer)=shader;
   }else return;
  }
  if(!consumer)return;
  auto sim=skinCompute(*consumer);
  if(!sim||sim->writes.empty())return;
  for(const auto& name:sim->writes){
   const auto r=engine.resources.find(name);
   if(r==engine.resources.end()||!r->second.buffer||r->second.values.count("filename")||r->second.values.count("data"))return;
  }
  std::string image;
  bool sampled=false;
  const auto local=[](const Command& c){
   if(c.kind()!=Kind::Assign)return false;
   const auto& a=static_cast<const Assign&>(c);
   return a.param||(a.var&&!(a.var->flags&VarGlobal));
  };
  for(const auto* stage:{&producer->pre,&producer->post}){
   if(!stage->unavailable.empty())return;
   for(const auto& cmd:stage->commands){
    if(local(*cmd))continue;
    if(stage->post)return;
    if(cmd->kind()==Kind::Unbind)continue;
    if(cmd->kind()==Kind::Clear&&image.empty()){
     image=static_cast<const ClearAttachment&>(*cmd).target;
     const auto def=engine.resources.find(image);
     if(def==engine.resources.end()||!sim->reads.count(image))return;
     const auto& values=def->second.values;
     if(values.count("filename")||values.count("data")||!values.count("type")||
        lower(trim(values.at("type")))!="texture2d"||!values.count("width")||!values.count("height"))return;
     continue;
    }
    if(image.empty()||cmd->kind()!=Kind::CustomShader)return;
    const auto* probe=static_cast<const CustomShaderRun&>(*cmd).target;
    if(!probe||probe->limit.maximum)return;
    const auto* ini=engine.ini.find(probe->name);
    if(!ini||std::none_of(ini->lines.begin(),ini->lines.end(),[](const auto& line){
     return lower(line.key)=="gs"&&!line.val.empty()&&lower(trim(line.val))!="null";
    }))return;
    bool bound=false,drawn=false;
    for(const auto* pass:{&probe->pre,&probe->post}){
     if(!pass->unavailable.empty())return;
     for(const auto& op:pass->commands){
      if(local(*op))continue;
      if(op->kind()==Kind::Bind){
       const auto& b=static_cast<const Bind&>(*op);
       if(b.copies()||b.dstPool||b.srcPool||b.dstResource)return;
       if(!pass->post&&b.dst=="o0"&&b.src==image)bound=true;
       else if(!startsWith(b.dst,"gs-t"))return;
      }else if(!pass->post&&bound&&op->kind()==Kind::Draw&&static_cast<const DrawCmd&>(*op).type=="drawindexed")drawn=true;
      else return;
     }
    }
    if(!drawn)return;
    sampled=true;
   }
  }
  if(sampled)skinPolicy.probeTargets.emplace(&list,image);

 }
 void indexSkinEffects(){
  using namespace migoto;
  std::set<float> tags;
  if(!spec.slotRoles.empty())for(const auto& entry:engine.overrides){
   for(const auto& rule:entry.second){
    if(rule.filterIndex>0&&rule.filterIndex!=FLT_MAX&&!rule.drawMatch&&rule.match.empty()&&
       rule.vulkanMatch.empty()&&rule.list&&rule.list->pre.commands.empty()&&rule.list->post.commands.empty()){
     tags.insert(rule.filterIndex);
    }
   }
  }
  for(const auto& entry:engine.lists){
   if(!startsWith(entry.first,"textureoverride")&&!startsWith(entry.first,"commandlist"))continue;
   const auto& section=*entry.second;
   std::vector<const Command*> commands;
   const auto visit=[&](const auto& self,const CommandList& list)->void{
    for(const auto& c:list.commands){
     commands.push_back(c.get());
     if(c->kind()==Kind::If){
      const auto& branch=static_cast<const If&>(*c);
      indexAuxiliaryProbe(branch);
      self(self,branch.truePre);self(self,branch.falsePre);
     }
    }
   };
   visit(visit,section.pre);
   indexMaterialLocals(commands,tags);
   std::map<const Command*,SkinCompute> effects;
   std::map<std::string,std::vector<const Command*>> rebind;
   for(const auto* cmd:commands){
    if(cmd->kind()==Kind::CustomShader){
     const auto* shader=static_cast<const CustomShaderRun*>(cmd)->target;
     if(shader)if(auto effect=skinCompute(*shader))effects.emplace(cmd,std::move(*effect));
    }else if(cmd->kind()==Kind::Bind){
     const auto& b=static_cast<const Bind&>(*cmd);
     if(b.dst=="vb0"&&!b.copies()&&startsWith(b.src,"resource"))rebind[b.src].push_back(cmd);
    }
   }
   for(const auto& [cmd,deform]:effects){
    auto uses=rebind.find(deform.output);
    if(uses==rebind.end())continue;
    const auto resource=engine.resources.find(deform.output);
    if(resource==engine.resources.end()||resource->second.values.count("filename")||resource->second.values.count("data"))continue;
    skinPolicy.omit.insert(cmd);
    skinPolicy.omit.insert(uses->second.begin(),uses->second.end());
    for(const auto& [step,dependency]:effects){
     if(!dependency.writes.empty()&&std::all_of(dependency.writes.begin(),dependency.writes.end(),
       [&reads=deform.reads](const auto& name){return reads.count(name);}))skinPolicy.omit.insert(step);
    }
   }
  }
 }
 migoto::PackedDrawPolicy skinPolicy;
 const LogicSpec& spec;std::shared_ptr<migoto::Engine> state;migoto::Engine& engine;std::vector<migoto::Session::Pass> passes;
 std::map<std::string,std::set<std::string>> partSlots;
 std::map<std::string,Bindings> liveBindings;
 std::vector<size_t> choiceOrder;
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
 void appendIdentity(std::string& out,const migoto::Ref& r)const{
  switch(r.kind){
   case migoto::Ref::None:out+='-';return;
   case migoto::Ref::Null:out+="null";return;
   case migoto::Ref::Attachment:case migoto::Ref::Buffer:out+=migoto::describe(engine,r);return;
   case migoto::Ref::Game:{char b[16];std::snprintf(b,sizeof b,"game:%08x",r.hash);out+=b;return;}
   case migoto::Ref::Mod:{
    const auto it=spec.resources.find(r.resource);
    if(it==spec.resources.end()){out+="unknown:";out+=r.resource;}
    else out+=it->second;
    return;
   }
  }
  out+='?';
 }
 std::string identity(const migoto::Ref& r)const{
  std::string out;appendIdentity(out,r);return out;
 }
 void draws(bool describeMiss=true){
  for(auto& p:passes)current[p.name]=engine.draw(p.draw);
  // The frame shown now stays while it still matches (identical frames are common); else the first that matches.
  std::map<std::string,std::string> now;for(auto& d:spec.parts)now[d.first]=signature(d.first);
  auto fits=[&](size_t f){for(auto& d:spec.choices[f])if(now[d.first]!=d.second)return false;return true;};
  if(matched>=0&&fits(size_t(matched)))return;
  if(!choiceOrder.empty()){
   auto at=std::lower_bound(choiceOrder.begin(),choiceOrder.end(),now,[&](size_t i,const auto& value){return spec.choices[i]<value;});
   if(at!=choiceOrder.end()&&fits(*at)){matched=int(*at);return;}
  }else for(size_t f=0;f<spec.choices.size();f++)if(fits(f)){matched=int(f);return;}
  // No frame has this selection: name the closest frame (most parts equal) and each part that differs.
  stats.misses++;
  if(!describeMiss)return;
  size_t best=0,bestSame=0;for(size_t f=0;f<spec.choices.size();f++){size_t same=0;for(auto& d:spec.choices[f])same+=now[d.first]==d.second;if(same>bestSame||f==0){best=f;bestSame=same;}}
  miss="最接近的预先转换帧为第 "+std::to_string(best)+" 帧（"+std::to_string(now.size())+" 个部件中 "+std::to_string(bestSame)+" 个相同）";
  if(!spec.choices.empty())for(auto& d:spec.choices[best])if(now[d.first]!=d.second){auto shorten=[](const std::string& t){return t.size()>400?t.substr(0,400)+"...":t;};miss+="；"+d.first+"：预先转换的为 "+shorten(d.second)+"，当前选中 "+shorten(now[d.first]);}}
};

}  // namespace ms
