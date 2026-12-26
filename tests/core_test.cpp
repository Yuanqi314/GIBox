#include "uid_hide.hpp"
#include "core.hpp"
#include "json.hpp"
#include "model.hpp"
#include "model_fixture.hpp"
#include "runtime.hpp"
#include "logic_game.hpp"
#include "logic_import.hpp"
#include <cassert>
#include <elf.h>
#include <iostream>
#include <limits>
#include <unistd.h>
using namespace ms;
using fixture::Spec;using fixture::replaceIn;
template<class F>void rejects(F f){bool rejected=false;try{f();}catch(const std::exception&){rejected=true;}assert(rejected);}
// The model folder is refused, and the message says why.
template<class F>void refused(const std::string& dir,F spec,const char* why){Spec s;spec(s);fixture::writeModel(dir,s);std::string message;
 try{loadModelFile(dir);}catch(const std::exception& ex){message=ex.what();}
 if(message.find(why)==std::string::npos){std::cerr<<"expected \""<<why<<"\", got \""<<message<<"\"\n";assert(false);}}
static void floatAt(Bytes& b,size_t p,float f){std::memcpy(b.data()+p,&f,4);}
// A version 2 model: an always-drawn draw plus one drawn only for $halo=3 with $legs=1; the skeleton carries parents.
Spec v2(){Spec s;s.version=2;s.variants="{\"vars\":[{\"name\":\"$halo\",\"values\":[0,1,3]},{\"name\":\"$legs\",\"values\":[0,1]}],\"default\":{\"$halo\":0,\"$legs\":1}}";
 s.draws={"[{\"start\":0,\"count\":3,\"material\":\"Material0\",\"slot\":0},{\"start\":0,\"count\":3,\"material\":\"Material0\",\"slot\":1,\"when\":{\"vars\":[\"$halo\",\"$legs\"],\"allow\":[[3,1]]}}]"};
 s.edit=[](std::string& j){replaceIn(j,"\"bones\":[\"BoneA\"]","\"bones\":[\"BoneA\"],\"parents\":[-1]");};return s;}
static void vulkanUvPacking(){
 PartFile part;auto& g=part.geo;g.n=2;g.positions.resize(24);g.normals.resize(24);g.uvs.assign(16,1);
 part.weights.resize(64);part.channels={{".colors",Bytes(8,9)},{".tangents",Bytes(32)}};
 auto pack=[&]{return packVulkanSkin(part,{},1,{},true,true);};
 auto basic=pack();assert(basic.attributeStride==20&&basic.attributes.size()==40&&basic.attributes[32]==0);
 part.channels.emplace_back(".uv2",Bytes(16,2));
 part.channels.emplace_back(".uv3",Bytes(16,3));part.channels.back().second[8]=33;
 auto third=pack();assert(third.attributeStride==28&&third.attributes.size()==56&&third.attributes[20]==3&&third.attributes[48]==33);
 auto layer=std::make_shared<TransparencyFile>();static_cast<PartGeometry&>(*layer)=part;
 layer->channels.emplace_back(".uv4",Bytes(16,4));part.transparency=layer;
 auto both=pack();assert(both.attributeStride==36&&both.attributes.size()==144);
 for(unsigned i=0;i<4;++i){
  auto* a=both.attributes.data()+36*i;
  assert(a[0]==9&&a[4]==1&&a[12]==2&&a[20]==(i%2?33:3)&&a[28]==(i<2?0:4));
 }
 layer->channels.back().second.pop_back();rejects(pack);
 part.transparency.reset();part.channels.back().second.pop_back();rejects(pack);
}
static void packedSkinFallback(){
 const std::string ini=R"ini(
[Constants]
global $extra = 1
[ResourceIndices]
[ResourceColor]
[ResourceTemporary]
type = RWBuffer
[ResourceState]
type = RWBuffer
format = R32G32B32A32_FLOAT
array = 6
[TextureOverrideFilter]
hash = abcdef01
filter_index = 31
[CustomShaderStep]
cs = sim.hlsl
cs-t3 = vb0
cs-u2 = ResourceState
cs-cb1 = ref vs-cb2
dispatch = 1,1,1
cs-cb1 = null
[CustomShaderWarp]
cs = warp.hlsl
cs-t2 = ResourceState
ResourceTemporary = vb0
cs-t4 = vb0
cs-u6 = copy ResourceTemporary
dispatch = 1,1,1
vb0 = null
ResourceTemporary = copy cs-u6
cs-u6 = null
[TextureOverrideMesh]
hash = aabbccdd
handling = skip
local $tag = ps-t1
ib = ResourceIndices
run = CustomShaderStep
if $extra
 run = CustomShaderWarp
endif
vb0 = ResourceTemporary
if $tag == 31
 ps-t1 = ResourceColor
endif
drawindexed = 3,0,0
if $extra
 drawindexed = 6,3,0
endif
)ini";
 LogicSpec spec;
 spec.sampledSlots=2;
 spec.resources={{"resourceindices","file:indices"},{"resourcecolor","file:color"},{"resourceposition","file:pos"}};
 spec.parts["Mesh"]={{"ib","Mesh","ib"},{"ps-t1","Mesh","ps-t1"},{"position","Skin","vb0"}};
 spec.slotMaterials={{"file:color","blue"}};
 spec.files={{"","shader.ini",ini}};
 LogicDriver driver(spec,{},LogicDriver::Source::VulkanModel);
 migoto::DrawInfo d;d.live=d.packedMaterials=true;d.checks={"ib"};d.bindings["ib"]=migoto::Ref::game(0xaabbccdd);
 driver.useRelated("Skin",{{},{{"vb0",migoto::Ref::mod("resourceposition")}}});
 auto plan=driver.drawLive("Mesh",d);
 assert(plan.baseSkin&&plan.missingMaterial&&!plan.original&&plan.packed==2&&plan.slotMaterials.empty());
 assert(plan.dispatches.empty()&&plan.copies.empty()&&plan.shaderCalls.empty());
 {
  const std::string extra=R"ini(
[ResourceOutput]
type = Texture2D
width = 16
height = 4
format = R32G32B32A32_FLOAT
[ResourceSample]
type = RWBuffer
format = R32G32B32A32_FLOAT
array = 32
[ResourceDepth]
[CustomShaderProbe]
run = BuiltInCommandListUnbindAllRenderTargets
clear = ResourceOutput 0
run = CustomShaderPoint
[CustomShaderPoint]
gs = probe.hlsl
ps = probe.hlsl
gs-t1 = ResourceIndices
o0 = set_viewport ResourceOutput
drawindexed = 1, 0, 0
post gs-t1 = null
[CustomShaderUpdate]
cs = apply.hlsl
cs-t0 = vb0
cs-t1 = ResourceOutput
cs-u0 = ResourceSample
dispatch = 1,1,1
)ini";
  auto probe=spec;
  auto& src=probe.files[0].text;
  src.insert(src.find("run = CustomShaderStep"),R"ini(
if $extra
 ResourceDepth = ref oD
 run = CustomShaderProbe
 run = CustomShaderUpdate
endif
)ini");
  src+=extra;
  LogicDriver layered(probe,{},LogicDriver::Source::VulkanModel);
  layered.useRelated("Skin",{{},{{"vb0",migoto::Ref::mod("resourceposition")}}});
  auto fallback=layered.drawLive("Mesh",d);
  assert(fallback.packed==2&&fallback.signature==plan.signature&&fallback.unsupported.size()==1);
  assert(fallback.unsupported.front().find("Geometry Shader")!=std::string::npos);
  assert(fallback.dispatches.empty()&&fallback.clears.empty()&&fallback.outputs.empty());
  assert(!layered.core().customResources.count("resourcedepth"));
 {
  auto live=d;live.deformSkin=true;
  live.worldAt=[](const auto&,const std::string& dest){
   assert(dest=="cs-cb1");
   auto matrix=migoto::Ref::game(0);matrix.buffer={78,3,512,704,0};matrix.worldOffset=96;
   return matrix;
  };
  live.bufferAt=[](const std::string& slot){return slot=="vs-cb2"?migoto::Ref::game(77):migoto::Ref{};};
  migoto::Ref input;input.kind=migoto::Ref::Buffer;input.buffer={123,7,400,400,40};
  input.bufferLease=std::make_shared<int>(1);live.bindings["vb0"]=input;
  std::map<std::string,migoto::Ref> allocated;
  live.validBuffer=[](const auto& r){return r.managed()||(r.kind==migoto::Ref::Game&&r.buffer.handle==78&&r.buffer.generation==3);};
  live.checkBufferCopy=[](const auto&)->const char*{return nullptr;};
  live.allocateBuffer=[&](uint64_t,const std::string& name,const migoto::Ref& src){
   auto& ref=allocated[name];
   if(!ref.buffer){
    ref=input;ref.buffer=src.buffer;ref.buffer.handle=allocated.size();ref.buffer.offset=0;
   }
   return migoto::ResourceAllocation{ref};
  };
  live.declaredBuffer=[&](uint64_t,const std::string&,const migoto::BufferDeclaration& desc){
   auto ref=input;ref.buffer={99,1,0,desc.size,desc.stride};
   return migoto::ResourceAllocation{ref};
  };
  live.attachmentClears=live.shaderParams=true;
  live.skinShaderResources=[](const auto& stack){return stack.size()==2;};
  live.attachmentAt=[](const std::string& slot){return slot=="od"?migoto::Ref::attached({7,1}):migoto::Ref{migoto::Ref::Null,0,{}};};
  live.describeAttachment=[](auto)->std::optional<migoto::ImageDimensions>{return migoto::ImageDimensions{16,4,1,1};};
  live.presentTarget=[](uint64_t,const auto&){auto ref=migoto::Ref::attached({8,1});ref.attachmentLease=std::make_shared<int>(1);return migoto::AttachmentAllocation{ref};};
  live.checkAttachmentCopy=[](const auto&)->const char*{return nullptr;};
  live.allocateAttachment=[](uint64_t,const auto&,auto,std::string_view,bool){auto ref=migoto::Ref::attached({9,1});ref.attachmentLease=std::make_shared<int>(1);return migoto::AttachmentAllocation{ref};};
  auto baking=layered.drawLive("Mesh",live);
  assert(baking.unsupported.empty());
  assert(baking.packed==2&&baking.signature==plan.signature&&baking.dispatches.size()==3);
  assert(baking.instances.front().probePoint&&baking.instances.front().procedural);
  assert(baking.shaderResources.at(0).issued.bindings.at("gs-t1").resource=="resourceindices");
  assert(!baking.copies.empty()&&baking.copies.front().destination.depthPublication);
  assert(baking.dispatches.begin()->second.bindings.at("cs-t1").attachment==migoto::AttachmentRef({8,1}));
  assert(baking.clears.size()==1&&baking.clears.front().privateScratch);
 }
  assert(layered.set("$extra",0)&&layered.drawLive("Mesh",d).unsupported.empty());
  // The same condition also controls a visible mesh. It cannot be isolated.
  src.insert(src.find("run = CustomShaderUpdate"),"drawindexed = 3, 0, 0\n ");
  LogicDriver mixed(probe,{},LogicDriver::Source::VulkanModel);
  assert(mixed.drawLive("Mesh",d).signature.empty());
 }
 {
  auto live=d;live.deformSkin=true;
  live.worldAt=[](const auto&,const std::string& dest){
   assert(dest=="cs-cb1");
   auto matrix=migoto::Ref::game(0);matrix.buffer={78,3,512,704,0};matrix.worldOffset=96;
   return matrix;
  };
  live.bufferAt=[](const std::string& slot){return slot=="vs-cb2"?migoto::Ref::game(77):migoto::Ref{};};
  migoto::Ref input;input.kind=migoto::Ref::Buffer;input.buffer={123,7,400,400,40};
  input.bufferLease=std::make_shared<int>(1);live.bindings["vb0"]=input;
  std::map<std::string,migoto::Ref> allocated;
  live.validBuffer=[](const auto& r){return r.managed()||(r.kind==migoto::Ref::Game&&r.buffer.handle==78&&r.buffer.generation==3);};
  live.checkBufferCopy=[](const auto&)->const char*{return nullptr;};
  live.allocateBuffer=[&](uint64_t,const std::string& name,const migoto::Ref& src){
   auto& ref=allocated[name];
   if(!ref.buffer){
    ref=input;ref.buffer=src.buffer;ref.buffer.handle=allocated.size();ref.buffer.offset=0;
   }
   return migoto::ResourceAllocation{ref};
  };
  live.declaredBuffer=[&](uint64_t,const std::string&,const migoto::BufferDeclaration& desc){
   auto ref=input;ref.buffer={99,1,0,desc.size,desc.stride};
   return migoto::ResourceAllocation{ref};
  };
  migoto::DrawUndo undo;
  assert(driver.deformationSource("Skin")=="file:pos");
  // Cold start: a failed vb0 -> scratch must not fall through to a
  // stale scratch/UAV, or shift the keys of independent slot copies.
  auto cold=live;
  std::set<std::string> requested;
  cold.allocateBuffer=[&](uint64_t,const std::string& key,const migoto::Ref& src){
   assert(src.buffer==input.buffer);
   requested.insert(key);
   return migoto::ResourceAllocation{{},"pending",true};
  };
  const auto waiting=driver.drawLive("Mesh",cold);
  assert(waiting.signature.empty()&&waiting.dispatches.empty()&&waiting.copies.empty());
  assert(!waiting.unsupported.empty());
  for(const auto& issue:waiting.unsupported)assert(issue.find("pending")!=std::string::npos);
  assert(requested.size()==4);
  auto real=driver.drawLive("Mesh",live,&undo);
  for(const auto& err:real.unsupported)std::cerr<<err<<"\n";
  assert(allocated.size()==requested.size());
  for(const auto& key:requested)assert(allocated.count(key));
  assert(real.dispatches.size()==2&&real.deformed.buffer&&real.signature==plan.signature);
  const auto& world=real.dispatches.begin()->second.bindings.at("cs-cb1");
  assert(world.worldOffset==96&&world.buffer.handle==78&&world.buffer.offset==512);
  assert(real.deformed.buffer.offset==0&&real.deformed.buffer.size==400&&real.deformed.buffer.stride==40);
  assert(real.copies.size()>=3&&real.copies.back().destination==real.deformed);
  assert(driver.set("$extra",0));
  assert(driver.drawLive("Mesh",live).signature.empty());
  live.priorDeformation=real.deformed.buffer;
  assert(driver.drawLive("Mesh",live).deformed==real.deformed);
  ++live.priorDeformation.generation;
  assert(driver.drawLive("Mesh",live).signature.empty());
  assert(driver.set("$extra",1));
 }
 d.bindings["ps-t1"]=migoto::Ref::game(0xabcdef01);
 auto colored=driver.drawLive("Mesh",d);
 assert(!colored.missingMaterial&&colored.signature==plan.signature&&colored.slotMaterials.at(1)[1]=="blue");
 assert(driver.set("$extra",0)&&driver.drawLive("Mesh",d).packed==1);
 assert(driver.set("$extra",1));
 migoto::Ref generated;generated.kind=migoto::Ref::Buffer;generated.buffer={1,2,0,160,40};
 generated.bufferLease=std::make_shared<int>(0);
 generated.fileSeed=std::make_shared<const std::string>("resourceposition");
 driver.useRelated("Skin",{{},{{"vb0",generated}}});
 assert(driver.drawLive("Mesh",d).signature==plan.signature);
 generated.buffer.stride=32;
 driver.useRelated("Skin",{{},{{"vb0",generated}}});
 assert(driver.drawLive("Mesh",d).signature!=plan.signature);
 d.bindings.erase("ps-t1");
 for(const auto& bad:{std::make_pair("ps-t1 = ResourceColor","drawindexed = 3,9,0"),
                      std::make_pair("ResourceTemporary = vb0","ResourceTemporary = vb1"),
                      std::make_pair("cs-t4 = vb0","cs-t4 = vb0\n$extra = 0"),
                      std::make_pair("drawindexed = 3,0,0","drawindexed = 0,0,0\n$extra = 0")}){
  auto& text=spec.files[0].text;text=ini;text.replace(text.find(bad.first),std::strlen(bad.first),bad.second);
  LogicDriver unsafe(spec,{},LogicDriver::Source::VulkanModel);
  assert(unsafe.drawLive("Mesh",d).signature.empty());
 }
}
static void liveDrawSignatures(){
 LogicSpec spec;
 spec.parts["Mesh"]={{"ib","Mesh","ib"},{"position","Skin","vb0"},{"ps-t0","Mesh","ps-t0"}};
 spec.resources={{"resourceindices","file:indices"},{"resourcecolor","file:color"}};
 spec.files={{"","mesh.ini",R"ini(
[Constants]
global $style = 0
[ResourceIndices]
[ResourceColor]
[TextureOverrideMesh]
hash = 12345678
handling = skip
ib = ResourceIndices
drawindexed = 3,0,0
if $style
 ps-t0 = ResourceColor
else
 ps-t0 = null
endif
drawindexed = 6,3,0
)ini"}};
 LogicDriver driver(spec,{},LogicDriver::Source::VulkanModel);
 migoto::DrawInfo d;d.packedMaterials=d.live=true;d.checks={"ib"};
 d.bindings={{"ib",migoto::Ref::game(0x12345678)},{"ps-t0",migoto::Ref::game(0xaa)}};
 const auto original=migoto::Ref::game(0xbb);
 driver.useRelated("Skin",{{{"vb0",original}},{{"vb0",original}}});
 const std::string first="kind=drawindexed;count=3;start=0;base=0;ib=file:indices;position=-;ps-t0=-;|";
 for(int style:{0,1,0}){
  assert(driver.set("$style",style));
  const auto plan=driver.drawLive("Mesh",d);
  const auto expected=first+"kind=drawindexed;count=6;start=3;base=0;ib=file:indices;position=-;ps-t0="+
                      (style?"file:color":"null")+";|";
  assert(plan.signature==expected&&plan.packed==2);
  assert((plan.packedSignatureEnds==std::vector<size_t>{first.size(),expected.size()}));
 }
}
static void reflectedSkinMaterials(){
 LogicSpec spec;
 spec.sampledSlots=3;
 spec.resources={{"resourceindices","file:i"},{"resourcea","file:a"},{"resourceb","file:b"}};
 spec.slotMaterials={{"file:a","light"},{"file:b","color"}};
 spec.slotRoles={{"file:a",1},{"file:b",0}};
 spec.parts["Mesh"]={{"ib","Mesh","ib"},{"ps-t0","Mesh","ps-t0"},{"ps-t1","Mesh","ps-t1"}};
 spec.files={{"","filters.ini",R"ini(
[ResourceIndices]
[ResourceA]
[ResourceB]
[TextureOverrideA]
hash = 000000ab
filter_index = 17
[TextureOverrideB]
hash = 000000ba
filter_index = 91
[TextureOverridePart]
hash = 1234abcd
handling = skip
ib = ResourceIndices
local $a = ps-t0
local $b = ps-t1
drawindexed = 3,0,0
if $a == 17
 ps-t0 = ResourceA
elif $a == 91
 ps-t0 = ResourceB
endif
if $b == 17
 ps-t1 = ResourceA
elif $b == 91
 ps-t1 = ResourceB
endif
drawindexed = 3,3,0
)ini"}};
 LogicDriver driver(spec,{},LogicDriver::Source::VulkanModel);
 migoto::DrawInfo d;d.live=d.packedMaterials=true;d.checks={"ib"};d.bindings["ib"]=migoto::Ref::game(0x1234abcd);
 {
  auto snapshot=spec;
  snapshot.slotMaterials.clear();snapshot.slotRoles.clear();
  snapshot.files.front().text=R"ini(
[ResourceIndices]
[ResourceA]
[TextureOverridePart]
hash = 1234abcd
handling = skip
ib = ResourceIndices
ps-t1 = ResourceA
drawindexed = 3,0,0
ps-t1 = null
drawindexed = 3,3,0
)ini";
  LogicDriver unbound(snapshot,{},LogicDriver::Source::VulkanModel);
  auto rows=unbound.drawLive("Mesh",d);
  assert(rows.packed==2&&rows.signature.find("ps-t1=file:a;")<rows.packedSignatureEnds.front()&&
         rows.signature.find("ps-t1=null;",rows.packedSignatureEnds.front())!=std::string::npos);
 }
 assert(driver.drawLive("Mesh",d).slotMaterials.empty());
 d.reflectedMaterials=3;
 const auto fallback=driver.drawLive("Mesh",d);
 assert(fallback.reflectedMaterial&&fallback.slotMaterials.size()==1);
 assert(fallback.slotMaterials.at(1)[0]=="color"&&fallback.slotMaterials.at(1)[1]=="light");
 d.bindings["ps-t0"]=migoto::Ref::game(0xab);d.bindings["ps-t1"]=migoto::Ref::game(0xba);
 const auto direct=driver.drawLive("Mesh",d);
 assert(!direct.reflectedMaterial&&direct.slotMaterials.at(1)[0]=="light"&&direct.slotMaterials.at(1)[1]=="color");
 spec.bindBySlot=true;
 LogicDriver views(spec,{},LogicDriver::Source::VulkanModel);
 d.sampledRoles={2,0,~0u};
 const auto routed=views.drawLive("Mesh",d);
 assert(routed.signature==direct.signature&&routed.slotMaterials==direct.slotMaterials&&routed.slotDestinations==d.sampledRoles);
 d.bindings.erase("ps-t0");d.bindings.erase("ps-t1");
 const auto restored=views.drawLive("Mesh",d);
 assert(restored.reflectedMaterial&&restored.slotMaterials==fallback.slotMaterials&&restored.slotDestinations[0]==0);
 // Nested decisions must be symmetric, including the actual guard.
 LogicSpec nested=spec;
 nested.resources["resourcealt"]="file:c";nested.slotMaterials["file:c"]="alternate";nested.slotRoles["file:c"]=0;
 auto& ini=nested.files[0].text;
 ini="[Constants]\nglobal $style = 0\n[ResourceAlt]\n"+ini;
 for(const std::string slot:{"ps-t0","ps-t1"}){
  const auto original=slot+" = ResourceB";
  ini.replace(ini.find(original),original.size(),"if $style == 1\n"+slot+" = ResourceAlt\nelse\n"+original+"\nendif");
 }
 LogicDriver conditions(nested,{},LogicDriver::Source::VulkanModel);
 for(int mode:{0,1,0}){
  assert(conditions.set("$style",mode));
  auto plan=conditions.drawLive("Mesh",d);
  assert(plan.reflectedMaterial&&plan.slotMaterials.at(1)[0]==(mode?"alternate":"color")&&plan.slotMaterials.at(1)[1]=="light");
 }
 ini.replace(ini.rfind("$style == 1"),11,"$style == 0");
 LogicDriver different(nested,{},LogicDriver::Source::VulkanModel);
 assert(different.drawLive("Mesh",d).slotMaterials.empty());
 auto& text=spec.files[0].text;
 text.replace(text.find("ps-t1 = ResourceB"),17,"ps-t1 = ResourceA");
 LogicDriver asymmetric(spec,{},LogicDriver::Source::VulkanModel);
 assert(asymmetric.drawLive("Mesh",d).slotMaterials.empty());
}
int main(int argc,char**argv){
 if(argc==1){vulkanUvPacking();packedSkinFallback();liveDrawSignatures();reflectedSkinMaterials();}
 // The converter's Present rehearsal (called by the Java tests in place of NativeBridge.rehearse): request file in, reply out.
 if(argc==3&&std::string(argv[1])=="--rehearse"){std::cout<<rehearseJson(text(argv[2]))<<"\n";return 0;}
 if(argc==3&&std::string(argv[1])=="--draws"){std::cout<<drawsJson(text(argv[2]))<<"\n";return 0;}
 if(argc==4&&std::string(argv[1])=="--live-slots"){
  auto m=loadModelFile(argv[2],true,true,-1,{},false,true);
  LogicDriver driver(m->logic,{},LogicDriver::Source::VulkanModel);
  std::set<std::string> keys;
  for(const auto& part:m->parts)for(const auto& row:part.runtimeDraws){
   keys.insert(row.resourceKeys.begin(),row.resourceKeys.end());
  }
  assert(m->logic.sampledSlots==1&&m->logic.slotMaterials.size()==2);
  std::string signature,material;
  for(const uint32_t texture:{0xabcd1234u,0x12345678u,0xabcd1234u}){
   bool seen=false;
   for(const auto& pass:m->logic.passes){
    migoto::DrawInfo d;d.checks=pass.checks;d.call=pass.call;d.live=true;
    for(const auto& binding:pass.bindings)d.bindings[binding.first]=migoto::Ref::game(binding.second);
    if(!m->logic.parts.count(pass.name)){driver.useRelated(pass.name,driver.observe(d));continue;}
    if(pass.name!=argv[3])continue;
    d.bindings["ps-t0"]=migoto::Ref::game(texture);
    const auto draw=driver.drawLive(pass.name,d);
    assert(draw.packed==1&&keys.count(draw.signature)&&draw.slotMaterials.size()==1);
    const auto& image=draw.slotMaterials.at(0)[0];
    if(signature.empty()){signature=draw.signature;material=image;}
    assert(!image.empty()&&signature==draw.signature&&(material==image)==(texture==0xabcd1234u));
    seen=true;
   }
   assert(seen);
  }
  std::cout<<"Live slots: PASS (filter_index switches materials, packed geometry preserved)\n";
  return 0;
 }
 if(argc==3&&(std::string(argv[1])=="--live-paired"||std::string(argv[1])=="--live-tree"||
              std::string(argv[1])=="--live-pair-uv"||std::string(argv[1])=="--live-pair-fixed")){
  const bool tree=std::string(argv[1])=="--live-tree";
  const bool uv=std::string(argv[1])=="--live-pair-uv";
  const bool fixed=uv||std::string(argv[1])=="--live-pair-fixed";
  auto m=loadModelFile(argv[2],true,true,-1,{},false,true);
  LogicDriver driver(m->logic,{},LogicDriver::Source::VulkanModel);
  assert(m->logic.choices.size()==1&&m->parts.size()==1);
  std::set<std::string> signatures;
  for(const auto& row:m->parts.front().runtimeDraws){
   signatures.insert(row.resourceKeys.begin(),row.resourceKeys.end());
  }
  const auto& input=m->logic.passes.front();
  const bool shared=input.pairedOutput=="vb5";
  for(int value:{0,1,2,3,4,0}){
   if(value>2&&!tree)continue;
   assert(driver.set("$v0",value==1||value==4)&&driver.set("$v18",value==2));
   if(fixed){assert(driver.set("$v19",value==1));}
   if(tree){assert(driver.set("$v3",value==3)&&driver.set("$v4",value==4));}
   unsigned inputs=0,segments=0;
   for(const auto& pass:m->logic.passes){
    migoto::DrawInfo d;d.checks=pass.checks;d.call=pass.call;d.live=true;
    for(const auto& binding:pass.bindings)d.bindings[binding.first]=migoto::Ref::game(binding.second);
    if(!m->logic.parts.count(pass.name)){
     const auto outputs=pass.pairedOutput.empty()?2u:1u;
     assert(pass.bindings.size()==outputs&&pass.checks.size()==outputs);
     if(outputs==1){assert(pass.pairedOutput==(shared?"vb5":"vb1"));}
     auto related=driver.observe(d);
     assert(related.unsupported.empty()&&related.selected.count(shared?"vb3":"vb0")&&related.selected.count(shared?"vb5":"vb1"));
     driver.useRelated(pass.name,related);++inputs;continue;
    }
    const auto draw=driver.drawLive(pass.name,d);
    assert(draw.packed==1&&signatures.count(draw.signature));
    const bool alternate=!fixed&&(value==1||value>2);
    if(fixed){assert((draw.signature.find("texcoord=file:third.buf")!=std::string::npos)==(uv&&value==1));}
    assert((draw.signature.find("position=file:first.buf")!=std::string::npos)==alternate);
    assert((draw.signature.find("blend=file:second.buf")!=std::string::npos)==(alternate||(value==2&&(tree||shared))));
    ++segments;
   }
   assert(inputs==1&&segments==2);
  }
  std::cout<<"Paired VB: PASS (source checks, correlated outputs, live restore)\n";
  return 0;
 }
 // Drive a converted model through the same live passes as the Vulkan path.
 if(argc==5&&(std::string(argv[1])=="--live-branches"||std::string(argv[1])=="--live-instances"||
              std::string(argv[1])=="--live-auto-instances"||std::string(argv[1])=="--live-effects")){
  const bool instanced=std::string(argv[1])=="--live-instances"||std::string(argv[1])=="--live-auto-instances";
  auto m=loadModelFile(argv[2],true,true,-1,{},false,true);
  const std::string target=argv[3];
  LogicDriver driver(m->logic,{},LogicDriver::Source::VulkanModel);
  assert(m->logic.choices.size()==1);
  std::set<std::string> keys;
  for(const auto& part:m->parts)for(const auto& row:part.runtimeDraws){
   keys.insert(row.resourceKeys.begin(),row.resourceKeys.end());
  }
  std::string original;
  for(int value:{0,1,0}){
   assert(driver.set(argv[4],value));
   bool seen=false;
   for(const auto& pass:m->logic.passes){
    migoto::DrawInfo d;d.checks=pass.checks;d.call=pass.call;d.live=true;d.shaderRegex=true;
    for(const auto& binding:pass.bindings)d.bindings[binding.first]=migoto::Ref::game(binding.second);
    if(!m->logic.parts.count(pass.name)){driver.useRelated(pass.name,driver.observe(d));continue;}
    if(instanced){d.call["instance_count"]=4;d.call["first_instance"]=6;}
    const auto draw=driver.drawLive(pass.name,d);
    assert(draw.total==1&&draw.effects.size()==1&&keys.count(draw.signature));
    assert((draw.effects[0].textures[0].kind==migoto::Ref::Mod)==(value&&pass.name==target));
    if(std::string(argv[1])=="--live-effects"){
     for(unsigned slot=0;slot<2;slot++){
      const auto& ref=draw.effects[0].textures[slot];
      if(!value||pass.name!=target){assert(ref.kind!=migoto::Ref::Mod);continue;}
      assert(ref.kind==migoto::Ref::Mod&&m->logic.resources.at(ref.resource)=="file:mask.dds");
      const auto key=std::to_string(69+slot)+":"+ref.resource;
      assert(m->shaderTextures.count(key)||m->shaderTextures.count(key+":flip"));
     }
    }
    if(instanced){
     assert(draw.instances.size()==1);
     const auto& range=draw.instances.front();
     const bool explicitRange=pass.name==target&&std::string(argv[1])=="--live-instances";
     assert(range.fromCaller!=explicitRange);
     if(explicitRange){assert(range.count==4u+value&&range.first==8);}
    }
    if(pass.name==target){
     seen=true;
     if(original.empty())original=draw.signature;
     assert((draw.signature!=original)==bool(value));
    }
   }
   assert(seen);
  }
  std::cout<<"Live branches: PASS (independent keys, nested lists, shared draw, material and mask restoration)\n";
  return 0;
 }
 // Converter output check (called by the Java tests): the folder must load exactly as the runtime will load it.
 if(argc==2){std::string p=argv[1];auto m=loadModelFile(p,true,true,-1,{},false,true);auto s=readSummary(p);assert(m->parts.size()==s.parts.size()&&!m->parts.empty()&&m->variants.combos.empty());
  if(std::any_of(s.parts.begin(),s.parts.end(),[](const auto& part){return !staticModelPart(part);})){
   auto unity=loadModelFile(p,false,false,-1,m->generation,false,false,true);
   size_t i=0;
   for(const auto& part:s.parts){if(staticModelPart(part)){assert(unity->parts.at(i++).spec.name==part.name);}}
   assert(unity->parts.size()==i);
  }
  for(auto& part:m->parts){assert(!part.draws.empty());for(auto& d:part.draws)assert(m->materials.count(d.row.name));std::vector<Submesh> subs;std::vector<Material> rows;activeDraws(part.draws,m->variants.defaults,subs,rows);assert(!subs.empty());
   if(part.pcMatrixView){
    const auto mesh=packVulkanSkin(part,{},1,{},true);
    assert(mesh.pcMatrixView==part.pcMatrixView&&mesh.requiredBones<=part.pcMatrixView);
    for(unsigned vertex=0;vertex<mesh.vertices;vertex++){
     const auto* raw=part.weights.data()+32*vertex;
     const auto* uploaded=mesh.weights.data()+32*vertex;
     for(unsigned lane=0;lane<4;lane++){
      const auto joint=u32(raw+16+4*lane);
      const auto weight=f32(raw+4*lane);
      assert(u32(uploaded+16+4*lane)<part.pcMatrixView);
      if(joint>=part.pcMatrixView||weight==0){
       assert(f32(uploaded+4*lane)==0&&u32(uploaded+16+4*lane)==0);
      }else assert(u32(uploaded+16+4*lane)==joint&&f32(uploaded+4*lane)==weight);
     }
    }
   }
   if(part.transparency){
    const auto& extra=*part.transparency;
    const auto mesh=packVulkanSkin(part,{},1,{},true,true);
    assert(mesh.vertices==part.geo.n+extra.geo.n);
    assert(mesh.indices.size()==uint64_t(part.geo.ni+extra.geo.ni)*mesh.indexBytes);
    assert(mesh.weights.size()==32u*mesh.vertices&&mesh.rest.size()==40u*mesh.vertices);
    const auto indexAt=[&](size_t index){const auto* at=mesh.indices.data()+index*mesh.indexBytes;return mesh.indexBytes==2?unsigned(at[0])+256u*at[1]:u32(at);};
    for(size_t i=0;i<part.geo.ni;++i){assert(indexAt(i)==u32(part.geo.idx()+4*i));}
    for(size_t i=0;i<extra.geo.ni;++i){assert(indexAt(part.geo.ni+i)==part.geo.n+u32(extra.geo.idx()+4*i));}
    assert(!loadModelFile(p,false,false)->parts.at(&part-m->parts.data()).transparency);
   }
  }
  if(m->animation.present())for(size_t i=0;i<m->animation.frames.size();i++){
   auto frame=loadModelFile(p,false,false,int(i),m->generation,false,m->animation.liveEffects);
   assert(frame->parts.size()==m->parts.size());
   if(m->animation.liveEffects){
    assert(!m->animation.frames[i].state.empty());
    for(const auto& name:m->animation.frames[i].texFxTextures){
     assert(frame->shaderTextures.count(name)||frame->shaderTextures.count(name+":flip"));
    }
   }
  }
  if(m->logic.present()&&!m->animation.present()){LogicDriver d(m->logic);
   for(size_t i=0;i<m->logic.assignments.size();i++){for(auto& kv:m->logic.assignments[i])assert(d.set(kv.first,kv.second));d.reselect();
    if(d.frame()<0||m->logic.choices[size_t(d.frame())]!=m->logic.choices[i]){std::cerr<<"logic outfit "<<i<<": driver picked "<<d.frame()<<"; "<<d.miss<<"\n";return 1;}}
   std::cout<<"Native logic: "<<d.summary()<<"; every outfit picked when its values are set\n";}
  if(m->logic.present()&&m->animation.present()&&!m->animation.liveEffects){LogicDriver d(m->logic);assert(d.frame()>=0);FrameLoop loop(m->animation);loop.tick(0);d.tick(0,0);
   for(uint32_t t=1;t<=60;t++){loop.tick(t);d.tick(t,t/60.0);if(m->logic.choices[size_t(d.frame())]!=m->logic.choices[loop.current]){std::cerr<<"logic frame "<<d.frame()<<" vs FrameLoop "<<loop.current<<" at "<<t<<"\n";return 1;}}
   std::cout<<"Native logic: "<<d.summary()<<"; 60 frames as FrameLoop\n";}
  if(exists(p+"/learned.json"))learnedOf(JsonParser(text(p+"/learned.json")).parse());
  return 0;}
 std::string temp=std::string(std::getenv("TMPDIR")?std::getenv("TMPDIR"):"/tmp")+"/gibox-core-XXXXXX";assert(mkdtemp(&temp[0]));std::string root=temp;
 // Rows back to PC order for a texture on one of the game's meshes (the face swap): 3 rows of 2 pixels.
 {Texture t{2,3,Bytes(24)};for(size_t i=0;i<24;i++)t.pixels[i]=uint8_t(i/8);flipRows(t);for(size_t i=0;i<24;i++)assert(t.pixels[i]==uint8_t(2-i/8));flipRows(t);for(size_t i=0;i<24;i++)assert(t.pixels[i]==uint8_t(i/8));
  Texture odd{1,1,Bytes(4,7)};flipRows(odd);assert(odd.pixels==Bytes(4,7));}
 // ---- the GIBox model format: a good folder loads with everything in place
 {auto dir=root+"/good";Spec s;s.textures=true;s.withTarget(fixture::target("Body"));s.variants="{\"vars\":[{\"name\":\"$swap\",\"values\":[0,1]}],\"combos\":[{\"$swap\":0},{\"$swap\":1}],\"default\":1}";
  s.draws={"[{\"start\":0,\"count\":3,\"material\":\"Material0\",\"slot\":0}]","[{\"start\":0,\"count\":0,\"material\":\"Material0\",\"slot\":2}]"};fixture::writeModel(dir,s);
  auto m=loadModelFile(dir);auto& p=m->parts.at(0);
  assert(m->id==10000107&&m->generation=="1"&&p.spec.name=="Part0"&&p.spec.group=="Body"&&p.spec.bones==1&&p.geo.n==3&&p.geo.ni==3&&u32(p.geo.idx()+8)==2);
  assert(p.used==std::set<unsigned>{0}&&p.sourceBones==std::vector<std::string>{"BoneA"}&&p.sourceBinds.size()==64&&f32(p.sourceBinds.data())==1);
  // Version 1 combinations read as draws that know their combinations; an unlisted assignment is the default one.
  {std::vector<Submesh> subs;std::vector<Material> rows;assert(m->variants.combos.size()==2&&m->variants.defaults==(Assignment{{"$swap",1}})&&p.draws.size()==2&&pick(m->variants,{})==(Assignment{{"$swap",1}}));
   activeDraws(p.draws,pick(m->variants,{}),subs,rows);assert(subs.size()==1&&subs[0].count==0&&rows[0].slot==2);
   activeDraws(p.draws,pick(m->variants,Assignment{{"$swap",0}}),subs,rows);assert(subs.size()==1&&subs[0].count==3&&rows[0].slot==0&&pick(m->variants,Assignment{{"$swap",7}})==(Assignment{{"$swap",1}}));}
  auto& mat=m->materials.at("Material0");assert(!mat.original&&mat.main&&mat.main->w==1&&mat.light&&!mat.normal);
  auto sum=readSummary(dir);assert(sum.parts.size()==1&&sum.parts[0].hasTarget&&sum.parts[0].target.mesh=="Body"&&sum.parts[0].renderer=="Body");
  // diffuseOnly drops the extra maps; a model by name needs names in the right shape
  {auto j=text(dir+"/model.json");replaceIn(j,"\"blob\"","\"flags\":{\"diffuseOnly\":true},\"blob\"");write(dir+"/model.json",j);assert(!loadModelFile(dir)->materials.at("Material0").light);}
  {Spec n;n.character(0,{"citlali"}).noSkeleton();fixture::writeModel(root+"/named",n);auto mn=loadModelFile(root+"/named");assert(mn->id==0&&mn->names==std::vector<std::string>{"citlali"}&&mn->parts[0].sourceBones.empty());}}
 // Full animation: frame-local geometry, strict sequence, fractional Present period, one advance per engine frame.
 {auto dir=root+"/animated";fixture::writeModel(dir,fixture::animated());auto m=loadModelFile(dir,false);assert(m->animation.frames.size()==3&&m->animation.bytes>0);
  auto next=loadModelFile(dir,false,false,1,m->generation);assert(next->parts.size()==1&&!next->animation.present());
  FrameLoop clock(m->animation);assert(!clock.tick(10)&&clock.current==0);assert(clock.tick(11)&&clock.current==1);assert(!clock.tick(11)&&clock.current==1);assert(clock.tick(12)&&clock.current==2);assert(clock.tick(13)&&clock.current==0);
  assert(!clock.tick(1000)&&clock.gaps==1);rejects([&]{loadModelFile(dir,false,false,3,m->generation);});rejects([&]{loadModelFile(dir,false,false,1,"old-generation");});}
 // ---- the checks: every one names what is wrong
 auto bad=root+"/bad";
 refused(bad,[](Spec& s){s.edit=[](std::string& j){replaceIn(j,"gibox-model","other-model");};},"不是 GIBox 模型");
 refused(bad,[](Spec& s){s.edit=[](std::string& j){replaceIn(j,"\"version\":1","\"version\":7");};},"不支持的版本");
 refused(bad,[](Spec& s){s.character(9999);},"角色 ID 超出范围");
 refused(bad,[](Spec& s){s.character(0);},"须指定角色 ID 或角色名称");
 refused(bad,[](Spec& s){s.character(0,{"Citlali"});},"角色名称无效");
 refused(bad,[](Spec& s){s.edit=[](std::string& j){auto p=j.find("\"crc32\":")+8;auto e=j.find('}',p);auto crc=std::stoull(j.substr(p,e-p));j.replace(p,e-p,std::to_string(crc^1));};},"校验和不符");
 refused(bad,[](Spec& s){s.edit=[](std::string& j){replaceIn(j,"\"size\":304","\"size\":320");};},"大小与 model.json 记录不符");
 refused(bad,[](Spec& s){s.edit=[](std::string& j){replaceIn(j,"\"uv\":[96,24]","\"uv\":[100,24]");};},"未按 16 字节对齐");
 refused(bad,[](Spec& s){s.edit=[](std::string& j){replaceIn(j,"\"uv\":[96,24]","\"uv\":[96,16]");};},"长度不符");
 refused(bad,[](Spec& s){s.edit=[](std::string& j){replaceIn(j,"\"bindposes\":[240,64]","\"bindposes\":[288,64]");};},"超出 model.bin 范围");
 refused(bad,[](Spec& s){s.indices={0,1,3};},"顶点编号超出范围");
 refused(bad,[](Spec& s){s.indices={0,1,2,0};},"3 的倍数");
 refused(bad,[](Spec& s){s.positions[4]=std::numeric_limits<float>::quiet_NaN();},"含非有限数值");
 refused(bad,[](Spec& s){floatAt(s.weights,0,.5f);},"权重之和不为 1");
 refused(bad,[](Spec& s){floatAt(s.weights,0,-1);floatAt(s.weights,4,2);},"权重无效");
 refused(bad,[](Spec& s){put32(s.weights.data()+16,1);},"骨骼编号超出范围");
 refused(bad,[](Spec& s){s.draws={"[{\"start\":0,\"count\":6,\"material\":\"Material0\",\"slot\":0}]"};},"超出范围");
 refused(bad,[](Spec& s){s.draws={"[{\"start\":0,\"count\":3,\"material\":\"Nope\",\"slot\":0}]"};},"未知材质 Nope");
 refused(bad,[](Spec& s){s.draws={"[{\"start\":0,\"count\":3,\"material\":\"Material0\",\"slot\":64}]"};},"超出范围：\"slot\"");
 refused(bad,[](Spec& s){s.draws.push_back(s.draws[0]);},"列表无效：\"draws\"");
 refused(bad,[](Spec& s){s.variants="{\"vars\":[{\"name\":\"$a\",\"values\":[0,1]}],\"combos\":[{}],\"default\":0}";},"须为每个变量赋值");
 refused(bad,[](Spec& s){s.variants="{\"vars\":[],\"combos\":[{\"$b\":1}],\"default\":0}";},"款式变量未声明：$b");
 refused(bad,[](Spec& s){s.variants="{\"vars\":[],\"combos\":[{}],\"default\":3}";},"超出范围：\"default\"");
 // ---- version 2: each draw says when it is drawn; no combination list, no limit of 32
 {Spec s=v2();fixture::writeModel(root+"/v2",s);auto m=loadModelFile(root+"/v2");auto& p=m->parts.at(0);std::vector<Submesh> subs;std::vector<Material> rows;
  assert(m->variants.combos.empty()&&m->variants.defaults==(Assignment{{"$halo",0},{"$legs",1}})&&p.draws.size()==2&&p.draws[0].when.vars.empty()&&p.sourceParents==std::vector<int>{-1});
  activeDraws(p.draws,pick(m->variants,{}),subs,rows);assert(subs.size()==1&&subs[0].count==3);
  activeDraws(p.draws,pick(m->variants,Assignment{{"$halo",3}}),subs,rows);assert(subs.size()==2&&rows[1].slot==1);
  activeDraws(p.draws,pick(m->variants,Assignment{{"$halo",3},{"$legs",0}}),subs,rows);assert(subs.size()==1);
  assert(pick(m->variants,Assignment{{"$halo",5},{"$nope",1}})==m->variants.defaults);}
 // Version 3 adds a model-level replacement switch; old readers must reject it rather than hide the original mesh.
 {Spec s=v2();s.version=3;s.edit=[](std::string& j){replaceIn(j,"\"blob\"","\"replaceWhen\":{\"vars\":[\"$halo\"],\"allow\":[[3]]},\"blob\"");};fixture::writeModel(root+"/v3",s);
  auto summary=readSummary(root+"/v3");assert(!drawn(summary.replaceWhen,pick(summary.variants,{}))&&drawn(summary.replaceWhen,pick(summary.variants,Assignment{{"$halo",3}}))&&!summary.parts[0].indexedBones);loadModelFile(root+"/v3");
  s.noSkeleton();fixture::writeModel(root+"/v3-indexed",s);assert(readSummary(root+"/v3-indexed").parts[0].indexedBones);}
 refused(bad,[](Spec& s){s=v2();s.version=3;s.edit=[](std::string& j){replaceIn(j,"\"blob\"","\"replaceWhen\":{\"vars\":[\"$unknown\"],\"allow\":[[0]]},\"blob\"");};},"引用了未声明的变量");
 refused(bad,[](Spec& s){s=v2();s.version=3;s.edit=[](std::string& j){replaceIn(j,"\"blob\"","\"replaceWhen\":{\"vars\":[\"$halo\"],\"allow\":[[9]]},\"blob\"");};},"when 中的取值未在变量中列出");
 refused(bad,[](Spec& s){s=v2();s.edit=[](std::string& j){replaceIn(j,"\"blob\"","\"replaceWhen\":{\"vars\":[\"$halo\"],\"allow\":[[3]]},\"blob\"");};},"需要模型格式版本 3");
 refused(bad,[](Spec& s){s=v2();replaceIn(s.draws[0],"[\"$halo\",\"$legs\"]","[\"$halo\",\"$wings\"]");},"引用了未声明的变量");
 refused(bad,[](Spec& s){s=v2();replaceIn(s.draws[0],"[[3,1]]","[[4,1]]");},"when 中的取值未在变量中列出：$halo");
 refused(bad,[](Spec& s){s=v2();replaceIn(s.draws[0],"[[3,1]]","[[3]]");},"when 的取值个数与变量数不符");
 refused(bad,[](Spec& s){s=v2();replaceIn(s.variants,",\"$legs\":1}","}");},"默认款式须为每个变量赋值");
 refused(bad,[](Spec& s){s=v2();s.draws[0]="[]";},"列表无效：\"draws\"");
 refused(bad,[](Spec& s){s=v2();s.edit=[](std::string& j){replaceIn(j,"\"bones\":[\"BoneA\"]","\"bones\":[\"BoneA\"],\"parents\":[0]");};},"父骨骼编号超出范围");
 refused(bad,[](Spec& s){s.edit=[](std::string& j){replaceIn(j,"\"name\":\"Part0\"","\"name\":\"../x\"");};},"部件名称无效");
 refused(bad,[](Spec& s){s.edit=[](std::string& j){replaceIn(j,"\"bones\":[\"BoneA\"]","\"bones\":[\"BoneA\",\"BoneB\"]");};},"列表无效：\"bones\"");
 refused(bad,[](Spec& s){s.withTarget("{\"renderer\":\"Body\",\"vertices\":0,\"submeshes\":1,\"bones\":1}");},"超出范围：\"vertices\"");
 {Spec s;fixture::writeModel(bad,s);write(bad+"/model.bin","short");rejects([&]{loadModelFile(bad);});std::filesystem::remove(bad+"/model.bin");rejects([&]{loadModelFile(bad);});}
 // ---- learned.json and the skeleton library round-trip through the native writers
 {Learned l;l.id=10000107;Fingerprint fp{"Body","Avatar_Body",23521,3,142};l.targets["Part0"]=fp;auto back=learnedOf(JsonParser(learnedJson(l)).parse());
  assert(back.id==10000107&&back.targets.at("Part0").vertices==23521&&back.targets.at("Part0").mesh=="Avatar_Body"&&matches(back.targets.at("Part0"),fp));
  rejects([]{learnedOf(JsonParser("{\"format\":\"gibox-learned\",\"targets\":{\"../x\":{}}}").parse());});rejects([]{learnedOf(JsonParser("{\"format\":\"x\"}").parse());});
  write(root+"/learned.json","{broken");assert(readLearned(root).targets.empty());}
 {SkeletonRenderer r;r.name="Body";r.target={"Body","Avatar_Body",3,1,2};r.bones={"Root","Spine\"1"};r.parents={-1,0};r.bindposes=Bytes(128);for(int b=0;b<2;b++)for(int i=0;i<4;i++)floatAt(r.bindposes,b*64+i*20,1);floatAt(r.bindposes,0,1.f/3);
  auto j=JsonParser(skeletonJson(10000107,"Scene/Avatar_Girl_Catalyst_Citlali",{r})).parse();auto& x=j.at("renderers").array.at(0);
  assert(j.at("format").string=="gibox-skeleton"&&j.at("id").number==10000107&&j.at("root").string.find("Citlali")!=std::string::npos&&x.at("bones").array[1].string=="Spine\"1"&&x.at("parents").array[0].number==-1);
  assert(float(x.at("bindposes").array[0].number)==1.f/3&&x.at("bindposes").array.size()==32&&fingerprintOf(x.at("target")).bones==2);
  auto good=r;r.parents={1,0};rejects([&]{skeletonJson(10000107,"",{r});});
  r=good;floatAt(r.bindposes,0,std::numeric_limits<float>::quiet_NaN());rejects([&]{skeletonJson(10000107,"",{r});});
  r=good;r.bindposes=Bytes(128);rejects([&]{skeletonJson(10000107,"",{r});});
  r=good;r.target.bones=3;rejects([&]{skeletonJson(10000107,"",{r});});
  r=good;r.parents.pop_back();rejects([&]{skeletonJson(10000107,"",{r});});}
 assert(crc32(reinterpret_cast<const uint8_t*>("123456789"),9)==0xcbf43926u);
 // ---- shared building blocks
 assert(config(" 10000107\n")==10000107);rejects([]{config("10000107 evil");});
 Bytes bind(64);for(int i=0;i<4;i++)floatAt(bind,i*20,1);auto mapping=mapBones({"Bone_A"},{"bonea"},bind,bind,{0}).target;assert(mapping[0]==0);rejects([&]{mapBones({"Bone_A"},{"bonea","Bone-A"},bind,Bytes(128),{0});});auto changed=bind;floatAt(changed,0,2);rejects([&]{mapBones({"Bone_A"},{"bonea"},bind,changed,{0});});
 // Bone matching in tiers: an exact name wins over a looser one; same names are told apart by their ancestors;
 // a helper bone the target lacks hands its weight to its nearest matching ancestor; a body bone never does.
 {auto binds=[&](size_t n){Bytes b;for(size_t i=0;i<n;i++)b.insert(b.end(),bind.begin(),bind.end());return b;};auto why=[&](auto f){std::string m;try{f();}catch(const std::exception& e){m=e.what();}return m;};
  assert(mapBones({"Bone A"},{"bone_a","Bone A"},bind,binds(2),{0}).target[0]==1);
  std::vector<std::string> src{"Root","L","Tip","R","Tip"},dst{"Root","R","Tip","L","Tip"};std::vector<int> sp{-1,0,1,0,3},dp{-1,0,1,0,3};
  auto m=mapBones(src,dst,binds(5),binds(5),{2,4},sp,dp);assert(m.target[2]==4&&m.target[4]==2&&m.moved.empty());
  assert(why([&]{mapBones(src,dst,binds(5),binds(5),{2});}).find("骨骼名称有歧义：Tip")==0);
  std::vector<std::string> hs{"Bip001 Head","+HairBack01","+HairBack02"};std::vector<int> hp{-1,0,1};
  auto h=mapBones(hs,{"Bip001 Head"},binds(3),bind,{0,2},hp,{-1});assert(h.target[2]==0&&h.moved.size()==1&&h.moved[0].first==2);
  assert(why([&]{mapBones({"Bip001 Head","Bip001 L Hand"},{"Bip001 Head"},binds(2),bind,{1},{-1,0},{-1});}).find("找不到骨骼：Bip001 L Hand")==0);
  assert(why([&]{mapBones(hs,{"Bip001 Head"},binds(3),bind,{2});}).find("找不到骨骼：+HairBack02")==0);}
 // Weights after mapping: two source bones that became one target bone are added together; largest first; sum 1.
 {Skin s{Bytes(32),{0,1,2}};floatAt(s.data,0,.2f);floatAt(s.data,4,.5f);floatAt(s.data,8,.3f);put32(s.data.data()+16,0);put32(s.data.data()+20,1);put32(s.data.data()+24,2);
  remap(s,{3,5,3});assert(f32(s.data.data())==.5f&&u32(s.data.data()+16)==3&&f32(s.data.data()+4)==.5f&&u32(s.data.data()+20)==5&&f32(s.data.data()+8)==0&&f32(s.data.data()+12)==0);}
 {Skin s{Bytes(32),{0}};floatAt(s.data,0,1);remap(s,mapping);assert(u32(s.data.data()+16)==0);put32(s.data.data()+16,5);rejects([&]{remap(s,mapping);});}
 auto j=JsonParser("{\"enabled\":true,\"selected\":[\"\\u6a21\\u578b\",\"\\ud83d\\ude00\"],\"cycle\":2}").parse();assert(j.at("selected").array[0].string=="模型");assert(j.at("cycle").number==2);rejects([]{JsonParser("{\"a\":1,\"a\":2}").parse();});rejects([]{JsonParser("[01]").parse();});rejects([]{JsonParser("\"\\ud800\"").parse();});
 Bytes note(32);put32(note.data(),4);put32(note.data()+4,16);put32(note.data()+8,3);put32(note.data()+12,0x00554e47);for(int i=0;i<16;i++)note[16+i]=i;Elf64_Phdr ph{};ph.p_type=PT_NOTE;ph.p_memsz=note.size();auto id=loadedBuildId(reinterpret_cast<Ptr>(note.data()),&ph,1,sizeof(ph));assert(id=="000102030405060708090a0b0c0d0e0f"&&id!=abi::buildId);ph.p_memsz=16;rejects([&]{loadedBuildId(reinterpret_cast<Ptr>(note.data()),&ph,1,sizeof(ph));});
 Bytes dds(136);put32(dds.data(),0x20534444);put32(dds.data()+4,124);put32(dds.data()+12,3);put32(dds.data()+16,3);put32(dds.data()+76,32);put32(dds.data()+80,4);put32(dds.data()+84,0x31545844);dds[128]=0;dds[129]=0xf8;auto tex=decodeDds(dds);assert(tex.w==3&&tex.h==3&&tex.pixels.size()==36&&tex.pixels[0]==255&&tex.pixels[3]==255);dds.pop_back();rejects([&]{decodeDds(dds);});
 {Bytes source(148);auto set=[&](size_t at,uint32_t value){put32(source.data()+at,value);};
  set(0,0x20534444);set(4,124);set(12,2);set(16,2);set(28,1);set(76,32);set(80,4);set(84,0x30315844);
  set(128,29);set(132,3);set(140,1);
  const Bytes base{0,0,0,0,255,255,255,0,0,0,0,255,255,255,255,255};
  source.insert(source.end(),base.begin(),base.end());
  auto srgb=decodeModelDds(source,true);assert(srgb.color==TextureColor::Srgb&&!srgb.linear(true)&&srgb.mips==2);
  assert(std::equal(base.begin(),base.end(),srgb.pixels.begin())&&Bytes(srgb.pixels.begin()+16,srgb.pixels.end())==Bytes({188,188,188,128}));
  auto forced=decodeModelDds(source,false,TextureColor::Linear);assert(forced.linear(false)&&forced.pixels[16]==128&&forced.pixels[19]==128);
  set(128,28);auto linear=decodeModelDds(source,false);assert(linear.linear(false)&&Bytes(linear.pixels.begin()+16,linear.pixels.end())==Bytes({128,128,128,128}));
  set(28,2);source.insert(source.end(),{6,18,47,23});auto authored=decodeModelDds(source,false);
  assert(Bytes(authored.pixels.begin()+16,authored.pixels.end())==Bytes({6,18,47,23}));
  flipRows(authored);assert(authored.pixels[3]==255&&authored.pixels[11]==0&&authored.pixels.back()==23);
  auto ref=detail::textureRef(JsonParser(R"({"width":2,"height":2,"mips":2,"colorSpace":"linear","data":[0,20]})").parse(),20,"mip");
  assert(ref.mips==2&&ref.linear(false)&&ref.decoded(authored.pixels).mips==2);
  source.pop_back();rejects([&]{decodeModelDds(source,false);});
 }
 {Bytes source(148+16);auto set=[&](size_t at,uint32_t value){put32(source.data()+at,value);};
  set(0,0x20534444);set(4,124);set(12,3);set(16,4);set(28,2);set(76,32);set(80,4);set(84,0x30315844);
  set(128,72);set(132,3);set(140,1);source[149]=0xf8;source[157]=0x07;
  auto packed=packBlockDds(source);
  auto full=decodeGpuDds(source,TextureColor::Role);
  assert(full&&full->w==4&&full->h==3&&full->mips==2&&full->color==TextureColor::Srgb&&
         full->pixels.size()==textureBytes(4,3,2));
  assert(textureBytes(7,7,3,TextureStorage::Astc6x6)==96);
  assert(packed&&packed->storage==TextureStorage::BC1&&packed->color==TextureColor::Srgb&&packed->mips==2);
  assert(packed->pixels==Bytes(source.begin()+148,source.end()));
  source.pop_back();rejects([&]{packBlockDds(source);});
 }
 // The App's DDS decode returns at most 1024 a side, halved as ModelConverter.texture / TextureMod halve in Java: 2x2
 // box average, an odd last row or column dropped, the halving repeated while either side is over.
 {Texture big{5,3,Bytes(5*3*4)};for(size_t i=0;i<big.pixels.size();i++)big.pixels[i]=uint8_t(i*7);auto s1=shrinkTexture(big,2);
  assert(s1.w==2&&s1.h==1&&s1.pixels.size()==8);for(unsigned i=0;i<2;i++)for(unsigned c=0;c<4;c++){unsigned sum=0;for(unsigned y=0;y<2;y++)for(unsigned x=0;x<2;x++)sum+=big.pixels[((y*5)+i*2+x)*4+c];assert(s1.pixels[i*4+c]==uint8_t(sum/4));}
  auto same=shrinkTexture(big,8);assert(same.w==5&&same.h==3&&same.pixels==big.pixels);
  Texture tall{2,2048,Bytes(2*2048*4,9)};auto s2=shrinkTexture(tall,1024);assert(s2.w==1&&s2.h==1024&&s2.pixels==Bytes(1024*4,9));}
 Fingerprint t{"Body","Avatar_Body_LOD1",23521,3,142},live{"Body","avatar_body (Clone)",23521,3,142};assert(matches(t,live)&&fingerprintOf(JsonParser(fingerprintJson(t)).parse()).mesh==t.mesh);
 assert(lowerLod("Body_LOD3")&&lowerLod("body_lod1 (Clone)")&&lowerLod("Body_LOD12 Instance")&&!lowerLod("Body")&&!lowerLod("Body_LOD0")&&!lowerLod("Body_LOD")&&!lowerLod("Body_LODx")&&!lowerLod("Lod1_Body"));
 live.mesh="avatar_body Instance";assert(matches(t,live));live.vertices++;assert(!matches(t,live));live.vertices--;live.mesh="Avatar_Face";assert(!matches(t,live));
 // Texture positions without pixels; readTextures fetches only the named materials, and refuses another conversion.
 {Spec lz;lz.textures=true;lz.extraMaterials=2;fixture::writeModel(root+"/lazy",lz);auto m=loadModelFile(root+"/lazy",false);
  assert(m->materials.size()==3&&!m->materials.at("Material0").main&&m->materials.at("Material0").mainRef.present()&&m->materials.at("Material0").lightRef.present()&&!m->materials.at("Material1").lightRef.present());
  readTextures(root+"/lazy",m->generation,m->blobSize,m->materials,{"Material2"});
  assert(!m->materials.at("Material0").loaded()&&!m->materials.at("Material1").loaded()&&m->materials.at("Material2").main->pixels==Bytes(4,2));
  readTextures(root+"/lazy",m->generation,m->blobSize,m->materials,{"Material0"});assert(m->materials.at("Material0").main->pixels==Bytes(4,255)&&m->materials.at("Material0").light);
  auto full=loadModelFile(root+"/lazy");assert(full->materials.at("Material1").main->pixels==Bytes(4,1));
  auto again=loadModelFile(root+"/lazy",false);fixture::writeModel(root+"/lazy",lz.gen("2"));bool refused=false;
  try{readTextures(root+"/lazy",again->generation,again->blobSize,again->materials,{"Material1"});}catch(const std::exception& ex){refused=std::string(ex.what()).find("model.json 已变化")!=std::string::npos;}assert(refused);
  Assignment a;std::vector<PartFile> none;assert(materialsDrawn(m->parts,a)==std::set<std::string>{"Material0"}&&materialsDrawn(none,a).empty());}
 // Submeshes from the draws in effect (mergeDraws): neighbours with the same row share one, their ranges joined in draw
 // order; a draw the assignment hides between them is not drawn; ranges continuing each other become one range.
 {Material a{"A",0},a1{"A",1},b{"B",0};Bytes idx=fixture::words32({0,1,2,3,4,5,6,7,8,9,10,11});
  When mid;mid.vars={"$mid"};mid.allow={{1}};std::vector<DrawSpec> ds={{{0,3},a,{}},{{3,3},a,mid},{{6,6},a,{}}};std::vector<Submesh> subs;std::vector<Material> rows;
  activeDraws(ds,Assignment{{"$mid",0}},subs,rows);auto m=mergeDraws(subs,rows,true);
  assert(m.size()==1&&m[0].row.name=="A"&&m[0].ranges.size()==2&&m[0].count==9&&joinedIndices(idx,m[0])==fixture::words32({0,1,2,6,7,8,9,10,11}));
  activeDraws(ds,Assignment{{"$mid",1}},subs,rows);m=mergeDraws(subs,rows,true);
  assert(m.size()==1&&m[0].ranges.size()==1&&m[0].ranges[0].start==0&&m[0].ranges[0].count==12&&joinedIndices(idx,m[0])==idx);
  m=mergeDraws(subs,rows,false);assert(m.size()==3&&m[1].ranges[0].start==3&&m[1].count==3);           // not merged: every draw
  assert(mergeDraws({{0,3},{3,3},{6,3}},{a,b,a},true).size()==3);                                      // A B A: no draw moves
  assert(mergeDraws({{0,3},{3,3}},{a,a1},true).size()==2);                                             // another slot
  m=mergeDraws({{6,3},{0,3}},{a,a},true);assert(m.size()==1&&joinedIndices(idx,m[0])==fixture::words32({6,7,8,0,1,2}));   // draw order, not buffer order
  m=mergeDraws({{0,0},{3,3}},{a,a},true);assert(m.size()==1&&m[0].ranges.size()==1&&m[0].ranges[0].start==3&&m[0].count==3);
  activeDraws({{{0,3},a,mid}},Assignment{{"$mid",0}},subs,rows);m=mergeDraws(subs,rows,true);assert(m.size()==1&&m[0].count==0&&joinedIndices(idx,m[0]).empty());   // nothing drawn
  rejects([&]{joinedIndices(idx,MergedDraw{a,{{9,6}},6});});rejects([&]{mergeDraws({{0,3}},{},true);});}
 // Texture swaps ("textures"): a material of its own onto a game renderer; always among the materials an assignment needs.
 {auto swaps=[](const std::string& list){return [list](Spec& x){x.textures=true;x.extraMaterials=1;x.edit=[list](std::string& j){replaceIn(j,",\"parts\":[",",\"textures\":"+list+",\"parts\":[");};};};
  Spec ok;swaps("[{\"renderer\":\"Face\",\"material\":\"Material1\"}]")(ok);fixture::writeModel(root+"/swap",ok);auto m=loadModelFile(root+"/swap",false);Assignment a;
  assert(m->swaps.size()==1&&m->swaps[0].renderer=="Face"&&m->swaps[0].material=="Material1"&&!materialsDrawn(m->parts,a).count("Material1")&&materialsNeeded(*m,a).count("Material1")&&materialsNeeded(*m,a).count("Material0"));
  refused(root+"/swap-unknown",swaps("[{\"renderer\":\"Face\",\"material\":\"Material9\"}]"),"贴图替换的材质无效");
  refused(root+"/swap-twice",swaps("[{\"renderer\":\"Face\",\"material\":\"Material1\"},{\"renderer\":\"Face\",\"material\":\"Material0\"}]"),"贴图替换的渲染器重复");
  refused(root+"/swap-name",swaps("[{\"renderer\":\"Face/..\",\"material\":\"Material1\"}]"),"贴图替换的渲染器");
  // model.json "logic": animation models only, files inside logic/, reads of known draws, one record per frame.
  auto logicRefused=[&](const std::string& name,Spec spec,const char* why){std::filesystem::create_directories(root+"/"+name+"/logic");write(root+"/"+name+"/logic/0.ini",std::string(fixture::logicIni));
   std::string message;fixture::writeModel(root+"/"+name,spec);try{loadModelFile(root+"/"+name);}catch(const std::exception& ex){message=ex.what();}
   if(message.find(why)==std::string::npos){std::cerr<<"expected \""<<why<<"\", got \""<<message<<"\"\n";assert(false);}};
  auto ibs=std::vector<std::string>{"file:a.ib","file:b.ib","file:c.ib"};
  logicRefused("logic-static",fixture::withLogic(Spec(),fixture::logicJson(ibs)),"logic：仅用于动画或款式模型");
  logicRefused("logic-path",fixture::withLogic(fixture::animated(),fixture::logicJson(ibs,"logic/../x.ini")),"logic：文件名无效");
  logicRefused("logic-missing",fixture::withLogic(fixture::animated(),fixture::logicJson(ibs,"logic/7.ini")),"无法读取");
  logicRefused("logic-pass",fixture::withLogic(fixture::animated(),fixture::logicJson(ibs,"logic/0.ini","Skin")),"logic：字段无效：Part ib");
  logicRefused("logic-frames",fixture::withLogic(fixture::animated(),fixture::logicJson({"file:a.ib","file:b.ib"})),"列表无效：\"frames\"");
  // present-sequence (the rehearsal's order): frames by index, the sequence played one step per Present, then from loop.
  {auto sequenced=[](const std::string& tail){Spec s=fixture::animated();auto inner=s.edit;s.edit=[inner,tail](std::string& t){inner(t);
     auto m=JsonParser(t).parse();auto& an=m.object["animation"].object;for(auto k:{"variable","first","last","step","initial","counter","period","counterStep"})an.erase(k);
     an["kind"].string="present-sequence";for(auto& kv:JsonParser("{"+tail+"}").parse().object)an[kv.first]=kv.second;t=fixture::jsonText(m);};return s;};
   fixture::writeModel(root+"/sequence",sequenced("\"sequence\":[0,1,2,1],\"loop\":1"));auto m=loadModelFile(root+"/sequence");assert(m->animation.sequenced&&m->animation.sequence.size()==4&&m->animation.loop==1);
   FrameLoop loop(m->animation);loop.tick(0);std::vector<size_t> shown{loop.current};for(uint32_t t=1;t<=7;t++){loop.tick(t);shown.push_back(loop.current);}
   assert((shown==std::vector<size_t>{0,1,2,1,1,2,1,1}));loop.showFrom(2);assert(loop.current==2&&loop.step==2);
   refused(root+"/sequence-range",[&](Spec& s){s=sequenced("\"sequence\":[0,3],\"loop\":0");},"超出范围：动画序列");
   refused(root+"/sequence-loop",[&](Spec& s){s=sequenced("\"sequence\":[0,1],\"loop\":2");},"超出范围：\"loop\"");}
  logicRefused("logic-key",fixture::withLogic(fixture::animated(),[&]{auto j=fixture::logicJson(ibs);j.insert(j.rfind('}'),",\"keys\":[{\"file\":0,\"section\":\"KeyA\",\"type\":\"press\"}]");return j;}()),"logic：按键类型无效：press");
  // A drawindexed of 0 indices before the part's real draw (BarbaraCelestialRose), or draws after ib = null
  // (NahidaPoS): they draw nothing, the converter does not record them, and the driver's selection must not either.
  {LogicSpec z;z.mainNs="Mods\\Z\\a.ini";z.files.push_back({z.mainNs,"logic/0.ini","[Constants]\nglobal $look = 0\n[TextureOverridePart]\nhash = aaaa0001\nhandling = skip\nib = ResourceL0\nif $look == 2\n ib = null\nendif\ndrawindexed = 0, 0, 0\ndrawindexed = 3, 0, 0\nif $look == 1\n ib = ResourceL1\n drawindexed = 0, 0, 0\nendif\n[ResourceL0]\nfilename = l0.ib\n[ResourceL1]\nfilename = l1.ib\n"});
   z.resources["resource\\mods\\z\\a.ini\\l0"]="file:l0.ib";z.resources["resource\\mods\\z\\a.ini\\l1"]="file:l1.ib";
   z.choices.push_back({{"Part",fixture::logicDraw("file:l0.ib","count=3;start=0;base=0;")}});z.assignments.push_back({{"$look",0}});
   z.choices.push_back({{"Part",fixture::logicDraw("file:l0.ib","count=3;start=0;base=0;")}});z.assignments.push_back({{"$look",1}});   // the second 0 draw adds nothing
   z.choices.push_back({{"Part","hidden"}});z.assignments.push_back({{"$look",2}});   // ib = null: the draws issued after it draw nothing (NahidaPoS outfit 1)
   LogicSpec::Pass pass;pass.name="Part";pass.bindings["ib"]=0xaaaa0001u;pass.checks={"ib"};z.passes.push_back(pass);
   for(auto& f:logicFields())z.parts["Part"].push_back({f,"Part",f=="ib"||f.rfind("ps-",0)==0?f:std::string("vb0")});
   LogicDriver d(z);assert(d.frame()==0&&d.signature("Part")==fixture::logicDraw("file:l0.ib","count=3;start=0;base=0;"));
   assert(d.set("$look",1));d.reselect();assert(d.frame()==0&&d.stats.misses==0);
   assert(d.set("$look",2));d.reselect();assert(d.frame()==2&&d.signature("Part")=="hidden"&&d.stats.misses==0);}
  // Keys through the driver: a namespaced [Key], its conditions (one per cycle preset, as upstream), its run list's pre (on) and post (off), two presses
  // before one Present both dispatched in order; persist values by full name, restored into a new driver.
  {LogicSpec k;k.mainNs="Mods\\K\\a.ini";k.files.push_back({k.mainNs,"logic/0.ini","[Constants]\nglobal persist $look = 0\nglobal $armed = 1\n[KeyLook]\nkey = VK_UP\ntype = cycle\ncondition = $armed == 1, $armed == 1, $armed == 1\n$look = 0,1,2\n"
    "[KeyStep]\nkey = VK_DOWN\ntype = toggle\nrun = CommandListStep\n[CommandListStep]\npre $look = 2\npost $look = 0\n"
    "[TextureOverridePart]\nhash = aaaa0001\nhandling = skip\nif $look == 0\n ib = ResourceL0\nelif $look == 1\n ib = ResourceL1\nelse\n ib = ResourceL2\nendif\ndrawindexed = auto\n[ResourceL0]\nfilename = l0.ib\n[ResourceL1]\nfilename = l1.ib\n[ResourceL2]\nfilename = l2.ib\n"});
   for(int i=0;i<3;i++){k.resources["resource\\mods\\k\\a.ini\\l"+std::to_string(i)]="file:l"+std::to_string(i)+".ib";k.choices.push_back({{"Part",fixture::logicDraw("file:l"+std::to_string(i)+".ib")}});k.assignments.push_back({{"$look",i}});}
   LogicSpec::Pass pass;pass.name="Part";pass.bindings["ib"]=0xaaaa0001u;pass.checks={"ib"};k.passes.push_back(pass);
   for(auto& f:logicFields())k.parts["Part"].push_back({f,"Part",f=="ib"||f.rfind("ps-",0)==0?f:std::string("vb0")});
   k.keys={{0,"KeyLook","cycle"},{0,"KeyStep","toggle"}};LogicSpec::Key wrong{0,"KeyLook","toggle"},none{0,"KeyNone","cycle"},other{1,"KeyLook","cycle"};
   LogicDriver d(k);d.tick(0,0);assert(d.frame()==0&&!d.press(wrong)&&!d.press(none)&&!d.press(other));
   assert(d.press(k.keys[0])&&d.press(k.keys[0])&&d.frame()==0);d.tick(1,1/60.0);assert(d.frame()==2&&d.stats.keys==2);   // 0 -> 1 -> 2 in one Present
   assert(d.press(k.keys[1]));d.tick(2,2/60.0);assert(d.frame()==2);assert(d.press(k.keys[1]));d.tick(3,3/60.0);assert(d.frame()==0);   // pre, then post
   assert(d.set("$armed",0));assert(d.press(k.keys[0]));d.tick(4,4/60.0);assert(d.frame()==0);   // condition not met
   assert(d.set("$armed",1));assert(d.press(k.keys[0]));d.tick(5,5/60.0);assert(d.frame()==1&&d.persistChanged()&&!d.persistChanged());
   auto saved=d.persistent();assert(saved.size()==1&&saved.at("$\\mods\\k\\a.ini\\look")==1);
   saved["$\\mods\\k\\a.ini\\armed"]=0;   // not persist: ignored, as upstream ignores it in d3dx_user.ini
   LogicDriver back(k,saved);assert(back.frame()==1&&back.restoredCount()==1&&back.restoredVar("$look")&&!back.restoredVar("$armed")&&!back.persistChanged());
   assert(back.press(k.keys[0]));back.tick(0,0);assert(back.frame()==1);back.tick(1,1/60.0);assert(back.frame()==2);   // no Present on the first tick; smart cycle goes on from the restored 1
   // Conditional cycles must be stepped through the original key.
   using In=LogicDriver::KeyInput;
   assert(!back.input(k.keys[0],In::Select,0));assert(back.press(k.keys[0]));back.tick(2,2/60.0);assert(back.frame()==0&&back.keyStates()[0].current==0&&back.keyStates()[0].name=="KeyLook");
   assert(!back.input(k.keys[0],In::Select,3)&&!back.input(k.keys[1],In::Select,0)&&!back.input(k.keys[0],In::Back)&&!back.input(k.keys[0],In::HoldDown));
   assert(back.set("$armed",0));assert(back.press(k.keys[0]));back.tick(3,3/60.0);assert(back.frame()==0);
   assert(back.set("$armed",1));assert(back.press(k.keys[0]));assert(back.press(k.keys[0]));back.tick(4,4/60.0);assert(back.frame()==2&&back.keyStates()[0].current==2&&!back.keyStates()[1].active);}
  {LogicSpec k;k.mainNs="Mods\\Controls\\main.ini";
   k.files={{k.mainNs,"logic/0.ini","[Constants]\nglobal $ready = 1\nglobal $switch = 0\nglobal $hint = 0\n"
     "[KeyGate]\nkey = F6\ntype = cycle\ncondition = $ready\n$switch = 0,1\n$hint = 0\n"
     "[KeyNotify]\nkey = G\ncondition = $ready && $switch == 1\n$hint = 1\n"}};
   k.keys={{0,"KeyGate","cycle"},{0,"KeyNotify","activate"}};
   LogicDriver d(k);d.tick(0,0);using In=LogicDriver::KeyInput;
   assert(d.input(k.keys[0],In::Select,1));d.tick(1,0.01);
   assert(d.press(k.keys[1]));d.tick(2,0.02);
   assert(d.keyStates()[1].matches&&d.keyStates()[0].current==1);
   assert(d.input(k.keys[0],In::Select,0));d.tick(3,0.03);
   assert(!d.keyStates()[1].matches&&d.keyStates()[0].current==0);
  }
  {LogicSpec k;k.mainNs="Mods\\Guard\\main.ini";
   k.files={{k.mainNs,"logic/0.ini","[Constants]\nglobal $enabled = 0\nglobal $a = 0\nglobal $b = 3\n"
     "[KeyColors]\nkey = J\ntype = cycle\ncondition = $enabled == 1\n$a = 0,1,2\n$b = 3,4,5\n"}};
   k.keys={{0,"KeyColors","cycle"}};
   LogicDriver d(k);d.tick(0,0);using In=LogicDriver::KeyInput;
   assert(d.input(k.keys[0],In::Select,2));d.tick(1,1/60.0);assert(d.keyStates()[0].current==0);
   assert(d.set("$enabled",1)&&d.input(k.keys[0],In::Select,2));d.tick(2,2/60.0);assert(d.keyStates()[0].current==2);
   assert(d.set("$enabled",0)&&d.input(k.keys[0],In::Select,0));d.tick(3,3/60.0);assert(d.keyStates()[0].current==2);
  }
  {LogicSpec k;k.mainNs="Mods\\K\\main.ini";
   k.files={{"", "logic/0.ini","[Constants]\nglobal $other = 0\n[KeyLook]\nkey = O\ntype = cycle\n$other = 0,1\n"},
    {k.mainNs,"logic/1.ini","[Constants]\nglobal persist $look = 0\nglobal persist $trim = 2\nglobal $mode = 0\n"
     "[KeyLook]\nkey = H\ntype = cycle\n$look = 0,1,2\n$trim = 2,3,4\n"
     "[KeyMode]\nkey = J\ntype = cycle\n$mode = 0,1\n"
     "[KeyPartial]\nkey = K\ntype = cycle\n$look = 0,1\n$trim = 2,\n"}};
   k.keys={{0,"KeyLook","cycle"},{1,"KeyLook","cycle"},{1,"KeyMode","cycle"},{1,"KeyPartial","cycle"}};
   LogicDriver d(k);d.tick(0,0);using In=LogicDriver::KeyInput;
   assert(!d.input(k.keys[3],In::Select,1));
   assert(d.input(k.keys[1],In::Select,2)&&d.input(k.keys[2],In::Select,1));d.tick(1,1/60.0);
   auto states=d.keyStates();assert(states[0].current==0&&states[1].current==2&&states[2].current==1);
   const auto saved=d.persistent();assert(saved.at("$\\mods\\k\\main.ini\\look")==2&&saved.at("$\\mods\\k\\main.ini\\trim")==4);
   assert(d.set("$look",1)&&d.set("$trim",3)&&d.keyStates()[1].current==1);
   LogicDriver restored(k,saved);assert(restored.keyStates()[1].current==2);
  }
  // A hold key and an activate key (a MOD's own "1 2 3" keys): held and released, pressed; their states.
  {LogicSpec k;k.mainNs="Mods\\H\\a.ini";k.files.push_back({k.mainNs,"logic/0.ini","[Constants]\nglobal $look = 0\n[KeyHold]\nkey = 1\ntype = hold\n$look = 1\n[KeyTwo]\nkey = 2\n$look = 2\n"
    "[TextureOverridePart]\nhash = aaaa0001\nhandling = skip\nif $look == 0\n ib = ResourceL0\nelif $look == 1\n ib = ResourceL1\nelse\n ib = ResourceL2\nendif\ndrawindexed = auto\n[ResourceL0]\nfilename = l0.ib\n[ResourceL1]\nfilename = l1.ib\n[ResourceL2]\nfilename = l2.ib\n"});
   for(int i=0;i<3;i++){k.resources["resource\\mods\\h\\a.ini\\l"+std::to_string(i)]="file:l"+std::to_string(i)+".ib";k.choices.push_back({{"Part",fixture::logicDraw("file:l"+std::to_string(i)+".ib")}});k.assignments.push_back({{"$look",i}});}
   LogicSpec::Pass pass;pass.name="Part";pass.bindings["ib"]=0xaaaa0001u;pass.checks={"ib"};k.passes.push_back(pass);
   for(auto& f:logicFields())k.parts["Part"].push_back({f,"Part",f=="ib"||f.rfind("ps-",0)==0?f:std::string("vb0")});
   k.keys={{0,"KeyHold","hold"},{0,"KeyTwo","activate"}};using In=LogicDriver::KeyInput;
   LogicDriver d(k);d.tick(0,0);assert(!d.press(k.keys[0])&&!d.input(k.keys[1],In::HoldDown));
   assert(d.input(k.keys[0],In::HoldDown));d.tick(1,1/60.0);assert(d.frame()==1&&d.keyStates()[0].active&&d.keyStates()[0].matches);
   assert(d.input(k.keys[0],In::HoldUp));d.tick(2,2/60.0);assert(d.frame()==0&&!d.keyStates()[0].active);
   assert(!d.keyStates()[1].matches&&d.press(k.keys[1]));d.tick(3,3/60.0);assert(d.frame()==2&&d.keyStates()[1].matches);}
  {fixture::writeLogicModel(root+"/logic-ok",fixture::withLogic(fixture::animated(),fixture::logicJson(ibs)));auto m=loadModelFile(root+"/logic-ok");
   assert(m->logic.present()&&m->logic.files[0].text==fixture::logicIni&&m->logic.passes[0].bindings.at("ib")==0xaaaa0001u&&m->logic.choices.size()==3);
   LogicDriver d(m->logic);assert(d.frame()==0&&d.signature("Part")==fixture::logicSignature("file:a.ib"));
   FrameLoop loop(m->animation);loop.tick(0);d.tick(0,0);for(uint32_t t=1;t<=12;t++){loop.tick(t);d.tick(t,t/60.0);assert(d.frame()==int(loop.current));}}
  // Signature 2: what a part's draws select, matched to prebuilt frames by resource identity, range, order and state.
  {const std::string cycle="[Constants]\nglobal $frame = 0\nglobal $counter = 0\nglobal $n = 6\n[Present]\nif $counter % 0.5 == 0\n if $frame < 2\n  $frame = $frame + 1\n else\n  $frame = 0\n endif\nendif\npost $counter = $counter + 1\n";
   // inis: (namespace, text); resources / passes / fields: JSON; frames: per frame, part -> signature.
   auto model=[&](const std::string& name,const std::vector<std::pair<std::string,std::string>>& inis,const std::string& resources,const std::string& passes,const std::string& fields,const std::vector<std::map<std::string,std::string>>& frames){
    std::string dir=root+"/"+name,files,fr;std::filesystem::create_directories(dir+"/logic");
    for(size_t i=0;i<inis.size();i++){write(dir+"/logic/"+std::to_string(i)+".ini",inis[i].second);files+=(i?",":"")+std::string("{\"namespace\":")+quote(inis[i].first)+",\"file\":\"logic/"+std::to_string(i)+".ini\"}";}
    for(size_t i=0;i<frames.size();i++){std::string d;for(auto& kv:frames[i])d+=(d.empty()?"":",")+quote(kv.first)+":"+quote(kv.second);fr+=(i?",":"")+std::string("{\"value\":")+std::to_string(i)+",\"draws\":{"+d+"}}";}
    fixture::writeModel(dir,fixture::withLogic(fixture::animated(),"{\"signature\":2,\"main\":"+quote(inis[0].first)+",\"files\":["+files+"],\"resources\":"+resources+",\"passes\":"+passes+",\"fields\":"+fields+",\"frames\":["+fr+"]}"));
    return loadModelFile(dir);};
   auto own=[](const std::string& part){std::string f;for(std::string x:{"ib","position","blend","texcoord","ps-t0","ps-t1","ps-t2"})f+=(f.empty()?"":",")+("\""+x+"\":[\""+part+"\",\""+(x=="ib"||x.rfind("ps-",0)==0?x:std::string("vb0"))+"\"]");return "{"+f+"}";};
   auto pass=[](const std::string& part,const std::string& hash){return "{\"name\":\""+part+"\",\"bindings\":{\"ib\":\""+hash+"\"},\"checks\":[\"ib\"]}";};
   auto follows=[&](LogicDriver& d,const ms::AnimationSpec& a){FrameLoop loop(a);loop.tick(0);d.tick(0,0);if(d.frame()!=0)return false;for(uint32_t t=1;t<=9;t++){loop.tick(t);d.tick(t,t/60.0);if(d.frame()!=int(loop.current))return false;}return true;};
   // The same [ResourceA] name in two INIs: each binding is its own file's, by namespace.
   auto two=model("logic-namespaces",{{"Mods\\Two\\a.ini",cycle+"[TextureOverridePart]\nhash = aaaa0001\nhandling = skip\nib = ResourceA\ndrawindexed = auto\n[ResourceA]\nfilename = a.ib\n"},
     {"Mods\\Two\\b.ini","[TextureOverrideOther]\nhash = bbbb0001\nhandling = skip\nib = ResourceA\ndrawindexed = auto\n[ResourceA]\nfilename = other.ib\n"}},
    "{\"resource\\\\mods\\\\two\\\\a.ini\\\\a\":\"file:a.ib\",\"resource\\\\mods\\\\two\\\\b.ini\\\\a\":\"file:other.ib\"}","["+pass("Part","aaaa0001")+","+pass("Other","bbbb0001")+"]",
    "{\"Part\":"+own("Part")+",\"Other\":"+own("Other")+"}",std::vector<std::map<std::string,std::string>>(3,{{"Part",fixture::logicDraw("file:a.ib")},{"Other",fixture::logicDraw("file:other.ib")}}));
   {LogicDriver d(two->logic);assert(d.frame()==0&&d.signature("Other")==fixture::logicDraw("file:other.ib")&&d.unknown.empty());}
   // One part, two drawindexed: their order and ranges count; a draw count read straight from a variable.
   std::string ranges=cycle+"[TextureOverridePart]\nhash = aaaa0001\nhandling = skip\nib = ResourceA\nif $frame == 0\n drawindexed = 3,0,0\n drawindexed = 3,3,0\nelif $frame == 1\n drawindexed = 3,3,0\n drawindexed = 3,0,0\nelse\n drawindexed = $n,0,0\nendif\n[ResourceA]\nfilename = a.ib\n";
   auto r0=fixture::logicDraw("file:a.ib","count=3;start=0;base=0;"),r3=fixture::logicDraw("file:a.ib","count=3;start=3;base=0;"),r6=fixture::logicDraw("file:a.ib","count=6;start=0;base=0;");
   auto table="{\"resource\\\\mods\\\\logic\\\\a.ini\\\\a\":\"file:a.ib\"}";
   auto ordered=model("logic-ranges",{{"Mods\\Logic\\a.ini",ranges}},table,"["+pass("Part","aaaa0001")+"]","{\"Part\":"+own("Part")+"}",{{{"Part",r0+r3}},{{"Part",r3+r0}},{{"Part",r6}}});
   {LogicDriver d(ordered->logic);assert(follows(d,ordered->animation)&&d.stats.misses==0);}
   // Recorded as one order only: the other order is a different selection, not the same draws.
   auto unordered=model("logic-order",{{"Mods\\Logic\\a.ini",ranges}},table,"["+pass("Part","aaaa0001")+"]","{\"Part\":"+own("Part")+"}",{{{"Part",r0+r3}},{{"Part",r0+r3}},{{"Part",r6}}});
   {LogicDriver d(unordered->logic);d.tick(0,0);d.tick(1,1/60.0);assert(d.frame()==0&&d.stats.misses==1&&d.miss.find("当前选中 "+r3+r0)!=std::string::npos);}
   // Hidden (skipped, nothing drawn), the game's own draw, and a replacement are three selections.
   std::string states=cycle+"[TextureOverridePart]\nhash = aaaa0001\nif $frame == 0\n handling = skip\nelif $frame == 2\n handling = skip\n ib = ResourceA\n drawindexed = auto\nendif\n[ResourceA]\nfilename = a.ib\n";
   auto shown=model("logic-states",{{"Mods\\Logic\\a.ini",states}},table,"["+pass("Part","aaaa0001")+"]","{\"Part\":"+own("Part")+"}",{{{"Part","hidden"}},{{"Part","original"}},{{"Part",fixture::logicDraw("file:a.ib")}}});
   {LogicDriver d(shown->logic);assert(follows(d,shown->animation)&&d.stats.misses==0);}
   // An animation whose logic also has an outfit variable: frames were converted with $dress = 0 only, so $dress = 1
   // selects what no frame has; the frame shown stays and the miss says what differs.
   std::string dressed=cycle+"[Constants]\nglobal $dress = 0\n[TextureOverridePart]\nhash = aaaa0001\nhandling = skip\nif $dress == 1\n ib = ResourceB\nelse\n ib = ResourceA\nendif\ndrawindexed = auto\n[ResourceA]\nfilename = a.ib\n[ResourceB]\nfilename = b.ib\n";
   auto both=model("logic-dress",{{"Mods\\Logic\\a.ini",dressed}},"{\"resource\\\\mods\\\\logic\\\\a.ini\\\\a\":\"file:a.ib\",\"resource\\\\mods\\\\logic\\\\a.ini\\\\b\":\"file:b.ib\"}","["+pass("Part","aaaa0001")+"]","{\"Part\":"+own("Part")+"}",
    std::vector<std::map<std::string,std::string>>(3,{{"Part",fixture::logicDraw("file:a.ib")}}));
   {LogicDriver d(both->logic);assert(d.frame()==0&&d.set("$dress",1));d.reselect();assert(d.frame()==0&&d.stats.misses==1&&d.miss.find("当前选中 "+fixture::logicDraw("file:b.ib"))!=std::string::npos);
    // One engine frame is one Present however many renderers ask: the same frame number again does nothing.
    d.tick(10,0.1);d.tick(11,0.2);d.tick(11,0.2);d.tick(11,0.25);assert(d.stats.presents==1);}
   // Logic data of 0.7.34 loads (the model is fine) and is refused by the driver, with the reason.
   fixture::writeModel(root+"/logic-old",fixture::withLogic(fixture::animated(),"{\"files\":[{\"namespace\":\"Mods\\\\Logic\\\\a.ini\",\"file\":\"logic/0.ini\"}],\"passes\":[],\"reads\":{},\"frames\":[]}"));
   auto old=loadModelFile(root+"/logic-old");std::string why;try{LogicDriver d(old->logic);}catch(const std::exception& ex){why=ex.what();}
   assert(old->logic.present()&&why.find("0.7.34 版的 logic 数据")!=std::string::npos);}
  refused(root+"/swap-original",[](Spec& x){x.edit=[](std::string& j){replaceIn(j,",\"parts\":[",",\"textures\":[{\"renderer\":\"Face\",\"material\":\"Material0\"}],\"parts\":[");};},"贴图替换的材质无效");}
 std::filesystem::remove_all(root);
 // The global client's build picks its own table: Unity methods by MethodIndex, the game's fields, the native finds;
 // nothing pending. Another build ID picks nothing.
 // The 3DMigoto backend in one request for many assignments gives what one request per assignment gives, also when a
// draw sets a global ($active) that a later draw reads, and in any order of the assignments.
 {std::string ini="[Constants]\nglobal $active = 0\nglobal $x = 0\n[Present]\npost $active = 0\n[TextureOverrideTex]\nhash = 11111111\n$active = 1\n"
   "[TextureOverrideBody]\nhash = 22222222\nib = ResourceIB\nif $active == 1 && $x == 1\ndrawindexed = 6, 0, 0\nelse\ndrawindexed = 3, 0, 0\nendif\n$x = 2\n[ResourceIB]\nfilename = a.ib\n";
  std::string head="{\"main\":\"m\",\"files\":[{\"namespace\":\"m\",\"text\":"+quote(ini)+"}],\"passes\":[{\"name\":\"skin\",\"bindings\":{\"vb0\":\"11111111\"},\"checks\":[\"vb0\"]},{\"name\":\"Body\",\"bindings\":{\"ib\":\"22222222\"},\"checks\":[\"vb0\",\"vb1\",\"vb2\",\"ib\"],\"call\":{\"first_index\":0}}]";
  auto single=[&](int x){auto r=drawsJson(head+",\"vars\":{\"$x\":"+std::to_string(x)+"}}");assert(r.find("\"ok\":true")!=std::string::npos);return r.substr(r.find("\"passes\""));};
  auto batch=drawsJson(head+",\"assignments\":[{\"$x\":1},{\"$x\":0},{\"$x\":1}]}");assert(batch.find("{\"ok\":true,\"results\":[")==0);
  std::string want="{"+single(1)+",{"+single(0)+",{"+single(1);assert(batch.find(want)!=std::string::npos&&single(1)!=single(0)&&single(1).find("[6,0,0]")!=std::string::npos&&single(0).find("[3,0,0]")!=std::string::npos);}
 // UID hiding: the label with 4+ digits or alone, either colon, any case; not GUID, not short numbers, not other words.
 {auto uid=[](const std::u16string& s){return uid::looksLikeUid(s.data(),int32_t(s.size()));};
  assert(uid(u"UID:123456789")&&uid(u"uid : 1234")&&uid(u"UID\uff1a800000001")&&uid(u"UID:")&&uid(u"Lv.60 UID: 1234567"));
  assert(!uid(u"GUID:12345678")&&!uid(u"UID:123")&&!uid(u"UID 12345678")&&!uid(u"AUID:1234")&&!uid(u"UID:x1234")&&!uid(u"UI")&&!uid(u"Fluid:12345"));}
 {const std::string cnLoading=abi::loadingChecks[0].hex;
  assert(!abi::select("0000")&&abi::at(abi::getMesh)==0x8f4217c&&abi::managerSlot==0x9070);
  assert(abi::select("32f920af1fd831959a440d294fa996a09657afb8")&&std::string(abi::buildId).substr(0,8)=="32f920af");
  assert(abi::at(abi::getMesh)==0x903ef50&&abi::at(abi::manager)==0x157d53a0&&abi::at(abi::nativeAlloc)==0x517af94&&abi::at(abi::receive)==0x9798c6c);
  // The allocator instance, not the storage pointer most calls read: CN's 0x15d92120 and the manager both 0x34200 lower.
  assert(abi::at(abi::uiTextSet)==0x10f32c44&&abi::at(abi::uiTextPopulate)==0x10f335f8&&abi::at(abi::uiVertexClear)==0x10fc44b4&&abi::at(abi::behaviourEnabled)==0xa7eb77c);
  assert(abi::at(abi::componentByName)==0x97a7e00&&abi::at(abi::lodPause)==0x1369a604&&abi::at(abi::lodResume)==0x1369a60c&&abi::at(abi::lodSelfPaused)==0x1369a610&&abi::at(abi::lodCurrent)==0x1369a564);
  assert(abi::at(abi::nativeAllocator)==0x15d5df20&&0x15d92120-abi::at(abi::nativeAllocator)==0x158095a0-abi::at(abi::manager));
  assert(abi::managerSlot==0x90e0&&abi::entityVisual==0xc8&&abi::visualRenderers==0x68&&abi::managerLists.size()==12&&abi::entityIds.front()==0x368);
  assert(*abi::pendingRequired==0&&abi::at(abi::typeObject)==0x43b1bbc&&abi::at(abi::lodBind)-abi::at(abi::meshBones)==0xb3530&&std::string(abi::handoffChecks[2].hex)=="fe4fbfa968ff0590e50304aae403032a");
  // Each newly enabled feature has usable entries; hook checks and the shuffled HUD reference follow the profile.
  for(auto offset:{abi::filterMesh,abi::filterSetMesh,abi::meshInit,abi::loadingStart,abi::loadingDestroy,abi::loadingRender,
      abi::cameraFadeSet,abi::synthesisHudFrame,abi::synthesisClick,abi::synthesisOpen})assert(abi::at(offset)<abi::notFound);
  auto verify=[&](const abi::CodeCheck& c){bool seen=false;for(const auto& expected:abi::globalProfile().checks)if(expected.first==c.rva){assert(std::string(c.hex)==expected.second);seen=true;}assert(seen);};
  verify(abi::cameraFadeCheck);for(const auto& c:abi::loadingChecks)verify(c);for(const auto& c:abi::synthesisChecks)verify(c);
  assert(abi::synthesisHud==0x238&&cnLoading!=abi::loadingChecks[0].hex);
  assert(!abi::select("unknown-build")&&abi::synthesisHud==0x238&&abi::at(abi::loadingStart)<abi::notFound);
  for(bool global:{false,true}){
   const char* id=global?"fb64838841d8e283d2746dda269ef9269838a17f":"4747e8f0e2caf1134bc77e435e18a0580ca09b51";
   assert(abi::select(id)&&std::string(abi::buildId)==id&&!*abi::pendingRequired);
   assert(abi::at(abi::tick)==(global?0x939cc10:0x8c6bb04));
   assert(abi::at(abi::manager)==(global?0x15d04f28:0x15cce5e8));
   assert(abi::managerSlot==(global?0x93e0:0x9200)&&abi::entityVisual==(global?0x30:0x2f0));
   assert(abi::streamingProfileSlot==(global?0xaae0:0xa9d0));
   assert(abi::at(abi::sectorUpdate)==(global?0xb2bc944:0xadf2620));
   assert(abi::at(abi::sectorDecision)==(global?0xb2bc12c:0xadf49d0));
   assert(abi::sector.limit==(global?0x158:0x140)&&abi::sector.state==(global?0x164:0x174));
   assert(abi::sector.distance==(global?0x180:0x178));
   assert(abi::meshData==0x70&&abi::visualRenderers==0x68);
   assert(abi::managerLists.size()==12&&abi::managerIds.size()==5&&abi::entityIds.size()==12);
   assert(abi::at(abi::lodShiftGroup)==(global?0x10f87eec:0x10f325b0));
   assert(abi::at(abi::avatarLodShift)==(global?0xa4ec0a0:0xa928924));
   assert(abi::at(abi::lodAt)==(global?0x1142c964:0x115b89a0));
   assert(abi::at(abi::lodApply)==(global?0x1142c940:0x115b897c));
   assert(abi::at(abi::getMesh)==(global?0x94edaec:0x8dba1a8));
   assert(abi::at(abi::uiTextSet)==(global?0x9e2bb40:0xfb53dd0));
   assert(abi::at(abi::cameraFadeSet)==(global?0x86ec740:0xbdcade8));
   assert(std::string(abi::cameraFadeCheck.hex)=="ffc300d1e80b00fdfe0f00f9f44f02a9");
   assert(abi::synthesisHud==(global?0x340:0x368));
   assert(std::string(abi::synthesisChecks[0].hex)==(global?"fe4fbfa928fd0290087978391f050071":"fe4fbfa9482003f0085963391f050071"));
   assert(std::string(abi::synthesisChecks[2].hex)=="ffc307d1fd7b19a9fc6f1aa9fa671ba9");
   for(auto [key,rva]:abi::table())assert(abi::found(rva)&&!(rva&3)&&abi::at(abi::Offset(key))==rva);
   assert(!abi::select("unknown-build")&&std::string(abi::buildId)==id);
   // A missing legacy entry must neither inherit the previous signature nor be callable.
   assert(!abi::loadingChecks[0].hex&&!abi::found(abi::at(abi::loadingStart)));
   rejects([]{Engine(0).call<void>(abi::loadingStart);});
  }
  assert(abi::select("6d85e3141bcd6b508f3e853bab508cc407278eac"));
  assert(!abi::streamingProfileSlot&&!abi::sector.limit&&!abi::found(abi::at(abi::sectorUpdate))&&!abi::found(abi::at(abi::sectorDecision)));
  assert(abi::meshData==0x48&&std::string(abi::synthesisChecks[2].hex)=="ff4305d1fd7b0fa9fc6f10a9fa6711a9");
  assert(!abi::found(abi::at(abi::avatarLodShift))&&!abi::found(abi::at(abi::lodSet)));
  assert(abi::table().empty()&&abi::synthesisHud==0x4f0&&abi::entityVisual==0x320&&abi::managerSlot==0x9070);
  assert(abi::at(abi::filterMesh)==uintptr_t(abi::filterMesh)&&std::string(abi::loadingChecks[0].hex)==cnLoading);}

 std::cout<<"Native core: PASS (global client build table selected by Build ID; GIBox model format: manifest, model.bin views, CRC-32, value/range/reference checks, variants, on-demand textures, learned.json, skeleton.json; bones, JSON, ELF notes, DDS, targets)\n";
}
