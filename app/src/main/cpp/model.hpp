#pragma once
// GIBox model format, versions 1–4 — GIBox's own model folder, written by the converter (ModelConverter.java) and read here.
// Version 2 gives each draw the variable values it is drawn for ("when") instead of one draw list per combination.
//
//   models/<name>/model.json    manifest: character, parts, materials, variants, and where each array sits in model.bin
//   models/<name>/model.bin     every binary array, each starting on a 16-byte boundary; CRC-32 of the whole file in the manifest
//   models/<name>/learned.json  written by the runtime: meshes identified in the game, the character ID found for a named model
//
// Every count, range and value is checked before anything reaches the engine (limits below). The skeleton library
// (skeletons/<id>/skeleton.json) is written here (skeletonJson) and read by the converter.
#include "core.hpp"
#include "gpu_texture.hpp"
#include "json.hpp"
#include <array>
#include <cstdio>
#include <filesystem>
#include <memory>
namespace ms {
namespace model {
inline constexpr unsigned maxParts=64,maxBones=512,maxVertices=500000,maxIndices=15000000,maxDraws=64,maxSlot=64,maxMaterials=256,maxTexture=4096,maxCombos=32,maxVars=16,maxPartDraws=1024;
inline constexpr uint64_t maxBlob=768ull*1024*1024;
}

inline uint32_t crc32(const uint8_t* p,size_t n,uint32_t crc=0){
 static const auto table=[]{std::array<uint32_t,256> t{};for(uint32_t i=0;i<256;i++){uint32_t c=i;for(int k=0;k<8;k++)c=(c&1)?0xedb88320u^(c>>1):c>>1;t[i]=c;}return t;}();
 crc=~crc;for(size_t i=0;i<n;i++)crc=table[(crc^p[i])&0xff]^(crc>>8);return ~crc;}

// ---------------------------------------------------------------- JSON field access with limits
// Keys are const char*: a std::string temporary in the call would make every returned reference look dangling to GCC.
inline const Json& jfield(const Json& o,const char* k){require(o.type==Json::Object,std::string("读取字段 \"")+k+"\" 时上层不是对象");const auto& v=o.at(k);require(v.type!=Json::Null,std::string("缺少字段 \"")+k+"\"");return v;}
inline std::string jstr(const Json& o,const char* k,size_t maxLen){const auto& v=jfield(o,k);require(v.type==Json::String&&!v.string.empty()&&v.string.size()<=maxLen,std::string("字段无效：\"")+k+"\"");return v.string;}
inline uint64_t jnum(const Json& v,uint64_t lo,uint64_t hi,const std::string& what){require(v.type==Json::Number&&v.number>=0&&std::floor(v.number)==v.number&&v.number<=9007199254740991.,"无效："+what);auto n=uint64_t(v.number);require(n>=lo&&n<=hi,"超出范围："+what);return n;}
inline uint64_t juint(const Json& o,const char* k,uint64_t lo,uint64_t hi){return jnum(jfield(o,k),lo,hi,std::string("\"")+k+"\"");}
inline int jint(const Json& v,const std::string& what){require(v.type==Json::Number&&std::floor(v.number)==v.number&&std::abs(v.number)<=1000000,"无效："+what);return int(v.number);}
inline bool jbool(const Json& o,const char* k,bool fallback){const auto& v=o.at(k);if(v.type==Json::Null)return fallback;require(v.type==Json::Bool,std::string("字段无效：\"")+k+"\"");return v.boolean;}
inline const std::vector<Json>& jarr(const Json& o,const char* k,size_t lo,size_t hi){const auto& v=jfield(o,k);require(v.type==Json::Array&&v.array.size()>=lo&&v.array.size()<=hi,std::string("列表无效：\"")+k+"\"");return v.array;}
inline bool safeName(const std::string& s){return !s.empty()&&s.size()<=64&&s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==s.npos;}
inline bool nameToken(const std::string& s){return s.size()>=3&&s.size()<=40&&s.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789")==s.npos;}
inline std::string jnumber(double v){char b[32];std::snprintf(b,sizeof(b),"%.9g",v);return b;}

// ---------------------------------------------------------------- mesh identity (targets)
inline Fingerprint fingerprintOf(const Json& j){Fingerprint f;require(j.type==Json::Object,"目标网格信息不是对象");f.renderer=jstr(j,"renderer",256);
 const auto& m=j.at("mesh");if(m.type!=Json::Null){require(m.type==Json::String&&m.string.size()<=256,"目标网格名称无效");f.mesh=m.string;}
 f.vertices=unsigned(juint(j,"vertices",1,model::maxVertices));f.submeshes=unsigned(juint(j,"submeshes",1,model::maxDraws));f.bones=unsigned(juint(j,"bones",0,model::maxBones));return f;}
inline std::string fingerprintJson(const Fingerprint& f){return "{\"renderer\":"+quote(f.renderer)+",\"mesh\":"+quote(f.mesh)+",\"vertices\":"+std::to_string(f.vertices)+",\"submeshes\":"+std::to_string(f.submeshes)+",\"bones\":"+std::to_string(f.bones)+"}";}

// ---------------------------------------------------------------- variants
inline const std::vector<int>* valuesOf(const Variants& v,const std::string& n){for(auto& y:v.vars)if(y.first==n)return &y.second;return nullptr;}
// Version 1: "combos" (1–32, each sets every variable) and "default" (an index). Version 2: "default" sets every variable.
inline Variants variantsOf(const Json& o,unsigned version){Variants v;
 if(o.type==Json::Null){if(version==1)v.combos.push_back({});return v;}
 require(o.type==Json::Object,"variants 不是对象");
 for(auto& x:jarr(o,"vars",0,model::maxVars)){auto n=jstr(x,"name",64);require(n.size()>1&&n[0]=='$',"款式变量名无效："+n);for(auto& y:v.vars)require(y.first!=n,"款式变量重复："+n);
  std::vector<int> values;std::set<int> unique;
  for(auto& k:jarr(x,"values",1,version==1?64:SIZE_MAX)){
   int value=jint(k,"款式变量取值");require(unique.insert(value).second,"款式变量取值重复："+n);values.push_back(value);
  }
  v.vars.emplace_back(n,std::move(values));
 }
 auto assignment=[&](const Json& c,const char* what){require(c.type==Json::Object,std::string(what)+"不是对象");Assignment m;
  for(auto& kv:c.object){auto* values=valuesOf(v,kv.first);require(values!=nullptr,"款式变量未声明："+kv.first);int x=jint(kv.second,"款式变量取值");require(std::find(values->begin(),values->end(),x)!=values->end(),"款式变量取值未列出："+kv.first);m[kv.first]=x;}
  require(m.size()==v.vars.size(),std::string(what)+"须为每个变量赋值");return m;};
 if(version==1){for(auto& c:jarr(o,"combos",1,model::maxCombos)){auto m=assignment(c,"款式组合");for(auto& y:v.combos)require(y!=m,"款式组合重复");v.combos.push_back(m);}
  v.defaults=v.combos[size_t(juint(o,"default",0,v.combos.size()-1))];}
 else v.defaults=assignment(jfield(o,"default"),"默认款式");
 return v;}
// Version 2 "when": declared variables, each once; tuples of their listed values.
inline When whenOf(const Json& w,const Variants& v,const std::string& what){When out;if(w.type==Json::Null)return out;require(w.type==Json::Object,what+"：when 不是对象");
 for(auto& n:jarr(w,"vars",1,model::maxVars)){require(n.type==Json::String&&valuesOf(v,n.string)!=nullptr,what+"：when 引用了未声明的变量");require(std::find(out.vars.begin(),out.vars.end(),n.string)==out.vars.end(),what+"：when 中变量重复");out.vars.push_back(n.string);}
 // The manifest byte budget bounds the table. Validate every tuple against its declared domains.
 for(auto& t:jarr(w,"allow",1,SIZE_MAX)){require(t.type==Json::Array&&t.array.size()==out.vars.size(),what+"：when 的取值个数与变量数不符");std::vector<int> tuple;
  for(size_t i=0;i<t.array.size();i++){int x=jint(t.array[i],what+" 的 when 取值");auto* values=valuesOf(v,out.vars[i]);require(std::find(values->begin(),values->end(),x)!=values->end(),what+"：when 中的取值未在变量中列出："+out.vars[i]);tuple.push_back(x);}
  out.allow.insert(tuple);}
 return out;}

// A compiled Present loop and frame manifests. Geometry is read per frame, never as a vertex union.
struct AnimationFrame {int value=0;Json parts;Assignment state{};std::set<std::string> texFxTextures{};};
// kind "present-loop": the counter / modulo / wrap program the converter matched (variable .. counterStep).
// "present-sequence" (0.7.38): what the logic core's rehearsal found; frame values are their indexes, sequence is the
// frame of the start and of each Present after it, and after its end it goes on from loop.
struct AnimationSpec {bool stableWeights=false,sequenced=false,liveEffects=false;std::string variable;int first=0,last=0,step=1,initial=0;float counter=0,period=1,counterStep=1;std::vector<AnimationFrame> frames;uint64_t bytes=0;
 std::vector<size_t> sequence;size_t loop=0;
 bool present()const{return !frames.empty();}size_t index(int value)const{for(size_t i=0;i<frames.size();i++)if(frames[i].value==value)return i;throw std::runtime_error("动画帧值未列出");}};
inline AnimationSpec animationOf(const Json& m){AnimationSpec a;const auto& j=m.at("animation");auto version=juint(m,"version",1,6);
 if(version!=4&&version!=6){require(j.type==Json::Null,"动画需要模型格式版本 4 或 6");return a;}
 a.liveEffects=version==6;
 auto kind=jstr(j,"kind",32);require(kind=="present-loop"||kind=="present-sequence","不支持的动画程序");a.stableWeights=jbool(j,"stableWeights",false);a.sequenced=kind=="present-sequence";
 if(!a.sequenced){a.variable=jstr(j,"variable",64);require(a.variable[0]=='$',"动画变量无效");
  a.first=jint(jfield(j,"first"),"动画 first");a.last=jint(jfield(j,"last"),"动画 last");a.step=jint(jfield(j,"step"),"动画 step");a.initial=jint(jfield(j,"initial"),"动画 initial");
  auto number=[&](const char* key){const auto& n=jfield(j,key);require(n.type==Json::Number&&std::isfinite(n.number)&&std::abs(n.number)<=1000000,std::string("动画参数无效：")+key);return float(n.number);};
  a.counter=number("counter");a.period=number("period");a.counterStep=number("counterStep");require(a.first<=a.last&&a.step>0&&a.period>0&&a.counterStep>0,"动画循环范围或周期无效");}
 const auto& variants=m.at("variants");if(variants.type!=Json::Null)require(jarr(variants,"vars",0,0).empty(),"不支持带独立款式变量的动画");
 const auto& root=jarr(m,"parts",1,model::maxParts);int expected=a.sequenced?0:a.initial;
 const auto geometryBytes=[](const Json& part,uint64_t vertices,uint64_t indices){
  const auto& data=jfield(part,"data");uint64_t bytes=vertices*64+indices*4;
  for(auto ch:{std::pair<const char*,unsigned>{"uv2",8},{"uv3",8},{"uv4",8},{"colors",4},{"tangents",16}}){
   if(data.at(ch.first).type!=Json::Null){bytes+=vertices*ch.second;}
  }
  return bytes;
 };
 std::set<Assignment> states;
 for(auto& f:jarr(j,"frames",1,64)){AnimationFrame frame;frame.value=jint(jfield(f,"value"),"动画帧值");require(frame.value==expected,"动画帧序列不连续");frame.parts=jfield(f,"parts");require(frame.parts.type==Json::Array&&frame.parts.array.size()==root.size(),"动画帧的部件数不符");
  if(a.liveEffects){
   const auto& state=jfield(f,"state");require(state.type==Json::Object&&!state.object.empty()&&state.object.size()<=256,"TexFx 动画帧状态无效");
   for(const auto& [key,value]:state.object){
    const int n=jint(value,"TexFx 动画帧变量");
    require(key.size()>1&&key.size()<=256&&key.front()=='$'&&n>=-1000000&&n<=1000000,"TexFx 动画帧变量无效");
    frame.state.emplace(key,n);
   }
   require(states.insert(frame.state).second,"TexFx 动画帧状态重复");
   for(const auto& texture:jarr(f,"texFxTextures",0,128)){
    require(texture.type==Json::String&&texture.string.size()<=1024&&
            (texture.string.rfind("69:resource",0)==0||texture.string.rfind("70:resource",0)==0),"TexFx 动画帧贴图无效");
    frame.texFxTextures.insert(texture.string);
   }
  }
  for(size_t i=0;i<root.size();i++){const auto& p=frame.parts.array[i];require(jstr(p,"name",64)==jstr(root[i],"name",64)&&jstr(p,"renderer",256)==jstr(root[i],"renderer",256),"动画帧的部件名称或渲染器不符");
   auto n=juint(p,"vertices",1,model::maxVertices),ni=juint(p,"indices",3,model::maxIndices);require(n==juint(root[i],"vertices",1,model::maxVertices)&&juint(p,"bones",1,model::maxBones)==juint(root[i],"bones",1,model::maxBones),"动画帧的顶点或骨骼布局不符");
   a.bytes+=geometryBytes(p,n,ni);
   const auto& layers=p.at("transparency");
   if(a.liveEffects&&layers.at("data").type!=Json::Null){
    a.bytes+=geometryBytes(layers,juint(layers,"vertices",1,model::maxVertices),juint(layers,"indices",3,model::maxIndices));
   }
   require(a.bytes<=256ull*1024*1024,"动画几何数据超过 256 MiB 上限");}
  a.frames.push_back(std::move(frame));expected=a.sequenced?expected+1:expected<a.last?expected+a.step:a.first;}
 if(a.sequenced){for(auto& x:jarr(j,"sequence",1,1u<<20))a.sequence.push_back(size_t(jnum(x,0,a.frames.size()-1,"动画序列")));a.loop=size_t(juint(j,"loop",0,a.sequence.size()-1));return a;}
 require(expected==a.initial,"动画帧序列未闭合");return a;}
struct FrameLoop {AnimationSpec spec;float counter=0;size_t current=0,step=0;uint32_t last=0;bool clock=false;uint64_t advances=0,gaps=0;
 explicit FrameLoop(AnimationSpec a={}):spec(std::move(a)),counter(spec.counter){if(spec.present())current=spec.sequenced?spec.sequence.at(0):spec.index(spec.initial);}
 // Go on from a frame shown by something else (the logic core): in a sequence, from its place in the loop if it has
 // one (else the step stays where it was).
 void showFrom(size_t frame){current=frame;if(!spec.sequenced)return;for(size_t i=spec.loop;i<spec.sequence.size();i++)if(spec.sequence[i]==frame){step=i;return;}for(size_t i=0;i<spec.loop;i++)if(spec.sequence[i]==frame){step=i;return;}}
 bool tick(uint32_t engineFrame){return tick(engineFrame,[](size_t){return true;});}
 template<class Ready> bool tick(uint32_t engineFrame,Ready ready){if(!clock){last=engineFrame;clock=true;return false;}uint32_t elapsed=engineFrame-last;if(!elapsed)return false;last=engineFrame;
  if(elapsed>240){gaps++;return false;}bool changed=false;
  // present-sequence: one step of the rehearsed order per Present.
  if(spec.sequenced){for(uint32_t n=0;n<elapsed;n++){
   const auto nextStep=step+1<spec.sequence.size()?step+1:spec.loop;
   const auto next=spec.sequence[nextStep];
   if(next!=current&&!ready(next))break;
   step=nextStep;changed|=next!=current;current=next;advances++;
  }return changed;}
  for(uint32_t n=0;n<elapsed;n++){if(std::fmod(counter,spec.period)==0){
   int value=spec.frames[current].value;value=value<spec.last?value+spec.step:spec.first;size_t next=spec.index(value);
   if(next!=current&&!ready(next))break;
   changed|=next!=current;current=next;advances++;
  }counter+=spec.counterStep;require(std::isfinite(counter),"动画计数器溢出");}return changed;}};

// ---------------------------------------------------------------- manifest summary (what the runtime scans every second)
struct SourceDraw {std::string ib;unsigned slot=0;int64_t first=-1,count=-1;std::string gpu{},logicIb{};bool texFxOnly=false;};
struct PartSummary {std::string name,renderer;unsigned bones=0;bool hasTarget=false,indexedBones=false;Fingerprint target;std::vector<SourceDraw> sourceDraws{};
 std::string sourcePosition{},sourceBlend{},sourceSkinVulkan{};bool vulkanOnly=false,rigid=false;};
// Static backends cannot preserve the game's original submesh alongside replacement ranges in this renderer.
inline bool staticModelPart(const PartSummary& part){
 return !part.vulkanOnly&&std::none_of(part.sourceDraws.begin(),part.sourceDraws.end(),[](const auto& rule){return rule.texFxOnly;});
}
// outfit (model.json character.outfit, 0.7.94): the prefab of the outfit (original look or skin) the model was converted for,
// as the runtime reads it from a renderer ("avatar_lady_pole_shenhecostumedai"); "" for a model made before outfits.
struct SceneTarget {Fingerprint target;std::vector<std::string> owners;uint32_t bindposeCrc=0;};
inline bool loginDoorMesh(const Fingerprint& f){return f.mesh=="LoginScene_Door01_Vo"&&f.vertices==3468&&f.submeshes==2&&f.bones==13;}
inline std::vector<std::string> modelBundleParts(const std::string& dir){
 const auto manifest=dir+"/bundle.json";
 if(!exists(manifest))return {dir};
 const auto bundle=JsonParser(text(manifest)).parse();
 require(jstr(bundle,"format",64)=="gibox-mod-bundle"&&juint(bundle,"version",1,1)==1,"合集清单无效");
 std::vector<std::string> parts;
 for(const auto& part:jarr(bundle,"parts",1,32)){
  const auto expected=std::to_string(parts.size());
  require(part.type==Json::String&&part.string==expected,"合集部件路径无效");
  const auto path=dir+"/"+expected;
  std::error_code error;
  require(!std::filesystem::is_symlink(std::filesystem::symlink_status(path,error))&&!error&&
          !exists(path+"/bundle.json"),"合集部件无效");
  parts.push_back(path);
 }
 return parts;
}
struct ModelSummary {std::vector<SceneTarget> sceneTargets;std::string name,generation,outfit;unsigned id=0;bool animated=false,animationEffects=false,resourceOnly=false;std::vector<std::pair<unsigned,std::string>> lodTargets;std::vector<std::string> names;std::vector<PartSummary> parts;Variants variants;When replaceWhen;};
inline void checkFormat(const Json& m){require(m.type==Json::Object,"model.json：不是对象");require(m.at("format").type==Json::String&&m.at("format").string=="gibox-model","model.json：不是 GIBox 模型");
 auto version=juint(m,"version",1,1000000);require(version>=1&&version<=6,"model.json：不支持的版本 "+std::to_string(version)+"（可能由更新的 GIBox 生成）");}
inline void characterOf(const Json& m,unsigned& id,std::vector<std::string>& names){const auto& c=jfield(m,"character");id=unsigned(juint(c,"id",0,10001999));require(id==0||id==1||id>=10000000,"角色 ID 超出范围");
 const auto& n=c.at("names");if(n.type!=Json::Null){require(n.type==Json::Array&&n.array.size()<=16,"角色名称列表无效");for(auto& x:n.array){require(x.type==Json::String&&nameToken(x.string),"角色名称无效");names.push_back(x.string);}}
 require(id!=0||!names.empty()||jbool(c,"resourceOnly",false),"模型须指定角色 ID 或角色名称");}
inline ModelSummary summaryOf(const Json& m){checkFormat(m);ModelSummary s;
 const auto animation=animationOf(m);s.animated=animation.present();s.animationEffects=animation.liveEffects;
 s.name=jstr(m,"name",512);s.generation=jstr(m,"generation",64);characterOf(m,s.id,s.names);s.resourceOnly=jbool(m.at("character"),"resourceOnly",false);std::set<std::string> seen;
 const auto& lod=m.at("character").at("lodTargets");
 if(s.resourceOnly&&lod.type!=Json::Null){
  require(lod.type==Json::Array&&lod.array.size()<=128,"LOD 辅助目标列表无效");
  for(const auto& row:lod.array){
   const auto id=unsigned(juint(row,"id",10000000,10001999));
   const auto& outfit=row.at("outfit");
   require(outfit.type==Json::String&&outfit.string.size()<=128&&
    (outfit.string.empty()||(outfit.string.rfind("avatar_",0)==0&&outfit.string.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_")==std::string::npos)),"LOD 辅助衣装无效");
   s.lodTargets.emplace_back(id,outfit.string);
  }
 }
 const auto& gpuScene=m.at("character").at("gpuScene");
 const bool iniScene=s.id==1&&gpuScene.type==Json::Bool&&gpuScene.boolean;
 if(s.id==1){for(const auto& row:jarr(m.at("character"),"targets",iniScene?0:1,iniScene?0:64)){SceneTarget t;t.target=fingerprintOf(row.at("target"));
  if(row.at("bindposeCrc32").type!=Json::Null){require(loginDoorMesh(t.target),"只有已核实的天空门可按绑定矩阵校验骨骼索引");t.bindposeCrc=uint32_t(juint(row,"bindposeCrc32",1,0xffffffffu));}
  for(const auto& owner:jarr(row,"owners",1,20000)){require(owner.type==Json::String&&!owner.string.empty()&&owner.string.size()<=256,"场景目标名称无效");
   const auto& n=owner.string;require(n.compare(0,4,"npc_")==0||n.compare(0,8,"monster_")==0||n.compare(0,11,"monsterobj_")==0||n.compare(0,9,"flycloak_")==0||n.compare(0,10,"@renderer:")==0,"场景目标类型无效");t.owners.push_back(n);}s.sceneTargets.push_back(std::move(t));}}
 auto version=unsigned(juint(m,"version",1,6));s.variants=variantsOf(m.at("variants"),version);require(version>=3||m.at("replaceWhen").type==Json::Null,"replaceWhen 需要模型格式版本 3");s.replaceWhen=whenOf(m.at("replaceWhen"),s.variants,"replacement");
 {const auto& o=m.at("character").at("outfit");if(o.type!=Json::Null){require(o.type==Json::String&&o.string.size()<=128&&o.string.compare(0,7,"avatar_")==0&&o.string.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_")==std::string::npos,"角色外观名称无效");s.outfit=o.string;}}
 for(auto& p:jarr(m,"parts",1,model::maxParts)){PartSummary ps;ps.name=jstr(p,"name",64);require(safeName(ps.name)&&seen.insert(ps.name).second,"部件名称无效或重复："+ps.name);ps.renderer=jstr(p,"renderer",256);
  ps.bones=unsigned(juint(p,"bones",1,model::maxBones));ps.indexedBones=p.at("skeleton").type==Json::Null;if(p.at("target").type!=Json::Null){ps.target=fingerprintOf(p.at("target"));require(ps.target.bones>0||s.id==1,"静态目标仅用于场景模型");ps.hasTarget=true;}
  ps.vulkanOnly=jbool(p,"vulkanOnly",false);
  require(!ps.vulkanOnly||(version>=5&&p.at("transparency").type==Json::Object),"独立透明部件需要 Vulkan 模型格式 5 或 6");
  if(p.at("sourceDraws").type!=Json::Null)for(const auto& x:jarr(p,"sourceDraws",0,256)){
   SourceDraw d;
   if(x.at("gpu").type!=Json::Null){d.gpu=jstr(x,"gpu",512);require(!d.gpu.empty(),"Vulkan 资源匹配规则为空");}
   if(x.at("ib").type!=Json::Null){d.ib=jstr(x,"ib",8);require(d.ib.size()==8&&d.ib.find_first_not_of("0123456789abcdef")==d.ib.npos,"原绘制索引哈希无效");}
   if(x.at("logicIb").type!=Json::Null){d.logicIb=jstr(x,"logicIb",8);require(!d.gpu.empty()&&d.logicIb.size()==8&&d.logicIb.find_first_not_of("0123456789abcdef")==d.logicIb.npos,"INI 逻辑索引别名无效");}
   require(!d.ib.empty()||!d.gpu.empty(),"缺少原绘制匹配规则");
   d.slot=unsigned(juint(x,"slot",0,model::maxSlot-1));
   if(x.at("first").type!=Json::Null)d.first=int64_t(juint(x,"first",0,0xffffffffu));
   if(x.at("count").type!=Json::Null)d.count=int64_t(juint(x,"count",1,0xffffffffu));
   d.texFxOnly=jbool(x,"texFxOnly",false);
   require(!d.texFxOnly||(version>=5&&p.at("transparency").type==Json::Object),"独立透明绘制入口需要 Vulkan 模型格式 5 或 6");
   ps.sourceDraws.push_back(std::move(d));}
  ps.rigid=jbool(p,"rigid",false)||(ps.hasTarget&&!ps.target.bones);
  if(s.resourceOnly){require(ps.indexedBones&&!ps.sourceDraws.empty(),"资源匹配模型需要原始索引规则和绘制入口");}
  require(!ps.vulkanOnly||!ps.sourceDraws.empty(),"独立透明部件缺少 Vulkan 绘制规则");
  const auto& skin=p.at("sourceSkin");
  if(skin.type!=Json::Null){
   require(skin.type==Json::Object,"原版蒙皮资源应为对象");
   if(skin.at("position").type!=Json::Null||skin.at("blend").type!=Json::Null){
    ps.sourcePosition=jstr(skin,"position",8);ps.sourceBlend=jstr(skin,"blend",8);
    for(const auto& hash:{ps.sourcePosition,ps.sourceBlend}){
     require(hash.size()==8&&hash.find_first_not_of("0123456789abcdef")==hash.npos,"原版蒙皮资源哈希无效");
    }
   }
   if(skin.at("vulkan").type!=Json::Null){ps.sourceSkinVulkan=jstr(skin,"vulkan",512);}
  }
  s.parts.push_back(std::move(ps));}
 if(s.id==1){for(const auto& p:s.parts){
  if(iniScene){require(!s.animated&&p.indexedBones&&!p.hasTarget&&!p.sourceDraws.empty(),"Vulkan 场景部件须有 INI 绘制记录和原始骨骼索引");continue;}
  bool found=false;
  for(const auto& t:s.sceneTargets){
   bool bonesMatch=t.bindposeCrc?(p.indexedBones&&p.bones<=t.target.bones):!p.indexedBones;
   found=found||(p.hasTarget&&matches(t.target,p.target)&&bonesMatch);
  }
  require(found,"场景部件必须指定目标和骨骼");
 }}
 return s;}
inline std::string manifestText(const std::string& dir){auto b=read(dir+"/model.json",4*1024*1024);return std::string(b.begin(),b.end());}
inline ModelSummary readSummary(const std::string& dir){return summaryOf(JsonParser(manifestText(dir)).parse());}

// ---------------------------------------------------------------- full model
struct Geometry {unsigned n=0,ni=0;Bytes positions,normals,uvs,indices;
 const uint8_t* pos()const{return positions.data();}const uint8_t* norm()const{return normals.data();}const uint8_t* uv()const{return uvs.data();}const uint8_t* idx()const{return indices.data();}};
// One draw of a part: an index range, the material in a renderer slot, and when it is drawn.
struct DrawSpec {Submesh sub;Material row;When when;int sourceSlot=-1;std::vector<std::string> resourceKeys{};};
// The draws in effect for an assignment, in file order; none: one empty draw, so the part shows nothing (at most 64).
inline void activeDraws(const std::vector<DrawSpec>& draws,const Assignment& a,std::vector<Submesh>& subs,std::vector<Material>& rows){subs.clear();rows.clear();
 for(auto& d:draws)if(drawn(d.when,a)){subs.push_back(d.sub);rows.push_back(d.row);}
 if(subs.empty()&&!draws.empty()){subs.push_back({0,0});rows.push_back({draws[0].row.name,0});}
 require(subs.size()<=64,"同时绘制超过 64 次");}
// One submesh of a part: the index ranges it draws, in draw order, and the material row of the renderer slot it uses.
struct MergedDraw {Material row;std::vector<Submesh> ranges;unsigned count=0;};
// The draws in effect as submeshes. merge: neighbours with the same row (material name and slot, so the same Material on
// the renderer) share one submesh, their ranges kept in draw order; draws hidden by the assignment are not in `subs`, so
// what lay between two merged ranges is never drawn. Only neighbours merge (A B A stays three submeshes), so no draw
// moves past another. Ranges that continue each other in the index buffer become one range.
inline std::vector<MergedDraw> mergeDraws(const std::vector<Submesh>& subs,const std::vector<Material>& rows,bool merge){require(subs.size()==rows.size(),"绘制数与材质行数不符");
 std::vector<MergedDraw> out;
 for(size_t i=0;i<subs.size();i++){
  if(!merge||out.empty()||out.back().row.name!=rows[i].name||out.back().row.slot!=rows[i].slot){out.push_back({rows[i],{subs[i]},subs[i].count});continue;}
  auto& d=out.back();if(!subs[i].count)continue;auto& last=d.ranges.back();
  if(!last.count)last=subs[i];else if(last.start+last.count==subs[i].start)last.count+=subs[i].count;else d.ranges.push_back(subs[i]);
  d.count+=subs[i].count;}
 return out;}
// A submesh's indices (4 bytes each), its ranges joined in order.
inline Bytes joinedIndices(const Bytes& indices,const MergedDraw& d){Bytes out;out.reserve(4ull*d.count);
 for(auto& r:d.ranges){require(4ull*(uint64_t(r.start)+r.count)<=indices.size(),"绘制范围超出索引缓冲");out.insert(out.end(),indices.begin()+4ull*r.start,indices.begin()+4ull*(uint64_t(r.start)+r.count));}
 return out;}
struct PartGeometry {unsigned pcMatrixView=0;Geometry geo;Bytes weights;std::set<unsigned> used;std::vector<std::pair<std::string,Bytes>> channels;};
struct TransparencyFile : PartGeometry {
 struct Draw {std::string key;Submesh range;std::string material;unsigned sourceSlot;bool extra;};
 std::vector<Draw> draws;
};
struct PartFile : PartGeometry {Part spec;std::vector<DrawSpec> draws,runtimeDraws;std::vector<std::string> sourceBones;std::vector<int> sourceParents;Bytes sourceBinds;
 std::shared_ptr<const TransparencyFile> transparency{};bool splitAttributes=false;};
// Where a texture sits in model.bin (checked against the file when the manifest is read); its pixels are read only for
// the materials an assignment draws (readTextures), so a model with many variants does not hold every texture at once.
struct TexRef {unsigned w=0,h=0;uint64_t off=0,len=0;unsigned mips=1;TextureColor color=TextureColor::Role;
 std::vector<GpuTextureVariant> gpu{};
 bool present()const{return len>0;}bool linear(bool fallback)const{return color==TextureColor::Role?fallback:color==TextureColor::Linear;}
 Texture decoded(Bytes data)const{return {w,h,std::move(data),mips,color};}
};
struct MaterialFile {bool original=true;std::shared_ptr<Texture> main,light,normal,glow,tattoo;TexRef mainRef,lightRef,normalRef,glowRef,tattooRef;
 bool loaded()const{return original||((!mainRef.present()||main)&&(!lightRef.present()||light)&&(!normalRef.present()||normal)&&(!glowRef.present()||glow)&&(!tattooRef.present()||tattoo));}};
// A texture swap (model.json "textures", optional): the main texture of the character's renderer of that name becomes the
// material's, its mesh stays the game's (a mod's face texture, which on PC replaces the game's texture wherever it is drawn).
struct TextureSwap {std::string renderer,material;};
// model.json "logic" (optional, animation models): for the 3DMigoto logic core in the game. Signature 2 (0.7.35):
// the mod's INI files (copied to logic/, each with the namespace XXMI gives it); every [Resource] by the core's key
// with its identity (file under the mod and layout, resolved by the converter); the draws replayed every frame (slot
// -> game hash, the order the slots are checked, draw values); per part where each field of its draws is read
// ([pass, slot]; the part's own pass means each of its issued draws); and the choices the model was converted with,
// each with every part's signature: per animation frame ("frames"), or per distinct outfit with its values of the
// variant variables ("variants", static models). The runtime shows the choice whose signatures all match. Older logic data (0.7.34, no "signature") loads
// but is never used: it names resources by section only and has no draw ranges (unsupported says so).
using MaterialCalls=std::map<std::string,std::map<std::string,std::string>>;
inline MaterialCalls materialCallsOf(const Json& j){
 MaterialCalls result;
 if(j.type==Json::Null)return result;
 require(j.type==Json::Object&&j.object.size()<=16,"logic：材质入口列表无效");
 for(const auto& [call,fields]:j.object){
  require(call.rfind("commandlist",0)==0&&call.size()<128&&fields.type==Json::Object&&fields.object.size()<=8,"logic：材质入口无效");
  for(const auto& [field,source]:fields.object){
   require(field.rfind("mat-",0)==0&&field.size()<=16&&source.type==Json::String&&source.string.size()<128&&
           (source.string.rfind("ps-t",0)==0||source.string.rfind("resource",0)==0),"logic：材质引用无效");
   result[call][field]=source.string;
  }
 }
 return result;
}
struct LogicSpec {
 unsigned sampledSlots=0;
 bool bindBySlot=false;
 std::map<std::string,std::string> slotMaterials;
 std::map<std::string,unsigned> slotRoles; // file identity -> unique packed material channel
 struct Selector {std::string variable;int value;};
 std::optional<Selector> geometrySelector{};
 MaterialCalls materialCalls;
 struct File {std::string ns,file,text;};
 struct Pass {std::string name;std::map<std::string,uint32_t> bindings;std::vector<std::string> checks;std::map<std::string,float> call;
  // A single checked override may produce a second VB without a second input hash.
  std::string pairedOutput{};
  bool provides(const std::string& slot)const{return bindings.count(slot)||(!pairedOutput.empty()&&pairedOutput==slot);}
 };
 struct Field {std::string name,pass,slot;};
 std::vector<File> files;std::map<std::string,std::string> resources;std::vector<Pass> passes;
 std::map<std::string,std::vector<Field>> parts;            // part -> its fields; the part's pass is the one named like it
 std::vector<std::map<std::string,std::string>> choices;    // per animation frame, or per outfit: part -> signature
 std::vector<Assignment> assignments;                       // outfits: each choice's values of the variant variables
 std::string mainNs;                                        // the main INI's namespace (variant variables live there)
 // The [Key] sections the App offers as buttons (cycle and toggle; 0.7.37): the file they are in, the section as
 // that file writes it, their type. A press goes to the core as a key event, never straight to a variable.
 struct Key {size_t file=0;std::string section,type;bool back=false;};std::vector<Key> keys;   // back: a cycle with back = (the App's "previous")
 // An outfit model whose Present program follows the game (clock, its draws; 0.7.40): the converter could not show
 // it finite, converted every outfit its draws can show, and the core picks among them by real time and keys.
 bool driven=false,ordered=false;
 std::string unsupported;
 bool present()const{return !files.empty()||!unsupported.empty();}
};
inline const std::vector<std::string>& logicFields(){static const std::vector<std::string> f={"ib","position","blend","texcoord","ps-t0","ps-t1","ps-t2"};return f;}
inline bool logicSlot(const std::string& s){return !s.empty()&&s.size()<=16&&s.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-")==s.npos;}
inline LogicSpec logicOf(const Json& m,const std::string& dir,const AnimationSpec& animation,const Variants& variants){LogicSpec l;const auto& j=m.at("logic");if(j.type==Json::Null)return l;
 require(j.type==Json::Object,"logic：不是对象");
 if(j.at("sampledSlots").type!=Json::Null)l.sampledSlots=juint(j,"sampledSlots",1,7);
 const auto& slots=j.at("slotMaterials");
 if(slots.type!=Json::Null){
  require(slots.type==Json::Object&&slots.object.size()<=1024,"logic：实时材质表无效");
  for(const auto& [key,id]:slots.object){
   require(key.size()<=1024&&key.rfind("file:",0)==0&&id.type==Json::String&&!id.string.empty()&&id.string.size()<=128,
           "logic：实时材质条目无效");
   l.slotMaterials.emplace(key,id.string);
  }
 }
 l.bindBySlot=jbool(j,"bindBySlot",false);
 const auto& selector=j.at("geometrySelector");
 if(selector.type!=Json::Null){
  auto variable=jstr(selector,"variable",512);
  require(variable.compare(0,2,"$\\")==0&&variable.size()>2&&!animation.present(),"logic：几何选择变量无效");
  l.geometrySelector=LogicSpec::Selector{std::move(variable),jint(jfield(selector,"value"),"几何选择值")};
 }
 if(j.at("signature").type==Json::Null){require(animation.present(),"logic：仅用于动画模型");l.unsupported="0.7.34 版的 logic 数据（资源仅按段名记录，没有绘制范围和隐藏部件）：请重新转换此 MOD";return l;}
 if(juint(j,"signature",2,3)==3)l.materialCalls=materialCallsOf(jfield(j,"materialCalls"));
 uint64_t total=0;std::set<std::string> files;l.mainNs=jstr(j,"main",512);
 for(auto& f:jarr(j,"files",1,64)){LogicSpec::File x{jstr(f,"namespace",512),jstr(f,"file",32),""};
  require(x.file.compare(0,6,"logic/")==0&&x.file.size()>10&&x.file.compare(x.file.size()-4,4,".ini")==0&&x.file.find_first_not_of("0123456789",6)==x.file.size()-4,"logic：文件名无效："+x.file);
  require(files.insert(x.file).second,"logic：文件重复列出");auto b=read(dir+"/"+x.file,4*1024*1024);x.text.assign(b.begin(),b.end());total+=x.text.size();require(total<=8*1024*1024,"logic：INI 文件总计超过 8 MiB");
  l.files.push_back(std::move(x));}
 const auto& res=jfield(j,"resources");require(res.type==Json::Object&&res.object.size()<=16384,"logic：resources 无效");
 for(auto& kv:res.object){require(!kv.first.empty()&&kv.first.size()<=600&&kv.second.type==Json::String&&!kv.second.string.empty()&&kv.second.string.size()<=1024,"logic：资源无效："+kv.first);l.resources[kv.first]=kv.second.string;}
 std::set<std::string> names;
 for(auto& p:jarr(j,"passes",1,256)){LogicSpec::Pass x;x.name=jstr(p,"name",128);require(names.insert(x.name).second,"logic：pass "+x.name+" 重复列出");
  const auto& b=jfield(p,"bindings");require(b.type==Json::Object&&b.object.size()<=32,"logic：绑定列表无效："+x.name);
  for(auto& kv:b.object){require(logicSlot(kv.first)&&kv.second.type==Json::String&&!kv.second.string.empty()&&kv.second.string.size()<=8&&kv.second.string.find_first_not_of("0123456789abcdefABCDEF")==std::string::npos,"logic：绑定无效："+x.name+" "+kv.first);
   x.bindings[kv.first]=uint32_t(std::stoul(kv.second.string,nullptr,16));}
  for(auto& c:jarr(p,"checks",1,32)){require(c.type==Json::String&&logicSlot(c.string),"logic：检查项无效："+x.name);x.checks.push_back(c.string);}
  if(p.at("pairedOutput").type!=Json::Null){
   x.pairedOutput=jstr(p,"pairedOutput",16);
   const auto vertexSlot=[](const std::string& slot){
    return slot.size()>=3&&slot.size()<=4&&slot.compare(0,2,"vb")==0&&
           slot.find_first_not_of("0123456789",2)==slot.npos&&
           (slot.size()==3||(slot[2]!='0'&&slot.compare(2,2,"31")<=0));
   };
   require(x.bindings.size()==1&&x.checks.size()==1&&x.bindings.count(x.checks.front())&&
           vertexSlot(x.checks.front())&&vertexSlot(x.pairedOutput)&&x.checks.front()!=x.pairedOutput,
           "logic：成对蒙皮输出槽位无效："+x.name);
  }
  const auto& call=p.at("call");if(call.type!=Json::Null){require(call.type==Json::Object&&call.object.size()<=6,"logic：调用参数无效："+x.name);
   static const std::set<std::string> keys={"vertex_count","index_count","instance_count","first_vertex","first_index","first_instance"};
   for(auto& kv:call.object){require(keys.count(kv.first),"logic：未知的调用参数："+kv.first);x.call[kv.first]=float(jnum(kv.second,0,0xffffffffull,"logic 调用参数 "+kv.first));}}
  l.passes.push_back(std::move(x));}
 const auto& parts=jfield(j,"fields");require(parts.type==Json::Object&&!parts.object.empty()&&parts.object.size()<=256,"logic：fields 无效");
 for(auto& d:parts.object){require(names.count(d.first)&&d.second.type==Json::Object,"logic：部件 "+d.first+" 没有自己的 pass");auto& list=l.parts[d.first];
  for(auto& f:logicFields()){const auto& at=jfield(d.second,f.c_str());require(at.type==Json::Array&&at.array.size()==2&&at.array[0].type==Json::String&&names.count(at.array[0].string)&&at.array[1].type==Json::String&&logicSlot(at.array[1].string),"logic：字段无效："+d.first+" "+f);
   list.push_back({f,at.array[0].string,at.array[1].string});}
  for(const auto& item:d.second.object){
   const auto& field=item.first;const auto& at=item.second;
   if(field.rfind("mat-",0)!=0)continue;
   require(std::any_of(l.materialCalls.begin(),l.materialCalls.end(),[&](const auto& call){return call.second.count(field);})&&
           at.type==Json::Array&&at.array.size()==2&&at.array[0].string==d.first&&at.array[1].string==field,"logic：材质字段无效");
   list.push_back({field,d.first,field});
  }
  require(d.second.object.size()==list.size(),"logic：未知字段："+d.first);}
 // Expand shared draw fragments once when loading a large outfit package.
 // Bound both individual signatures and their total expansion before appending.
 const auto& blocks=j.at("drawBlocks");
 if(blocks.type!=Json::Null){
  require(!animation.present()&&blocks.type==Json::Array&&!blocks.array.empty(),"logic：绘制片段表无效");
  for(const auto& block:blocks.array)require(block.type==Json::String&&!block.string.empty()&&block.string.size()<=65536,"logic：绘制片段无效");
 }
 size_t remaining=32u<<20;
 auto partsOf=[&](const Json& d,const std::string& what){
  require(d.type==Json::Object&&d.object.size()==l.parts.size(),"logic：部件列表无效："+what);
  std::map<std::string,std::string> sig;
  for(const auto& [part,value]:d.object){
   require(l.parts.count(part),"logic：未知部件："+part);
   auto& text=sig[part];
   if(blocks.type==Json::Null){
    require(value.type==Json::String&&!value.string.empty()&&value.string.size()<=65536,"logic：部件 "+part+" 无效："+what);
    text=value.string;
   }else{
    require(value.type==Json::Array&&!value.array.empty(),"logic：缺少绘制片段引用");
    for(const auto& ref:value.array){
     const auto& block=blocks.array[jnum(ref,0,blocks.array.size()-1,"logic 绘制片段索引")].string;
     require(block.size()<=65536-text.size()&&block.size()<=remaining,"logic：实时绘制记录展开超限");
     remaining-=block.size();text+=block;
    }
   }
  }
  return sig;
 };
 if(animation.present()){require(j.at("variants").type==Json::Null,"logic：动画模型应使用 frames 而非 variants");
  const auto& frames=jarr(j,"frames",animation.frames.size(),animation.frames.size());
  for(size_t i=0;i<frames.size();i++){require(jint(jfield(frames[i],"value"),"logic 帧值")==animation.frames[i].value,"logic：帧值与动画不符");l.choices.push_back(partsOf(jfield(frames[i],"draws"),"frame "+std::to_string(i)));}}
 else{
  require(!variants.vars.empty()||jbool(j,"static",false),"logic：仅用于动画或款式模型");
  for(auto& v:jarr(j,"variants",1,variants.vars.empty()?1:SIZE_MAX)){const auto& a=jfield(v,"assignment");require(a.type==Json::Object&&a.object.size()==variants.vars.size(),"logic：款式赋值无效");Assignment x;
   for(auto& var:variants.vars){const auto& n=a.at(var.first);int value=jint(n,"logic："+var.first);require(std::find(var.second.begin(),var.second.end(),value)!=var.second.end(),"logic："+var.first+" = "+std::to_string(value)+" 不是已转换的取值");x[var.first]=value;}
   l.assignments.push_back(x);l.choices.push_back(partsOf(jfield(v,"draws"),"outfit "+std::to_string(l.choices.size())));}}
 l.driven=jbool(j,"driven",false);require(!l.driven||(!animation.present()&&!variants.vars.empty()),"logic：driven 仅用于款式模型");
 l.ordered=jbool(j,"ordered",false);
 const auto& keys=j.at("keys");if(keys.type!=Json::Null)for(auto& k:jarr(j,"keys",0,256)){LogicSpec::Key x;x.file=size_t(juint(k,"file",0,l.files.size()-1));x.section=jstr(k,"section",256);x.type=jstr(k,"type",16);x.back=jbool(k,"back",false);
  require(x.section.size()>3&&(x.section[0]|32)=='k'&&(x.section[1]|32)=='e'&&(x.section[2]|32)=='y'&&x.section.find_first_of("\\[]\r\n")==std::string::npos,"logic：按键段名无效："+x.section);require(x.type=="cycle"||x.type=="toggle"||x.type=="activate"||x.type=="hold","logic：按键类型无效："+x.type);l.keys.push_back(std::move(x));}
 return l;}
struct ModelFile {std::string name,path,generation;unsigned id=0;std::vector<std::string> names;bool originalMaterials=false,diffuseOnly=false;Variants variants;std::vector<PartFile> parts;std::map<std::string,MaterialFile> materials;uint64_t blobSize=0;uint32_t blobCrc=0;AnimationSpec animation;std::vector<TextureSwap> swaps;LogicSpec logic;std::map<std::string,TexRef> shaderTextures,presentTextures;};

namespace detail {
// model.bin, checked whole (size, CRC-32 streamed in 1 MiB steps) before any view is read from it; views are then read
// one by one, so a model never sits in memory twice.
class Blob {std::ifstream f;uint64_t n=0;public:
 // verify=false: the same file (inode, time, size) was checked whole before (runtime cache); size still checked.
 Blob(const std::string& path,uint64_t size,uint32_t crc,bool verify=true):f(path,std::ios::binary|std::ios::ate){
  require(bool(f),"无法读取："+path);auto end=f.tellg();require(end>=0&&uint64_t(end)==size,"model.bin：大小与 model.json 记录不符（可能未完整复制）");n=size;f.seekg(0);if(!verify)return;
  std::vector<uint8_t> buf(1<<20);uint32_t c=0;for(uint64_t left=n;left;){auto k=size_t(std::min<uint64_t>(left,buf.size()));f.read(reinterpret_cast<char*>(buf.data()),k);require(bool(f),"读取不完整："+path);c=crc32(buf.data(),k,c);left-=k;}
  require(c==crc,"model.bin：校验和不符（文件已损坏）");}
 uint64_t size()const{return n;}
 Bytes read(uint64_t off,uint64_t len){Bytes b(size_t(len),0);if(len){f.seekg(std::streamoff(off));f.read(reinterpret_cast<char*>(b.data()),std::streamsize(len));require(bool(f),"读取不完整：model.bin");}return b;}
};
// [offset, length] into model.bin: 16-byte aligned, exact length, inside the file.
inline Bytes view(const Json& v,Blob& blob,uint64_t expect,const std::string& what){
 require(v.type==Json::Array&&v.array.size()==2,"数据视图无效："+what);auto off=jnum(v.array[0],0,blob.size(),what+" 偏移"),len=jnum(v.array[1],0,blob.size(),what+" 长度");
 require(off%16==0,what+"：未按 16 字节对齐");require(len==expect,what+"：长度不符");require(off+len<=blob.size(),what+"：超出 model.bin 范围");return blob.read(off,len);}
inline void finite(const Bytes& b,const std::string& what){
 for(size_t i=0;i+4<=b.size();i+=4)
  if(!std::isfinite(f32(b.data()+i)))throw std::runtime_error(what+"：含非有限数值");
}
inline TexRef textureRef(const Json& t,uint64_t size,const std::string& what){
 auto w=unsigned(juint(t,"width",1,model::maxTexture)),h=unsigned(juint(t,"height",1,model::maxTexture));const auto& v=jfield(t,"data");
 const auto full=textureMipCount(w,h);
 const auto mips=t.at("mips").type==Json::Null?1u:unsigned(juint(t,"mips",1,full));
 require(mips==1||mips==full,what+"：mipmap 链不完整");
 auto color=TextureColor::Role;
 if(t.at("colorSpace").type!=Json::Null){auto mode=jstr(t,"colorSpace",8);require(mode=="linear"||mode=="srgb",what+"：色彩空间无效");color=mode=="linear"?TextureColor::Linear:TextureColor::Srgb;}
 require(v.type==Json::Array&&v.array.size()==2,"数据视图无效："+what);auto off=jnum(v.array[0],0,size,what+" 偏移"),len=jnum(v.array[1],0,size,what+" 长度");
 require(off%16==0,what+"：未按 16 字节对齐");require(len==textureBytes(w,h,mips),what+"：长度不符");require(off+len<=size,what+"：超出 model.bin 范围");return {w,h,off,len,mips,color,gpuTextureVariants(t)};}
inline std::shared_ptr<Texture> texture(const Json& t,Blob& blob,const std::string& what){
 const auto ref=textureRef(t,blob.size(),what);
 return std::make_shared<Texture>(ref.decoded(blob.read(ref.off,ref.len)));}
inline void readGeometry(PartGeometry& f,const Json& p,Blob& blob,unsigned bones,const std::string& name,bool authored=false){
 if(p.at("pcMatrixView").type!=Json::Null){
  require(authored&&juint(p,"pcMatrixView",1,model::maxBones)==bones,"PC 矩阵视图与蒙皮布局不符");
  f.pcMatrixView=bones;
 }
 unsigned n=unsigned(juint(p,"vertices",1,model::maxVertices)),ni=unsigned(juint(p,"indices",3,model::maxIndices));require(ni%3==0,name+"：索引数不是 3 的倍数");
 f.geo.n=n;f.geo.ni=ni;const auto& d=jfield(p,"data");auto at=[&](const char* k,uint64_t len){return detail::view(jfield(d,k),blob,len,name+"."+k);};
 f.geo.positions=at("positions",12ull*n);f.geo.normals=at("normals",12ull*n);f.geo.uvs=at("uv",8ull*n);f.geo.indices=at("indices",4ull*ni);f.weights=at("weights",32ull*n);
 detail::finite(f.geo.positions,name+".positions");detail::finite(f.geo.normals,name+".normals");detail::finite(f.geo.uvs,name+".uv");
 for(unsigned i=0;i<ni;i++)
  if(u32(f.geo.idx()+4ull*i)>=n)throw std::runtime_error(name+".indices：顶点编号超出范围");
 // GIMI Blend streams carry four independent coefficients. Legacy remapped meshes use unit weights.
 std::array<bool,model::maxBones> usedBones{};
 for(unsigned i=0;i<n;i++){const uint8_t* w=f.weights.data()+32ull*i;float sum=0;
  for(unsigned j=0;j<4;j++){
   float weight=f32(w+4*j);
   unsigned bone=u32(w+16+4*j);
   if(!std::isfinite(weight)||weight<0)throw std::runtime_error(name+".weights：权重无效");
   sum+=weight;
   if(authored&&(weight==0||(f.pcMatrixView&&bone>=f.pcMatrixView)))continue;
   if(bone>=bones)throw std::runtime_error(name+".weights：骨骼编号超出范围");
   if(weight>0)usedBones[bone]=true;
  }
  if(!std::isfinite(sum)||(!authored&&(sum<.999f||sum>1.001f)))throw std::runtime_error(name+".weights：权重之和不为 1");
 }
 for(unsigned bone=0;bone<bones;bone++)if(usedBones[bone])f.used.insert(f.used.end(),bone);
 for(auto ch:{std::pair<const char*,unsigned>{"uv2",8},{"uv3",8},{"uv4",8},{"colors",4},{"tangents",16}}){
  if(d.at(ch.first).type==Json::Null){continue;}auto b=at(ch.first,uint64_t(ch.second)*n);if(ch.second!=4){detail::finite(b,name+"."+ch.first);}f.channels.push_back({std::string(".")+ch.first,std::move(b)});}
}
}

/** Reads and checks a model folder. Nothing partially valid is returned: any problem throws with what and where. */
// allTextures=false: geometry and texture positions only; readTextures() fetches the pixels that are needed.
inline std::shared_ptr<ModelFile> loadModelFile(const std::string& dir,bool allTextures=true,bool verify=true,int animationFrame=-1,
                                                const std::string& expectedGeneration="",bool allowIncompleteLogic=false,bool readTransparency=false,
                                                bool staticPartsOnly=false){
 auto m=JsonParser(manifestText(dir)).parse();checkFormat(m);
 if(!expectedGeneration.empty())require(jstr(m,"generation",64)==expectedGeneration,"动画转换结果在加载期间发生变化");
 auto animation=animationOf(m);if(animationFrame>=0){require(size_t(animationFrame)<animation.frames.size(),"动画帧编号无效");m.object["parts"]=animation.frames[size_t(animationFrame)].parts;}
 auto summary=summaryOf(m);
 auto out=std::make_shared<ModelFile>();out->name=summary.name;out->path=dir;out->generation=summary.generation;out->id=summary.id;out->names=summary.names;
 const auto& flags=m.at("flags");if(flags.type!=Json::Null){out->originalMaterials=jbool(flags,"originalMaterials",false);out->diffuseOnly=jbool(flags,"diffuseOnly",false);}
 auto version=unsigned(juint(m,"version",1,6));out->variants=variantsOf(m.at("variants"),version);
 // The data file: exact size and CRC-32 before any view is taken from it.
 const auto& blobInfo=jfield(m,"blob");require(jstr(blobInfo,"file",64)=="model.bin","blob.file 必须为 model.bin");
 auto size=juint(blobInfo,"size",1,model::maxBlob);auto crc=uint32_t(juint(blobInfo,"crc32",0,0xffffffffull));
 detail::Blob blob(dir+"/model.bin",size,crc,verify);
 const auto& shaderTextures=m.at("shaderTextures");
 if(shaderTextures.type!=Json::Null){
  require(shaderTextures.type==Json::Object&&shaderTextures.object.size()<=128,"ShaderRegex 贴图列表无效");
  for(const auto& [key,ref]:shaderTextures.object){
   require(key.size()<=1024&&(key.rfind("69:resource",0)==0||key.rfind("70:resource",0)==0),"ShaderRegex 贴图键无效");
   out->shaderTextures.emplace(key,detail::textureRef(ref,size,key));
  }
 }
 const auto& presentTextures=m.at("presentTextures");
 if(presentTextures.type!=Json::Null){
  require(presentTextures.type==Json::Object&&presentTextures.object.size()<=128,"Present 贴图列表无效");
  for(const auto& [key,ref]:presentTextures.object){
   require(key.size()<=1024&&key.rfind("resource\\",0)==0,"Present 贴图键无效");
   out->presentTextures.emplace(key,detail::textureRef(ref,size,key));
  }
 }
 // Materials first: draws refer to them by name.
 for(auto& mt:jarr(m,"materials",1,model::maxMaterials)){auto name=jstr(mt,"name",64);require(safeName(name)&&!out->materials.count(name),"材质名称无效或重复："+name);MaterialFile f;f.original=jbool(mt,"original",false);
  if(!f.original){
   if(mt.at("main").type!=Json::Null){f.mainRef=detail::textureRef(mt.at("main"),size,name+".main");}
   if(mt.at("lightmap").type!=Json::Null){f.lightRef=detail::textureRef(mt.at("lightmap"),size,name+".lightmap");}
   if(mt.at("normalmap").type!=Json::Null){f.normalRef=detail::textureRef(mt.at("normalmap"),size,name+".normalmap");}
   if(mt.at("natlanglow").type!=Json::Null)f.glowRef=detail::textureRef(mt.at("natlanglow"),size,name+".natlanglow");
   if(mt.at("natlantattoo").type!=Json::Null)f.tattooRef=detail::textureRef(mt.at("natlantattoo"),size,name+".natlantattoo");
   require(f.mainRef.present()||f.lightRef.present()||f.normalRef.present()||f.glowRef.present()||f.tattooRef.present(),name+"：没有贴图数据");
   if(out->diffuseOnly){f.lightRef={};f.normalRef={};f.glowRef={};f.tattooRef={};f.original=!f.mainRef.present();}
   if(allTextures){
    auto get=[&](const TexRef& ref){return std::make_shared<Texture>(ref.decoded(blob.read(ref.off,ref.len)));};
    if(f.mainRef.present())f.main=get(f.mainRef);
    if(f.lightRef.present())f.light=get(f.lightRef);
    if(f.normalRef.present())f.normal=get(f.normalRef);
    if(f.glowRef.present())f.glow=get(f.glowRef);
    if(f.tattooRef.present())f.tattoo=get(f.tattooRef);}}
  out->materials[name]=f;}
 if(m.at("textures").type!=Json::Null)for(auto& t:jarr(m,"textures",1,8)){TextureSwap x{jstr(t,"renderer",64),jstr(t,"material",64)};auto it=out->materials.find(x.material);
  require(safeName(x.renderer),"贴图替换的渲染器名称无效："+x.renderer);require(it!=out->materials.end()&&it->second.mainRef.present(),"贴图替换的材质无效："+x.material);
  for(auto& y:out->swaps){require(y.renderer!=x.renderer,"贴图替换的渲染器重复："+x.renderer);}
  out->swaps.push_back(x);}
 out->blobSize=size;out->blobCrc=crc;
 if(animationFrame<0){
  try{
   out->logic=logicOf(m,dir,animation,out->variants);
   for(const auto& [key,id]:out->logic.slotMaterials){
    const auto it=out->materials.find(id);
    if(it==out->materials.end())continue;
    const auto& mat=it->second;
    const unsigned channels=mat.mainRef.present()+2u*mat.lightRef.present()+4u*mat.normalRef.present();
    if(channels==1||channels==2||channels==4)out->logic.slotRoles.emplace(key,channels/2);
   }
   if(m.at("logic").at("unclassifiedSlots").type!=Json::Null){
    for(const auto& key:jarr(m.at("logic"),"unclassifiedSlots",0,1024)){
     require(key.type==Json::String&&out->logic.slotMaterials.count(key.string),"logic：未分类贴图资源无效");
     out->logic.slotRoles.erase(key.string);
    }
   }
  }
  catch(const std::exception& e){
   if(!allowIncompleteLogic||m.at("logic").at("geometrySelector").type!=Json::Null)throw;
   out->logic.driven=m.at("logic").at("driven").boolean;
   out->logic.unsupported=e.what();
  }
  out->animation=std::move(animation);
 }
 const auto& parts=jarr(m,"parts",1,model::maxParts);
 for(size_t pi=0;pi<parts.size();pi++){const auto& p=parts[pi];const auto& ps=summary.parts[pi];PartFile f;
  if(staticPartsOnly&&!staticModelPart(ps))continue;
  f.spec={ps.name,ps.renderer,0,ps.bones};
  detail::readGeometry(f,p,blob,ps.bones,ps.name,summary.resourceOnly);
  const auto ni=f.geo.ni;
  const auto& layers=p.at("transparency");
  if(readTransparency&&layers.type!=Json::Null){
   require(version>=2&&(!summary.animated||version==6),"透明绘制缺少实时模型入口");
   auto extra=std::make_shared<TransparencyFile>();
   if(layers.at("data").type!=Json::Null){
    const auto bones=unsigned(juint(layers,"bones",1,model::maxBones));
    detail::readGeometry(*extra,layers,blob,bones,ps.name+".transparency",summary.resourceOnly);
    require(uint64_t(f.geo.n)+extra->geo.n<=model::maxVertices&&uint64_t(ni)+extra->geo.ni<=model::maxIndices,"透明绘制超出模型几何预算");
   }
   std::set<std::pair<unsigned,std::string>> keys;
   for(const auto& row:jarr(layers,"draws",version==6?0:1,model::maxPartDraws)){
    auto key=jstr(row,"key",65536),material=jstr(row,"material",64);
    const auto slot=unsigned(juint(row,"sourceSlot",0,model::maxSlot-1));
    const bool own=jbool(row,"extra",false);
    const auto limit=own?extra->geo.ni:ni;
    const auto start=unsigned(juint(row,"start",0,limit)),count=unsigned(juint(row,"count",3,limit));
    require(out->materials.count(material)&&start%3==0&&count%3==0&&count<=limit-start&&keys.emplace(slot,key).second,
            "透明绘制范围、材质或资源签名无效");
    extra->draws.push_back({std::move(key),{start,count},std::move(material),slot,own});
   }
   f.transparency=std::move(extra);
  }
  const auto& sk=p.at("skeleton");
  if(sk.type!=Json::Null){for(auto& b:jarr(sk,"bones",ps.bones,ps.bones)){require(b.type==Json::String&&!b.string.empty()&&b.string.size()<=256&&b.string.find_first_of("\t\r\n")==b.string.npos,ps.name+"：骨骼名称无效");f.sourceBones.push_back(b.string);}
   f.sourceBinds=detail::view(jfield(sk,"bindposes"),blob,64ull*ps.bones,ps.name+".bindposes");detail::finite(f.sourceBinds,ps.name+".bindposes");
   // Optional: each bone's parent in this list (-1: none), so a bone the game lacks can hand its weight to an ancestor.
   if(sk.at("parents").type!=Json::Null){const auto& pa=jarr(sk,"parents",ps.bones,ps.bones);
    for(size_t i=0;i<pa.size();i++){int x=jint(pa[i],ps.name+" 的父骨骼");require(x>=-1&&x<int(ps.bones)&&x!=int(i),ps.name+"：父骨骼编号超出范围");f.sourceParents.push_back(x);}
    for(size_t i=0;i<f.sourceParents.size();i++){size_t steps=0;for(int k=int(i);k>=0;k=f.sourceParents[size_t(k)])require(++steps<=ps.bones,ps.name+"：父骨骼形成循环");}}}
  auto drawOf=[&](const Json& dr){auto start=unsigned(juint(dr,"start",0,ni));auto count=unsigned(juint(dr,"count",0,ni));require(count<=ni-start&&count%3==0,ps.name+"：绘制范围无效");
   require(!ps.vulkanOnly||!count,"独立透明部件不可包含普通绘制");
   auto mat=jstr(dr,"material",64);require(out->materials.count(mat),ps.name+"：未知材质 "+mat);
   DrawSpec d{{start,count},{mat,unsigned(juint(dr,"slot",0,model::maxSlot-1))},{}};
   if(dr.at("sourceSlot").type!=Json::Null)d.sourceSlot=int(juint(dr,"sourceSlot",0,model::maxSlot-1));
   if(dr.at("resourceKeys").type!=Json::Null){
    for(const auto& key:jarr(dr,"resourceKeys",1,32)){
     require(count&&d.sourceSlot>=0&&key.type==Json::String&&key.string.size()<=8192&&
             key.string.rfind("kind=drawindexed;count=",0)==0&&key.string.back()=='|'&&
             key.string.find('|')==key.string.size()-1,ps.name+"：绘制资源记录无效");
     d.resourceKeys.push_back(key.string);
    }
   }
   return d;};
  if(version==1){
   // One draw list per combination; read as draws that each know the combinations they belong to.
   const auto& lists=jarr(p,"draws",out->variants.combos.size(),out->variants.combos.size());std::vector<std::string> names;for(auto& y:out->variants.vars)names.push_back(y.first);
   for(size_t c=0;c<lists.size();c++){const auto& list=lists[c];require(list.type==Json::Array&&!list.array.empty()&&list.array.size()<=model::maxDraws,ps.name+"：draws 无效");
    std::vector<int> tuple;for(auto& n:names)tuple.push_back(out->variants.combos[c].at(n));
    for(auto& dr:list.array){auto d=drawOf(dr);DrawSpec* same=nullptr;for(auto& x:f.draws)if(x.sub.start==d.sub.start&&x.sub.count==d.sub.count&&x.row.name==d.row.name&&x.row.slot==d.row.slot)same=&x;
     if(!same){d.when.vars=names;f.draws.push_back(d);same=&f.draws.back();}same->when.allow.insert(tuple);}}
   for(auto& d:f.draws)if(d.when.allow.size()==out->variants.combos.size()){d.when.vars.clear();d.when.allow.clear();}}
  else for(auto& dr:jarr(p,"draws",1,model::maxPartDraws)){auto d=drawOf(dr);d.when=whenOf(dr.at("when"),out->variants,ps.name);f.draws.push_back(d);}
  if(p.at("runtimeDraws").type!=Json::Null){
   f.splitAttributes=jbool(p,"splitAttributes",false);
   for(const auto& row:jarr(p,"runtimeDraws",1,model::maxPartDraws)){
    auto draw=drawOf(row);
    require(!draw.resourceKeys.empty()&&row.at("when").type==Json::Null,ps.name+"：运行时几何缺少独立绘制记录");
    f.runtimeDraws.push_back(std::move(draw));
   }
  }
  out->parts.push_back(std::move(f));}
 if(!expectedGeneration.empty())require(jstr(JsonParser(manifestText(dir)).parse(),"generation",64)==expectedGeneration,"读取动画帧期间转换结果发生变化");
 return out;}
// Pixels for the named materials, read from model.bin later on (a variant switch, or a build whose variant changed after
// the preload). The folder must still be the same conversion: same generation and the same model.bin size.
inline void readTextures(const std::string& dir,const std::string& generation,uint64_t blobSize,std::map<std::string,MaterialFile>& materials,const std::set<std::string>& names){
 bool any=false;for(auto& n:names){auto it=materials.find(n);if(it!=materials.end()&&!it->second.loaded())any=true;}if(!any)return;
 auto m=JsonParser(manifestText(dir)).parse();require(jstr(m,"generation",64)==generation,"model.json 已变化：请重新转换或重新加载");
 std::ifstream f(dir+"/model.bin",std::ios::binary|std::ios::ate);require(bool(f),"无法读取："+dir+"/model.bin");auto end=f.tellg();require(end>=0&&uint64_t(end)==blobSize,"model.bin 已变化：请重新转换或重新加载");
 auto get=[&](const TexRef& r){Bytes b(size_t(r.len),0);f.seekg(std::streamoff(r.off));f.read(reinterpret_cast<char*>(b.data()),std::streamsize(r.len));require(bool(f),"读取不完整：model.bin");return std::make_shared<Texture>(r.decoded(std::move(b)));};
 for(auto& n:names){auto it=materials.find(n);if(it==materials.end()||it->second.loaded())continue;auto& mf=it->second;
  if(mf.mainRef.present()){mf.main=get(mf.mainRef);}if(mf.lightRef.present()){mf.light=get(mf.lightRef);}if(mf.normalRef.present()){mf.normal=get(mf.normalRef);}
  if(mf.glowRef.present()){mf.glow=get(mf.glowRef);}if(mf.tattooRef.present()){mf.tattoo=get(mf.tattooRef);}}}
// The materials an assignment draws, over all parts.
inline std::set<std::string> materialsDrawn(const std::vector<PartFile>& parts,const Assignment& a){std::set<std::string> out;std::vector<Submesh> subs;std::vector<Material> rows;
 for(auto& p:parts){activeDraws(p.draws,a,subs,rows);for(auto& r:rows)out.insert(r.name);}return out;}
// ...and the textures swapped onto the game's renderers, which every assignment uses.
inline std::set<std::string> materialsNeeded(const ModelFile& m,const Assignment& a){auto out=materialsDrawn(m.parts,a);for(auto& x:m.swaps)out.insert(x.material);return out;}

// The verified Vulkan skinning shader takes the same weight and joint layout already produced by the
// converter. The two vertex streams follow the captured Unity Vulkan layouts, not the imported DX bindings.
struct VulkanSkinPayload {
 // RGBA8 followed by up to four float2 UV sets. Keep the existing zero-filled UV1 for single-UV meshes.
 static constexpr unsigned baseAttributeStride=20,maxAttributeStride=36;
 unsigned attributeStride=baseAttributeStride;
 unsigned pcMatrixView=0;
 uint32_t vertices=0,indexBytes=2,requiredBones=0;Bytes rest,weights,attributes,indices;std::vector<Submesh> slots{Submesh{},Submesh{}};
};
struct VulkanAttributes {
 const Bytes *color=nullptr,*tangent=nullptr;
 std::array<const Bytes*,4> uv{};
 unsigned stride=VulkanSkinPayload::baseAttributeStride;
 explicit VulkanAttributes(const PartGeometry* part){
  if(!part)return;
  uv[0]=&part->geo.uvs;
  for(const auto& c:part->channels){
   if(c.first==".colors")color=&c.second;
   else if(c.first==".tangents")tangent=&c.second;
   else if(c.first==".uv2")uv[1]=&c.second;
   else if(c.first==".uv3")uv[2]=&c.second;
   else if(c.first==".uv4")uv[3]=&c.second;
  }
  for(unsigned i=0;i<uv.size();++i)if(uv[i]){
   require(uv[i]->size()==size_t(part->geo.n)*8,"Vulkan：UV 通道长度无效");
   stride=std::max(stride,4+8*(i+1));
  }
 }
};
inline void packVulkanVertices(const PartGeometry& part,const VulkanAttributes& attrs,VulkanSkinPayload& out,size_t offset,const std::vector<int>& mapping){
 const auto& g=part.geo;const auto n=g.n;
 const auto *color=attrs.color,*tangent=attrs.tangent;
 require(color&&tangent&&color->size()==size_t(n)*4&&tangent->size()==size_t(n)*16&&
  g.positions.size()==size_t(n)*12&&g.normals.size()==size_t(n)*12&&part.weights.size()==size_t(n)*32,
  "Vulkan：缺少原着色器需要的顶点通道");

 if(part.pcMatrixView){
  require(mapping.empty()&&(!out.pcMatrixView||out.pcMatrixView==part.pcMatrixView),"PC 矩阵视图不能与其他骨骼映射合并");
  out.pcMatrixView=part.pcMatrixView;
 }
 if(mapping.empty()){out.weights.insert(out.weights.end(),part.weights.begin(),part.weights.end());}
 else{Skin skin{part.weights,part.used};remap(skin,mapping);out.weights=std::move(skin.data);}
 for(size_t i=0;i<n;i++){
  auto* p=out.rest.data()+40*(offset+i);std::memcpy(p,g.pos()+12*i,12);std::memcpy(p+12,g.norm()+12*i,12);std::memcpy(p+24,tangent->data()+16*i,16);
  auto* a=out.attributes.data()+out.attributeStride*(offset+i);std::memcpy(a,color->data()+4*i,4);
  for(unsigned j=0;j<attrs.uv.size();++j)if(attrs.uv[j])std::memcpy(a+4+8*j,attrs.uv[j]->data()+8*i,8);
  auto* w=out.weights.data()+32*(offset+i);
  for(size_t k=0;k<4;k++){
   const auto joint=u32(w+16+4*k);
   if(f32(w+4*k)>0&&part.pcMatrixView&&joint>=part.pcMatrixView){
    // A direct D3D structured-buffer read outside the verified PC view contributes the zero matrix.
    // Only the private upload changes. Other coefficients keep their magnitude.
    std::memset(w+4*k,0,4);std::memset(w+16+4*k,0,4);
   }else if(f32(w+4*k)>0)out.requiredBones=std::max(out.requiredBones,joint+1);
   else std::memset(w+16+4*k,0,4);
  }
 }
}
inline VulkanSkinPayload packVulkanSkin(const PartFile& part,const Assignment& defaults,unsigned slots,const std::vector<int>& mapping={},
                                        bool keepDrawRanges=false,bool includeTransparency=false){
 const auto& g=part.geo;
 const auto* extra=includeTransparency?part.transparency.get():nullptr;
 const auto n=g.n+(extra?extra->geo.n:0);
 require(n&&n<=model::maxVertices&&slots&&slots<=model::maxSlot,"Vulkan：网格或槽位数超限");
 require(!extra||(keepDrawRanges&&mapping.empty()),"Vulkan：独立透明几何需要实时索引与骨骼");
 VulkanSkinPayload out;out.vertices=n;out.slots.resize(slots);out.indexBytes=n>65535?4:2;
 const VulkanAttributes base(&part),layer(extra);
 out.attributeStride=std::max(base.stride,layer.stride);
 out.rest.resize(size_t(n)*40);out.attributes.resize(size_t(n)*out.attributeStride);out.weights.reserve(size_t(n)*32);
 packVulkanVertices(part,base,out,0,mapping);
 if(extra&&extra->geo.n){packVulkanVertices(*extra,layer,out,g.n,{});}
 auto copyIndices=[&](const Geometry& mesh,uint32_t start,uint32_t count,uint32_t offset){
  require(start<=mesh.ni&&count<=mesh.ni-start,"Vulkan：绘制范围无效");
  for(uint32_t j=0;j<count;j++){
   const auto local=u32(mesh.idx()+4ull*(start+j));require(local<mesh.n,"Vulkan：索引越界");
   const auto v=local+offset;
   for(unsigned b=0;b<out.indexBytes;b++)out.indices.push_back(uint8_t(v>>(b*8)));
  }
 };
 if(keepDrawRanges){
  out.indices.reserve(size_t(g.ni+(extra?extra->geo.ni:0))*out.indexBytes);
  copyIndices(g,0,g.ni,0);
  if(extra){copyIndices(extra->geo,0,extra->geo.ni,g.n);}
  return out;
 }
 std::vector<Submesh> subs;std::vector<Material> rows;activeDraws(part.draws,defaults,subs,rows);
 for(size_t slot=0;slot<out.slots.size();slot++){
  auto& range=out.slots[slot];range.start=unsigned(out.indices.size()/out.indexBytes);
  for(size_t i=0;i<subs.size();i++)if(rows[i].slot==slot){const auto& sub=subs[i];copyIndices(g,sub.start,sub.count,0);
   range.count+=sub.count;}
  require(range.count%3==0,"Vulkan：绘制必须为三角形");
 }
 require(!out.indices.empty(),"Vulkan：当前款式没有绘制命令");
 return out;
}
inline VulkanSkinPayload packPaimonSkin(const PartFile& part,const Assignment& defaults){
 require(part.sourceBones.size()==72&&part.sourceBinds.size()==72*64,"Vulkan 派蒙：缺少原版 72 骨骼");
 uint32_t names=0;for(const auto& b:part.sourceBones)names=crc32(reinterpret_cast<const uint8_t*>(b.c_str()),b.size()+1,names);
 // Hashes derived from assets/offline-skeletons.json, NPC_Kanban_Paimon/Body (8397 vertices).
 require(names==0x1a5d6c7fu&&crc32(part.sourceBinds.data(),part.sourceBinds.size())==0x298569b2u,"Vulkan 派蒙：骨骼顺序或绑定姿势与已验明的原版调色板不同");
 return packVulkanSkin(part,defaults,2);
}

// ---------------------------------------------------------------- learned.json (runtime-written)
struct Learned {unsigned id=0;std::map<std::string,Fingerprint> targets;};
inline Learned learnedOf(const Json& j){Learned l;require(j.type==Json::Object&&j.at("format").type==Json::String&&j.at("format").string=="gibox-learned","learned.json：格式不符");
 if(j.at("id").type!=Json::Null){l.id=unsigned(juint(j,"id",0,10001999));require(l.id==0||l.id>=10000000,"learned.json：id 无效");}
 const auto& t=j.at("targets");if(t.type!=Json::Null){require(t.type==Json::Object&&t.object.size()<=model::maxParts,"learned.json：targets 无效");for(auto& kv:t.object){require(safeName(kv.first),"learned.json：部件名称无效");l.targets[kv.first]=fingerprintOf(kv.second);}}
 return l;}
inline Learned readLearned(const std::string& dir){auto f=dir+"/learned.json";if(!exists(f))return {};try{return learnedOf(JsonParser(text(f)).parse());}catch(const std::exception&){return {};}}
inline std::string learnedJson(const Learned& l){std::string s="{\"format\":\"gibox-learned\",\"version\":1,\"id\":"+std::to_string(l.id)+",\"targets\":{";bool first=true;
 for(auto& kv:l.targets){s+=(first?"":",")+quote(kv.first)+":"+fingerprintJson(kv.second);first=false;}return s+"}}\n";}

// ---------------------------------------------------------------- skeleton library (runtime-written, read by the converter)
struct SkeletonRenderer {std::string name;Fingerprint target;std::vector<std::string> bones;std::vector<int> parents;Bytes bindposes;};
// A capture is accepted as a whole. A renderer with a missing bone, cyclic hierarchy or unusable matrix must not
// silently disappear from a library record while another renderer makes the export look successful.
inline void validateSkeleton(unsigned id,const std::vector<SkeletonRenderer>& renderers){
 require(id>=10000000&&id<=10001999&&!renderers.empty()&&renderers.size()<=64,"骨骼库：角色或渲染器列表无效");std::set<std::string> names;
 for(auto& r:renderers){size_t n=r.bones.size();require(safeName(r.name)&&names.insert(r.name).second,"骨骼库：渲染器名称无效或重复");
  require(n>0&&n<=512&&r.parents.size()==n&&r.bindposes.size()==64*n&&r.target.bones==n,"骨骼库：骨骼或绑定姿势数量不符："+r.name);
  require(r.target.vertices>0&&r.target.vertices<=model::maxVertices&&r.target.submeshes>0&&r.target.submeshes<=64&&!lowerLod(r.target.mesh),"骨骼库：网格信息无效："+r.name);
  for(size_t i=0;i<n;i++){auto& bn=r.bones[i];require(!bn.empty()&&bn.size()<=256&&bn.find_first_of("\t\r\n")==bn.npos,"骨骼库：骨骼名称无效："+r.name);
   int p=r.parents[i];require(p>=-1&&(p<0||size_t(p)<n),"骨骼库：父骨骼编号超出范围："+r.name);
   size_t steps=0;for(int k=int(i);k>=0;k=r.parents[size_t(k)]){require(size_t(k)<n&&++steps<=n,"骨骼库：父骨骼形成循环："+r.name);}
   double a[16];for(int j=0;j<16;j++){a[j]=f32(r.bindposes.data()+64*i+4*j);require(std::isfinite(a[j]),"骨骼库：绑定姿势含非有限数值："+r.name);}
   double det=a[0]*(a[5]*a[10]-a[9]*a[6])-a[4]*(a[1]*a[10]-a[9]*a[2])+a[8]*(a[1]*a[6]-a[5]*a[2]);
   require(std::isfinite(det)&&std::abs(det)>1e-12&&std::abs(a[15])>1e-12,"骨骼库：绑定姿势不可逆："+r.name);
  }
 }
}
// Read back by the runtime: a character showing only a lower level of detail (the world Traveler on some devices) can
// build on it when its bones and bindposes are exactly the full mesh's recorded here.
inline std::vector<SkeletonRenderer> readSkeleton(const std::string& file,std::string* root=nullptr,unsigned expectedId=0,std::string* build=nullptr){auto b=read(file,64*1024*1024);auto j=JsonParser(std::string(b.begin(),b.end())).parse();
 if(build)*build=j.at("build").string;
 if(expectedId)require(juint(j,"id",10000000,10001999)==expectedId,"骨骼库角色不一致");
 if(root){*root=j.at("root").type==Json::String?j.at("root").string:"";}
 require(j.type==Json::Object&&j.at("format").type==Json::String&&j.at("format").string=="gibox-skeleton","skeleton.json：不是 GIBox 骨骼库");std::vector<SkeletonRenderer> out;
 for(auto& r:jarr(j,"renderers",1,64)){SkeletonRenderer x;x.name=jstr(r,"name",256);x.target=fingerprintOf(jfield(r,"target"));
  for(auto& n:jarr(r,"bones",1,512)){require(n.type==Json::String,"skeleton.json：骨骼名称无效");x.bones.push_back(n.string);}
  if(expectedId)for(const auto& parent:jarr(r,"parents",x.bones.size(),x.bones.size())){
   require(parent.type==Json::Number&&parent.number>=-1&&parent.number<double(x.bones.size())&&
           parent.number==std::floor(parent.number),"骨骼库父骨骼编号无效");
   x.parents.push_back(int(parent.number));
  }
  for(auto& p:jarr(r,"bindposes",16*x.bones.size(),16*x.bones.size())){require(p.type==Json::Number,"skeleton.json：绑定姿势无效");float f=float(p.number);auto at=x.bindposes.size();x.bindposes.resize(at+4);std::memcpy(x.bindposes.data()+at,&f,4);}
  out.push_back(std::move(x));}
 if(expectedId)validateSkeleton(expectedId,out);
 return out;}
// Exact, bounded comparison of successive engine captures; matrix bytes are kept out of JSON work on the Tick.
inline std::string skeletonStamp(const std::string& root,const std::vector<SkeletonRenderer>& renderers){std::string out=quote(root);
 for(auto& r:renderers){out+=quote(r.name)+fingerprintJson(r.target);for(size_t i=0;i<r.bones.size();i++)out+=quote(r.bones[i])+":"+std::to_string(r.parents[i])+";";
  out.append(reinterpret_cast<const char*>(r.bindposes.data()),r.bindposes.size());}return out;}
inline std::string skeletonJson(unsigned id,const std::string& root,const std::vector<SkeletonRenderer>& renderers){
 validateSkeleton(id,renderers);
 std::string s="{\"format\":\"gibox-skeleton\",\"version\":1,\"id\":"+std::to_string(id)+",\"root\":"+quote(root)+",\"renderers\":[";
 for(size_t r=0;r<renderers.size();r++){auto& x=renderers[r];require(x.bindposes.size()==64*x.bones.size()&&x.parents.size()==x.bones.size(),"骨骼库：记录不完整");
  s+=std::string(r?",":"")+"{\"name\":"+quote(x.name)+",\"target\":"+fingerprintJson(x.target)+",\"bones\":[";
  for(size_t i=0;i<x.bones.size();i++){s+=std::string(i?",":"")+quote(x.bones[i]);}s+="],\"parents\":[";
  for(size_t i=0;i<x.parents.size();i++){s+=std::string(i?",":"")+std::to_string(x.parents[i]);}s+="],\"bindposes\":[";
  for(size_t i=0;i<x.bindposes.size();i+=4){float f=f32(x.bindposes.data()+i);require(std::isfinite(f),"骨骼库：绑定姿势含非有限数值");s+=std::string(i?",":"")+jnumber(f);}s+="]}";}
 return s+"]}\n";}
}
