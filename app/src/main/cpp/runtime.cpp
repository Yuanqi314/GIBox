#include "portable_synthesis.hpp"
#include <array>
#include <utility>
#include "runtime.hpp"
#include "ui_input.hpp"
#include "uid_hide.hpp"
#include "camera_fade.hpp"
#include "scene_distance.hpp"
#include "model.hpp"
#include "logfmt.hpp"
#include "texture_diag.hpp"
#include "logic_game.hpp"
#include "vk_capture.hpp"
#include <chrono>
#include <sstream>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <elf.h>
#include <fcntl.h>
#include <filesystem>
#include <string_view>
#include <mutex>
#include <optional>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <thread>
#include <tuple>
namespace ms {
namespace {
bool alive(Ptr p){return p&&load<Ptr>(p+0x10);}
uint64_t length(Ptr p,uint64_t max){require(p!=0,"托管数组为空");auto n=load<uint64_t>(p+0x18);require(n<=max,"托管数组超出上限（长度 "+std::to_string(n)+"，上限 "+std::to_string(max)+"）");return n;}
std::vector<Ptr> pointers(Ptr p,size_t max){auto n=length(p,max);std::vector<Ptr> out(n);if(n)std::memcpy(out.data(),reinterpret_cast<void*>(p+0x20),n*8);return out;}
Bytes arrayBytes(Ptr p,size_t stride,size_t max){auto n=length(p,max);Bytes b(n*stride);if(!b.empty())std::memcpy(b.data(),reinterpret_cast<void*>(p+0x20),b.size());return b;}
int threadId(){static thread_local int id=int(::syscall(SYS_gettid));return id;}
uint64_t clockMs(){return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
std::string hex(uint64_t v){char b[24];std::snprintf(b,sizeof(b),"0x%llx",static_cast<unsigned long long>(v));return b;}

// ---------------------------------------------------------------- files (worker side)
// keys: the App's presses of a model's [Key] sections (model.json logic.keys), numbered; each is taken once, by number.
// select: a cycle's preset by index (the App's direct choice); hold: 1 down, 2 up (a hold key as an on / off switch).
struct KeyPress {long long seq=0;size_t file=0;std::string section;bool back=false;int select=-1,hold=0;uint64_t expires=0;bool operator==(const KeyPress& o)const{return expires==o.expires&&seq==o.seq&&file==o.file&&section==o.section&&back==o.back&&select==o.select&&hold==o.hold;}};
struct TexModControl {std::string paimonTextureMod,paimonMeshMod;bool capture=false,paimonTint=false;vkcap::Mode hash=vkcap::Mode::Off;std::vector<std::string> vulkanCompatibility;};
struct ControlState {bool vulkanPerf=false;int sceneDistancePercent=100;std::string loadingFit="original";cameraFade::Mode cameraFadeMode=cameraFade::Mode::Original;TexModControl tex;bool enabled=false,hideUid=false,synthesisButton=false;int logLevel=int(Level::Info);std::vector<std::string> selected;long long exportBones=0,refreshBones=0,gimiGuideRequest=0;unsigned refreshBonesCharacter=0;std::map<std::string,std::map<std::string,int>> variables;std::map<std::string,std::vector<KeyPress>> keys;vkcap::SkinChoiceEdits variableEdits;};
ControlState parseControl(const std::string& raw){
 Json c=JsonParser(raw).parse();require(c.type==Json::Object,"control.json 不是对象");ControlState s;
 const auto& a=c.at("selected");require(a.type==Json::Array,"selected 列表无效");
 for(auto& v:a.array){require(v.type==Json::String&&!v.string.empty()&&v.string.find('/')==v.string.npos&&v.string!="."&&v.string!="..","selected 名称无效");s.selected.push_back(v.string);}
 auto integerOf=[](const Json& j){if(j.type==Json::Null)return 0LL;require(j.type==Json::Number&&std::floor(j.number)==j.number&&std::abs(j.number)<=9007199254740991.,"control.json 计数值无效");return static_cast<long long>(j.number);};
 s.enabled=c.at("enabled").type==Json::Bool&&c.at("enabled").boolean;s.exportBones=integerOf(c.at("exportBones"));
 s.gimiGuideRequest=integerOf(c.at("gimiGuideRequest"));
 s.vulkanPerf=jbool(c.at("experiments"),"vulkanPerf",false);
 const auto& distance=c.at("sceneDistancePercent");
 if(distance.type==Json::Number)s.sceneDistancePercent=sceneDistance::percent(distance.number);
 if(c.at("cameraFade").type==Json::String)s.cameraFadeMode=cameraFade::fromName(c.at("cameraFade").string);
 const auto& synthesis=c.at("synthesisButton");s.synthesisButton=synthesis.type==Json::Bool&&synthesis.boolean;
 s.hideUid=c.at("hideUid").type==Json::Bool&&c.at("hideUid").boolean;
 const auto& fit=c.at("loadingFit");if(fit.type==Json::String&&(fit.string=="original"||fit.string=="cover"||fit.string=="stretch"))s.loadingFit=fit.string;
 s.refreshBones=integerOf(c.at("refreshBones"));auto refreshId=integerOf(c.at("refreshBonesCharacter"));
 require(s.refreshBones>=0&&(!s.refreshBones||(refreshId>=10000000&&refreshId<=10001999)),"骨骼重采的角色或请求无效");
 if(s.refreshBones){s.refreshBonesCharacter=unsigned(refreshId);}
 const auto& vars=c.at("variables");require(vars.type==Json::Object||vars.type==Json::Null,"variables 不是对象");
 for(auto& model:vars.object){require(model.second.type==Json::Object,"variables 不是对象");for(auto& kv:model.second.object){require(kv.first.size()>1&&kv.first[0]=='$',"变量名无效");auto n=integerOf(kv.second);require(std::abs(n)<=1000000,"变量值无效");s.variables[model.first][kv.first]=int(n);}}
 s.variableEdits=vkcap::skinChoiceEditsOf(c);
 const auto& keys=c.at("keys");require(keys.type==Json::Object||keys.type==Json::Null,"keys 不是对象");
 for(auto& model:keys.object){require(model.second.type==Json::Array&&model.second.array.size()<=32,"按键列表无效");
  for(auto& k:model.second.array){require(k.type==Json::Object,"按键项无效");KeyPress x;x.seq=integerOf(k.at("seq"));auto file=integerOf(k.at("file"));require(x.seq>0&&file>=0&&file<64,"按键序号或文件无效");x.file=size_t(file);
   require(k.at("section").type==Json::String&&!k.at("section").string.empty()&&k.at("section").string.size()<=256,"按键段名无效");x.section=k.at("section").string;x.back=k.at("back").type==Json::Bool&&k.at("back").boolean;
   if(k.at("select").type==Json::Number){auto i=integerOf(k.at("select"));require(i>=0&&i<INT32_MAX,"按键 select 无效");x.select=int(i);}
   if(k.at("hold").type==Json::String){require(k.at("hold").string=="down"||k.at("hold").string=="up","按键 hold 无效");x.hold=k.at("hold").string=="down"?1:2;}
   if(k.at("expires").type==Json::Number){auto until=integerOf(k.at("expires"));if(until>0)x.expires=uint64_t(until);}
   s.keys[model.first].push_back(x);}}
 s.logLevel=logThreshold(c);
 const auto& t=c.at("textureMods");if(t.type==Json::Object){
  s.tex.hash=vkcap::modeFrom(t.at("hashMode").type==Json::String?t.at("hashMode").string:std::string(),t.at("ibHash").type==Json::Bool&&t.at("ibHash").boolean,t.at("capture").type==Json::Bool&&t.at("capture").boolean);
  s.tex.capture=s.tex.hash>=vkcap::Mode::Collect;
  s.tex.paimonTint=t.at("vulkanPaimonTint").type==Json::Bool&&t.at("vulkanPaimonTint").boolean;
  if(t.at("vulkanPaimonTextures").type==Json::String)s.tex.paimonTextureMod=t.at("vulkanPaimonTextures").string;
  if(t.at("vulkanPaimonModel").type==Json::String)s.tex.paimonMeshMod=t.at("vulkanPaimonModel").string;
  for(const auto& name:t.at("vulkanSkinCompatibility").array){if(name.type==Json::String)s.tex.vulkanCompatibility.push_back(name.string);}
 }
 return s;
}
struct ModelInfo {std::string name,stamp,outfit;unsigned id=0;Variants variants;When replaceWhen;std::vector<std::pair<unsigned,std::string>> lodTargets;};
// model.json is written last and the converter swaps the whole folder in: a new conversion is a new file (inode), even
// where the storage keeps only coarse modification times. Inode, time and size decide whether the folder is read again.
std::string stampOf(const std::string& file){
 struct stat st{};require(::stat(file.c_str(),&st)==0,"无法读取文件状态："+file);
 return std::to_string(static_cast<unsigned long long>(st.st_ino))+":"+std::to_string(static_cast<long long>(st.st_mtim.tv_sec))+"."+std::to_string(static_cast<long long>(st.st_mtim.tv_nsec))+":"+std::to_string(static_cast<long long>(st.st_size));
}
std::vector<ModelInfo> scanModels(const std::string& root,std::map<std::string,ModelInfo>& cache){
 std::vector<ModelInfo> out;std::map<std::string,ModelInfo> next;std::error_code ec;
 for(auto& d:std::filesystem::directory_iterator(root,ec)){
  if(!d.is_directory(ec)){continue;}auto name=d.path().filename().string();if(name.empty()||name[0]=='.')continue;auto path=d.path().string();
  try{for(const auto& component:modelBundleParts(path)){
   try{
    const auto manifest=component+"/model.json";if(!exists(manifest))continue;
    const auto stamp=stampOf(manifest);const auto it=cache.find(component);
    if(it!=cache.end()&&it->second.stamp==stamp){next[component]=it->second;out.push_back(it->second);continue;}
    auto summary=readSummary(component);
    ModelInfo model{name,stamp,summary.outfit,summary.id,summary.variants,summary.replaceWhen,std::move(summary.lodTargets)};
    if(!model.id&&!summary.resourceOnly)model.id=readLearned(component).id;
    next[component]=model;out.push_back(std::move(model));
   }catch(const std::exception&){}
  }}catch(const std::exception&){}
 }
 cache.swap(next);std::sort(out.begin(),out.end(),[](auto& a,auto& b){return a.name<b.name;});return out;
}
// skeletons/<name>/skeleton.json, verified before an atomic file replacement; keep the last good record on failure.
void writeSkeleton(const std::string& root,const std::string& name,bool replace,const std::string& json){
 auto dest=root+"/"+name;if(!replace)require(!exists(dest),"骨骼导出目录已存在");std::filesystem::create_directories(dest);
 auto file=dest+"/skeleton.json",tmp=file+".tmp";
 {std::ofstream out(tmp,std::ios::binary|std::ios::trunc);out.write(json.data(),std::streamsize(json.size()));out.flush();require(bool(out),"骨骼记录写入失败："+tmp);}
 require(text(tmp)==json,"骨骼记录临时文件校验失败");std::filesystem::rename(tmp,file);
 require(text(file)==json,"骨骼记录回读校验失败");
}
void writeAtomic(const std::string& file,const std::string& body){write(file+".tmp",body);std::filesystem::rename(file+".tmp",file);}
void vulkanLog(const std::string& shared,const std::string& event,const std::string& detail) noexcept {
 try {
  const auto level=levelOf(event);
  if(int(level)>=logThresholdOf(shared)){appendLog(shared,logLine("vulkan-control",level,event+' '+detail));}
 } catch(const std::exception&) {}
}
std::string hex8(uint32_t v){char b[12];std::snprintf(b,sizeof b,"%08x",v);return b;}
// Draw identities belong to the Vulkan stream. Report them even on an
// unknown game build or while the Unity tick is suspended.
template<class Emit> void reportVulkanDraws(vkcap::Tracker& capture,bool summary,Emit emit){
  for(const auto& draw:capture.takeDraws()){
   emit("vulkan-draw",hex8(draw.hash)+"：索引上传 #"+std::to_string(draw.upload)+"，缓冲 "+hex(draw.buffer)+"，上传偏移 "+std::to_string(draw.uploadOffset)+
    "，绑定偏移 "+std::to_string(draw.bindOffset)+"，firstIndex "+std::to_string(draw.first)+"，上传内起点 "+std::to_string(draw.relativeFirst)+
    "，indexCount "+std::to_string(draw.count)+"，indexBits "+std::to_string(draw.indexBits)+"，vertexOffset "+std::to_string(draw.baseVertex)+
    "，instanceCount "+std::to_string(draw.instances)+"，firstInstance "+std::to_string(draw.firstInstance));
  }
  if(summary){
   auto stats=capture.stats();std::string targets;
   for(const auto& p:capture.drawStats()){if(!p.uploads&&!p.draws)continue;if(targets.size()>256){targets+=" …";break;}targets+=(targets.empty()?"":"，")+hex8(p.hash)+"：上传 "+std::to_string(p.uploads)+" / 绘制样本 "+std::to_string(p.draws);}
   emit("vulkan-draw-status","函数查询已包装 "+std::to_string(stats.wrapped)+
    " 次，Vulkan 设备创建 "+std::to_string(capture.deviceCreates.load(std::memory_order_relaxed))+
    " 次，队列提交 "+std::to_string(capture.queueSubmits.load(std::memory_order_relaxed))+
    " 次，索引上传 "+std::to_string(stats.uploads)+" 次，哈希命中 "+std::to_string(stats.drawProbeUploads)+" 次，vkCmdDrawIndexed "+std::to_string(stats.indexedDraws)+" 次；"+targets);
  }
}
// Loading screens continue to submit Vulkan work even while Runtime::tick is suspended.
// Drain each bounded window exactly once, from the independent control loop when present.
template<class Emit> void reportVulkanResources(vkcap::Tracker& capture,Emit emit){
  auto images=capture.takeImageSamples();
  if(!images.empty()&&images.front().find("uploads=")==0){
   std::istringstream fields(images.front());
   std::string summary,field;
   while(fields>>field)if(field.size()>2&&field.compare(field.size()-2,2,"=0")!=0){
    if(!summary.empty())summary+=" ";
    summary+=field;
   }
   if(!summary.empty())emit("vulkan-image-resource",summary);
  }
  const auto samples=capture.takeResourceSamples();
  if(!samples.empty()){
   std::string detail;
   for(const auto& sample:samples){
    if(detail.size()>180){detail+=" …";break;}
    if(!detail.empty())detail+=" ";
    detail+=vkcap::resourceSlotName(sample.identity.slot)+"="+hex8(sample.identity.hash);
   }
   emit("vulkan-resource",std::to_string(samples.size())+" 项 "+detail);
  }
}
void vulkanSettings(const ControlState& ctl,bool openGuide,bool choicesChanged,bool finishLogic){
 auto& capture=vkcap::tracker();
 std::unique_lock<std::shared_mutex> lock(capture.registryMutex);
 if(ctl.vulkanPerf&&capture.perf.enabled.load(std::memory_order_relaxed)&&ctl.enabled!=capture.perf.replacing){
  capture.noteTextureEvent("vulkan-perf",capture.perf.report());
 }
 capture.perf.configure(ctl.vulkanPerf,ctl.enabled);
 if(openGuide||!ctl.enabled){capture.openGimiGuide.store(openGuide,std::memory_order_relaxed);}
   if(capture.renderTextures)capture.setRenderReplacement(ctl.enabled,ctl.selected,ctl.loadingFit);
   if(choicesChanged||!std::atomic_load(&capture.skinChoices))capture.setSkinChoices(ctl.variables,ctl.variableEdits);
   if(capture.allSkins){
    capture.setSkinReplacement(ctl.enabled,true,ctl.selected);
    if(finishLogic&&!ctl.enabled){capture.publishLogicStatus({});capture.takeSkinKeys();}
   }else capture.setPaimonReplacement(ctl.enabled,ctl.tex.paimonTint,capture.skinnedModel?ctl.tex.paimonMeshMod:ctl.tex.paimonTextureMod);

}
 bool flushLogicPersist(const std::string& shared){
  auto& capture=vkcap::tracker();
  const auto dir=shared+"/logic-persist/";
  const auto saves=capture.logicSaves(dir);
  for(const auto& [file,state]:saves){
   const auto label=std::filesystem::path(file).stem().string();
   try{
    std::filesystem::create_directories(dir);
    writeAtomic(file,logicPersistText(state->main,state->values,state->appEdits));
    capture.logicWritten(file,state);
    if(!state->trace.empty())vulkanLog(shared,"vulkan-public-persist","written=1 "+state->trace);
    vulkanLog(shared,"logic-persist-saved",label+"：已保存持久变量 "+std::to_string(state->values.size())+" 个");
   }catch(const std::exception& ex){
    if(!state->trace.empty())vulkanLog(shared,"vulkan-public-persist","written=0 "+state->trace);
    vulkanLog(shared,"logic-persist-error",label+"："+ex.what());
   }
  }
  return !saves.empty();
 }
void routeVulkanKeys(const ControlState& ctl,std::map<std::string,long long>& keySeen){
  auto& capture=vkcap::tracker();
  if(ctl.keys.empty()||!capture.allSkins||!capture.routesReady.load(std::memory_order_acquire))return;
  std::vector<vkcap::SkinKey> keys;
  for(const auto& [mod,input]:ctl.keys){
   auto& seen=keySeen[mod];
   if(std::none_of(input.begin(),input.end(),[&](const auto& key){return key.seq>seen;}))continue;
   const bool active=ctl.enabled&&std::find(ctl.selected.begin(),ctl.selected.end(),mod)!=ctl.selected.end();
   if(active&&!capture.hasSkin(mod)&&!capture.ownsRenderMod(mod))continue;
   for(const auto& key:input){
    if(key.seq<=seen)continue;
    seen=key.seq;
    if(active){keys.push_back({mod,key.section,key.file,key.select,key.hold,key.back,uint64_t(key.seq),key.expires,ctl.logLevel==int(Level::Debug)});}
   }
  }
  if(!keys.empty()){capture.queueSkinKeys(std::move(keys));}
 }
std::string logicStatusJson(std::string json,const ControlState& ctl){
  auto logic=ctl.enabled?vkcap::tracker().logicStatus():std::map<std::string,vkcap::ModelLogicStatus>{};
  std::string ks,vars,results;
  auto keysOf=[&](const auto& name,const auto& keys){
   std::string one;
   for(const auto& k:keys)one+=std::string(one.empty()?"":",")+"{\"file\":"+std::to_string(k.file)+",\"section\":"+quote(k.name)+",\"current\":"+std::to_string(k.current)+",\"active\":"+(k.active?"true":"false")+",\"matches\":"+(k.matches?"true":"false")+
     ",\"available\":"+std::to_string(k.available)+",\"choices\":"+std::to_string(k.choices)+"}";
   ks+=std::string(ks.empty()?"":",")+quote(name)+":["+one+"]";
  };
  for(const auto& [name,model]:logic){
   if(std::find(ctl.selected.begin(),ctl.selected.end(),name)==ctl.selected.end())continue;
   keysOf(name,model.keys);
   if(model.seq)results+=std::string(results.empty()?"":",")+quote(name)+":{\"seq\":"+std::to_string(model.seq)+",\"result\":"+quote(model.result)+"}";
   std::string values;
   for(const auto& [var,value]:model.variables){values+=(values.empty()?"":",")+quote(var)+":"+std::to_string(value);}
   vars+=(vars.empty()?"":",")+quote(name)+":{"+values+"}";
  }
 json.pop_back();
 return json+",\"keys\":{"+ks+"},\"keyResults\":{"+results+"},\"liveVariables\":{"+vars+"}}";
}
void writeShaderSamples(const std::string& dir,size_t first,const std::vector<vkcap::ShaderDrawSample>& samples,
                        const std::string& chunk={}){
 std::filesystem::create_directories(dir);
 std::string complete;
 for(size_t i=0;i<samples.size();i++){
  const auto& sample=samples[i];
  std::ostringstream report;
  std::string formats;
  for(auto format:sample.colorFormats){
   if(!formats.empty()){formats+=',';}
   formats+=std::to_string(format);
  }
  const auto emit=[&](const auto& module,const char* stage)->std::pair<std::string,std::string>{
   if(!module)return {};
   const auto* data=reinterpret_cast<const uint8_t*>(module->data());
   const auto bytes=module->size()*sizeof(uint32_t);
   const auto hash=hex8(vkcap::crc32c(0,data,bytes));
   const auto file=((sample.evidence||!chunk.empty())?"native":std::to_string(first+i))+stage+hash+".spv";
   const auto path=dir+"/"+file;
   if(!std::filesystem::exists(path)){
    if(chunk.empty()){write(path,data,bytes);}
    else{writeAtomic(path,std::string(reinterpret_cast<const char*>(data),bytes));}
   }
   return {file,hash};
  };
  const auto [file,hash]=emit(sample.fragment,"-");
  const auto [vertexFile,vertexHash]=emit(sample.vertex,"-vs-");
  const auto& draw=sample.draw;
  report<<"{\"mod\":"<<quote(sample.mod)<<",\"ib\":"<<quote(draw.iniHash?hex8(*draw.iniHash):"")
        <<",\"slot\":"<<draw.slot<<",\"firstIndex\":"<<draw.first<<",\"indexCount\":"<<draw.count
        <<",\"entry\":"<<quote(sample.entry)<<",\"fragmentCrc32c\":"<<quote(hash)<<",\"file\":"<<quote(file)
        <<",\"vertexEntry\":"<<quote(sample.vertexEntry)<<",\"vertexCrc32c\":"<<quote(vertexHash)<<",\"vertexFile\":"<<quote(vertexFile)
        <<",\"subpass\":"<<sample.subpass<<",\"setCount\":"<<sample.setCount<<",\"colorFormats\":["<<formats<<']';
  if(const auto& probe=sample.probe){
   using Context=vkcap::ShaderDrawSample::ProbeContext;
   report<<",\"geometryShaderEnabled\":"<<(probe->geometryEnabled?"true":"false")
         <<",\"depthAttachment\":"<<quote(probe->depth==Context::Bound?"bound":probe->depth==Context::Empty?"empty":"unknown");
   if(probe->depth==Context::Bound){
    report<<",\"depthFormat\":"<<probe->format<<",\"depthUsage\":"<<probe->usage
          <<",\"depthSamples\":"<<probe->samples<<",\"depthLayout\":"<<probe->layout
          <<",\"depthSize\":["<<probe->width<<','<<probe->height<<']';
   }
  }
  if(const auto& evidence=sample.evidence){
   const auto submitted=evidence->recording?evidence->recording->submitUs.load(std::memory_order_acquire):0;
   if(evidence->recording){
    report<<",\"recording\":"<<evidence->recording->id<<",\"windowCall\":"<<evidence->windowCall
          <<",\"submittedUs\":"<<submitted;
    if(submitted){
     report<<",\"firstQueue\":"<<quote(hex(evidence->recording->queue))
           <<",\"firstSubmitOrder\":"<<evidence->recording->submittedOrder
           <<",\"executionsAtExport\":"<<evidence->recording->submittedCount.load(std::memory_order_relaxed);
    }
   }
   const auto [computeFile,computeHash]=emit(sample.compute,"-cs-");
   constexpr const char* names[]={"draw","drawindexed","drawindirect","drawindexedindirect","dispatch","dispatchindirect",
                                 "drawmulti","drawmultiindexed"};
   report<<",\"label\":"<<quote(evidence->window->label)<<",\"windowStartUs\":"<<evidence->window->startUs
         <<",\"timeUs\":"<<evidence->atUs<<",\"command\":"<<quote(hex(evidence->command))<<",\"pipeline\":"<<quote(hex(evidence->pipeline))
         <<",\"kind\":"<<quote(names[evidence->kind])<<",\"indirectEntry\":"<<evidence->indirectEntry
         <<",\"computeEntry\":"<<quote(sample.computeEntry)<<",\"computeCrc32c\":"<<quote(computeHash)
         <<",\"computeFile\":"<<quote(computeFile)<<",\"arguments\":[";
   for(size_t j=0;j<evidence->arguments.size();++j){
    if(j)report<<',';
    if(evidence->kind==vkcap::EvidenceCall::DrawIndexed&&j==3){report<<int32_t(evidence->arguments[j]);}
    else{report<<evidence->arguments[j];}
   }
   report<<"],\"bindings\":[";
   bool comma=false;
   for(const auto& item:evidence->bindings){
    if(std::exchange(comma,true))report<<',';
    report<<"{\"slot\":"<<quote(vkcap::resourceSlotName(item.slot))<<",\"handle\":"<<quote(hex(item.resource.handle))
          <<",\"generation\":"<<item.resource.generation<<",\"offset\":"<<item.resource.offset<<",\"size\":";
    if(item.resource.size==UINT64_MAX){report<<"null";}else{report<<item.resource.size;}
    report<<",\"hash\":"<<quote(item.hash?hex8(*item.hash):"");
    if(evidence->textureProbe&&evidence->textureProbe->slot==item.slot&&item.hash==evidence->textureProbe->hash)
     report<<",\"validationTexture\":true";
    if(item.set)report<<",\"set\":"<<quote(hex(item.set))<<",\"setGeneration\":"<<item.setGeneration<<",\"dynamicOffset\":"<<item.dynamic;
    if(item.width)report<<",\"width\":"<<item.width<<",\"height\":"<<item.height<<",\"format\":"<<item.format
                       <<",\"mips\":"<<item.mips<<",\"layers\":"<<item.layers<<",\"baseMip\":"<<item.mip<<",\"baseLayer\":"<<item.layer;
    if(item.writer){report<<",\"writeSerial\":"<<item.writer;}
    if(item.slot.kind==vkcap::ResourceKind::Constant){
     const auto* snapshot=submitted?item.uniform.get():nullptr;
     if(evidence->waterMode&&evidence->waterMode->slot==item.slot){
      const auto offset=evidence->waterMode->byte;
      const auto i=offset/4;
      std::optional<uint32_t> bits;
      if(snapshot&&std::string_view(snapshot->source)=="coherent-submit"){
       const auto start=snapshot->id.relative/4;
       if(i>=start&&i-start<snapshot->words.size())bits=snapshot->words[i-start];
      }
      else if(submitted&&i<item.words.size())bits=item.words[i];
      report<<",\"waterModeByte\":"<<offset<<",\"waterModeBits\":"<<(bits?quote(hex8(*bits)):"null");
     }
     if(item.uniform)report<<",\"wordSource\":"<<quote(snapshot?snapshot->source:"unsubmitted");
     report<<",\"words\":";
     if(snapshot&&snapshot->words.size()*4==snapshot->id.bound.size&&std::string_view(snapshot->source)=="coherent-submit"){
      report<<'[';
      for(size_t j=0;j<snapshot->words.size();++j){
       if(j)report<<',';
       report<<quote(hex8(snapshot->words[j]));
      }
      report<<']';
     }else if(item.words.empty()){report<<"null";}
     else{
      report<<'[';
      for(size_t j=0;j<item.words.size();++j){
       if(j)report<<',';
       if(item.words[j]){report<<quote(hex8(*item.words[j]));}else{report<<"null";}
      }
      report<<']';
     }
    }
    report<<'}';
   }
   report<<']';
  }
  if(!sample.fragment&&!sample.compute){report<<",\"reason\":\"缺少已留存的原版 SPIR-V 模块\"";}
  report<<"}\n";
  if(!chunk.empty()&&complete.size()+size_t(report.tellp())>192*1024)break;
  complete+=report.str();
 }
 if(!chunk.empty()){writeAtomic(dir+"/"+chunk,complete);return;}
 std::ofstream file(dir+"/draws.jsonl",std::ios::app);
 file<<complete;file.flush();
 require(bool(file),"无法写入 ShaderRegex 抓取清单");
}

// Advisory record locks work on Android shared storage even where flock
// isn't available. If a session cannot be claimed, never prune its files.
struct ValidationLease {
 static constexpr const char* marker=".gibox-public-cache";
 int fd=-1;
 ValidationLease()=default;
 ValidationLease(const ValidationLease&)=delete;
 ValidationLease& operator=(const ValidationLease&)=delete;
 ~ValidationLease(){if(fd>=0)::close(fd);}
 bool take(const std::filesystem::path& dir,bool create){
  const auto name=dir.filename().string();
  fd=::open((dir/marker).c_str(),O_RDWR|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK|(create?O_CREAT|O_EXCL:0),0600);
  struct stat st{};
  struct flock lock{};
  lock.l_type=F_WRLCK;lock.l_whence=SEEK_SET;
  if(fd<0||::fstat(fd,&st)||!S_ISREG(st.st_mode)||::fcntl(fd,F_SETLK,&lock)<0)return false;
  if(create)return ::write(fd,name.data(),name.size())==ssize_t(name.size());
  char id[64]{};
  return ::pread(fd,id,sizeof(id),0)==ssize_t(name.size())&&std::string_view(id,name.size())==name;
 }
};
bool validationPayload(std::string_view name){
 auto ends=[&](std::string_view suffix){return name.size()>=suffix.size()&&name.substr(name.size()-suffix.size())==suffix;};
 if(ends(".tmp"))name.remove_suffix(4);
 if(name=="session.json"||name=="events.json")return true;
 if(name.substr(0,6)=="draws-"&&ends(".jsonl")&&name.size()>=13&&name.size()<=15)
  return name.substr(6,name.size()-12).find_first_not_of("0123456789")==std::string_view::npos;
 if(name.substr(0,7)!="native-"||!ends(".spv"))return false;
 name.remove_prefix(7);
 if(name.substr(0,3)=="vs-"||name.substr(0,3)=="cs-")name.remove_prefix(3);
 return name.size()==12&&name.substr(0,8).find_first_not_of("0123456789abcdefABCDEF")==std::string_view::npos;
}
void pruneValidation(const std::filesystem::path& base){
 namespace fs=std::filesystem;
 // Locks are per process. Never open another local writer's lease.
 const auto self=std::to_string(::getpid())+"-";
 std::vector<std::pair<fs::file_time_type,fs::path>> old;
 for(const auto& entry:fs::directory_iterator(base)){
  const auto name=entry.path().filename().string();
  const auto dash=name.find('-');
  if(!dash||dash==std::string::npos||dash+1>=name.size()||name.size()>41||name.rfind(self,0)==0||
     name.find_first_not_of("0123456789-")!=std::string::npos||name.rfind('-')!=dash||
     !fs::is_directory(entry.symlink_status()))continue;
  const auto marker=entry.path()/ValidationLease::marker;
  if(fs::is_regular_file(fs::symlink_status(marker)))old.emplace_back(fs::last_write_time(marker),entry.path());
 }
 std::sort(old.rbegin(),old.rend());
 unsigned kept=0;
 for(const auto& dir:old){
  ValidationLease lease;
  if(!lease.take(dir.second,false)||kept++<2)continue;
  for(const auto& item:fs::directory_iterator(dir.second)){
   if(fs::is_regular_file(item.symlink_status())&&validationPayload(item.path().filename().string()))fs::remove(item.path());
  }
  fs::remove(dir.second/ValidationLease::marker);
  std::error_code ec;
  fs::remove(dir.second,ec); // Unrelated or user-added files always survive.
 }
}

// This worker continues across loading screens. No filesystem access in Draw,
// dispatch, QueueSubmit or Present. The user exports one bounded session.
struct PublicAuditWriter {
 ValidationLease lease;
 std::string dir;
 uint64_t at=0,epoch=0,lastEvent=0;
 uint64_t savedWindows=0;
 void poll(vkcap::Tracker& capture,const std::string& shared,uint64_t now){
  if(!capture.publicAudit.enabled||now<at)return;
  at=now+1000;
  const auto base=shared+"/public-validation";
  if(dir.empty()){
   const auto name=std::to_string(::getpid())+"-"+std::to_string(clockMs());
   const auto next=base+"/"+name;
   std::filesystem::create_directories(next);
   writeAtomic(next+"/session.json","{\"version\":1,\"session\":"+quote(name)+
    ",\"clock\":\"monotonic_us\",\"origin\":\"vulkan\",\"startUs\":"+std::to_string(vkcap::PublicAudit::nowUs())+
    ",\"subject\":\"Tracking,HealthBar,Offset\",\"submittedUsZero\":\"unconfirmed\","
    "\"order\":\"first successful host submission per recording, not GPU completion\","
    "\"windowCall\":\"sampled recording order, gaps can include uncaptured operations\"}");
   writeAtomic(base+"/latest.txt",name);
   dir=next;
   try{if(lease.take(dir,true))pruneValidation(base);}
   catch(const std::filesystem::filesystem_error&){capture.publicAudit.once("storage","Session cache cleanup incomplete");}
   capture.publicAudit.event("session","Public component verification started");
  }
  auto samples=capture.takeShaderDraws();
  if(!samples.empty()){
   // Retain the first Offset/module observations even in a busy HUD window.
   std::stable_partition(samples.begin(),samples.end(),[](const auto& sample){return !sample.evidence;});
   const unsigned slot=vkcap::PublicAudit::windowSlot(savedWindows++);
   writeShaderSamples(dir,0,samples,"draws-"+std::to_string(slot)+".jsonl");
  }
  const auto snapshot=capture.publicAudit.snapshot(lastEvent);
  if(snapshot.serial){
   std::string events="{\"version\":1,\"serial\":"+std::to_string(snapshot.serial)+",\"dropped\":"+
    std::to_string(snapshot.dropped)+",\"panel\":"+quote(snapshot.display)+",\"events\":[";
   for(const auto& row:snapshot.entries){
    if(events.back()!='[')events+=',';
    events+="{\"n\":"+std::to_string(row.serial)+",\"timeUs\":"+std::to_string(row.us)+
            ",\"kind\":"+quote(row.kind)+",\"detail\":"+quote(row.detail)+"}";
   }
   writeAtomic(dir+"/events.json",events+"]}");
   lastEvent=snapshot.serial;
  }
  capture.publicWindow(epoch++);
 }
};
struct VulkanControlState {
 ControlState ctl;
 std::map<std::string,long long> keys;
 bool initialized=false;
 void apply(ControlState next){
  if(!initialized){for(const auto& [name,events]:next.keys)for(const auto& event:events){keys[name]=std::max(keys[name],event.seq);}}
  const bool open=initialized&&next.enabled&&next.gimiGuideRequest>ctl.gimiGuideRequest;
  const bool choices=next.variables!=ctl.variables||next.variableEdits!=ctl.variableEdits;
  const bool finish=ctl.selected!=next.selected||(ctl.enabled&&!next.enabled);
  ctl=std::move(next);initialized=true;
  vulkanSettings(ctl,open,choices,finish);
 }
 void route(){routeVulkanKeys(ctl,keys);}
};

// Background thread for all file work. With threaded=false every job runs inline (host tests).
class Worker {
 bool threaded;std::mutex m;std::condition_variable cv;std::deque<std::function<void()>> jobs;bool stopping=false;std::thread thread;std::function<void()> periodic;
 static void run(const std::function<void()>& f){try{if(f)f();}catch(...){}}
 void loop(){auto last=std::chrono::steady_clock::now()-std::chrono::seconds(1);
  while(true){std::function<void()> f;{std::unique_lock<std::mutex> l(m);cv.wait_for(l,std::chrono::milliseconds(50),[&]{return stopping||!jobs.empty();});
    if(!jobs.empty()){f=std::move(jobs.front());jobs.pop_front();}else if(stopping)return;}
   run(f);auto now=std::chrono::steady_clock::now();if(now-last>=std::chrono::milliseconds(50)){last=now;run(periodic);}}}
 public:
 explicit Worker(bool t):threaded(t){}
 bool background()const{return threaded;}
 void start(std::function<void()> p){periodic=std::move(p);if(threaded)thread=std::thread([this]{loop();});}
 void post(std::function<void()> f){if(!threaded){run(f);return;}{std::lock_guard<std::mutex> l(m);if(stopping)return;jobs.push_back(std::move(f));}cv.notify_one();}
 void stop(){if(!threaded)return;{std::lock_guard<std::mutex> l(m);stopping=true;}cv.notify_all();if(thread.joinable())thread.join();}
 ~Worker(){stop();}
};
}

struct VulkanControl::Impl {
 explicit Impl(std::string path):shared(std::move(path)){}
 std::string shared,raw,lastStatus,parseError,runtimeError;
 VulkanControlState control;
 PublicAuditWriter evidence;
 uint64_t scanAt=0,saveAt=0,statusAt=0,perfAt=0,resourceAt=0,drawReportAt=0,unverifiedSkin=0;

 void poll(uint64_t now){
  try {
   const auto file=shared+"/control.json";
   const auto body=exists(file)?text(file):std::string{};
   if(body!=raw||!control.initialized){
    control.apply(body.empty()?ControlState{}:parseControl(body));
    raw=body;scanAt=0;
   }
   parseError.clear();
  } catch(const std::exception& ex){
   if(parseError!=ex.what()){parseError=ex.what();vulkanLog(shared,"vulkan-control-error",parseError);}
  }

  try {
#ifndef GIBOX_HOST_TEST
   if(vkcap::tracker().hotReload){
    if(now>=scanAt){
     scanAt=now+250;
     try {vkhook::stageVulkanRegistry(shared,control.ctl.selected,control.ctl.tex.vulkanCompatibility);}
     catch(const std::exception& ex){vulkanLog(shared,"vulkan-reload-error",ex.what());}
    }
    for(const auto& line:vkhook::publishVulkanRegistry(control.ctl.enabled,control.ctl.selected,control.ctl.tex.vulkanCompatibility,control.ctl.loadingFit)){
     const auto split=line.find(' ');
     vulkanLog(shared,line.substr(0,split),split==std::string::npos?std::string{}:line.substr(split+1));
    }
   }
#endif
   control.route();
   if(now>=saveAt){saveAt=now+1000;flushLogicPersist(shared);}
   const auto status=logicStatusJson("{\"active\":true}",control.ctl);
   if(status!=lastStatus||now>=statusAt){
    std::filesystem::create_directories(shared);
    // Android's shared storage can expose the previous inode's mtime after a
    // rename. Publish the heartbeat in the same snapshot as the key receipts.
    // Keep it out of the change comparison so idle polls do not rewrite it.
    writeAtomic(shared+"/vulkan-status.json",withStatusHeartbeat(status));
    lastStatus=status;statusAt=now+5000;
   }
   auto& capture=vkcap::tracker();
   evidence.poll(capture,shared,now);
   if(now>=resourceAt){
    resourceAt=now+1000;
    std::string lines;
    const auto emit=[&](const std::string& event,const std::string& detail){
     lines+=logLine("vulkan-control",Level::Info,event+' '+detail);
    };
    if(capture.inspectResources)reportVulkanResources(capture,emit);
    if(capture.enabled&&capture.probing()){
     reportVulkanDraws(capture,now>=drawReportAt,emit);
     if(now>=drawReportAt)drawReportAt=now+10000;
    }
    if(!lines.empty()&&int(Level::Info)>=logThresholdOf(shared))appendLog(shared,lines);
   }
   if(now>=perfAt){
    for(const auto& [event,detail]:capture.takeTextureEvents()){vulkanLog(shared,event,detail);}
    const auto blocked=capture.skinMisses[unsigned(vkcap::SkinMiss::InputEvidence)].load(std::memory_order_relaxed);
    if(blocked>unverifiedSkin){
     vulkanLog(shared,"vulkan-skin-input-unverified","原版 Position / Blend 身份未验证，保留原版 "+std::to_string(blocked-unverifiedSkin)+" 次");
    }
    unverifiedSkin=blocked;
    if(perfAt&&capture.perf.enabled.load(std::memory_order_relaxed)){vulkanLog(shared,"vulkan-perf",capture.perf.report());}
    perfAt=now+5000;
   }
   runtimeError.clear();
  } catch(const std::exception& ex){
   if(runtimeError!=ex.what()){runtimeError=ex.what();vulkanLog(shared,"vulkan-control-error",runtimeError);}
  }
 }
};

VulkanControl::VulkanControl(std::string shared):p(std::make_unique<Impl>(std::move(shared))){}
VulkanControl::~VulkanControl()=default;
void VulkanControl::poll(uint64_t now){p->poll(now);}
void runVulkanControl(std::string shared){
 VulkanControl control(std::move(shared));
 for(;;){
  control.poll(clockMs());
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
 }
}

std::string loadedBuildId(Ptr base,const void* headers,size_t count,size_t stride){
 require(count<=128&&stride==sizeof(Elf64_Phdr),"ELF 程序头无效");auto ph=static_cast<const uint8_t*>(headers);
 for(size_t i=0;i<count;i++){Elf64_Phdr h;std::memcpy(&h,ph+i*stride,sizeof(h));if(h.p_type!=PT_NOTE||h.p_memsz>1024*1024)continue;auto note=reinterpret_cast<const uint8_t*>(base+h.p_vaddr);size_t p=0;
 while(p+12<=h.p_memsz){uint64_t ns=u32(note+p),ds=u32(note+p+4),type=u32(note+p+8),name=p+12,desc=name+((ns+3)&~3ull),end=desc+((ds+3)&~3ull);require(end<=h.p_memsz&&end>p,"ELF note 无效");if(type==NT_GNU_BUILD_ID&&ns==4&&u32(note+name)==0x00554e47&&ds&&ds<=64){std::string o;const char*hex="0123456789abcdef";for(size_t j=0;j<ds;j++){o+=hex[note[desc+j]>>4];o+=hex[note[desc+j]&15];}return o;}p=end;}}
 throw std::runtime_error("未找到 GNU Build ID");
}

// A bounded cache that keeps what is in use: entries go into the current generation; when it is full it becomes the
// previous one (the one before is dropped), and a hit in the previous generation moves the entry back. Keys carry the
// object's identity (address plus native object or instance id), so a reused address is a different key.
template<class K,class V> struct Recent {size_t limit;std::map<K,V> now,before;explicit Recent(size_t l):limit(l){}
 V* find(const K& k){auto it=now.find(k);if(it!=now.end())return &it->second;auto b=before.find(k);if(b==before.end())return nullptr;V v=std::move(b->second);before.erase(b);return &put(k,std::move(v));}
 V& put(const K& k,V v){if(now.size()>=limit){before.swap(now);now.clear();}return now[k]=std::move(v);}
 bool has(const K& k)const{return now.count(k)||before.count(k);}
 void clear(){now.clear();before.clear();}
};
struct Runtime::Impl {
 Engine e;PortableSynthesis synthesis;std::string pkg,priv,shared,modelRoot,boneRoot;
 // ---- shared with the worker (guarded by sm)
 std::mutex sm;std::optional<ControlState> pendingControl;std::string controlError;std::vector<ModelInfo> scanned;bool scannedFresh=false;
 struct BoneResult {unsigned id;bool library;long long request;std::string error;long long refresh=0;std::string outfit;bool preview=false;};std::deque<BoneResult> boneResults;
 // ---- worker only
 bool fadeReported=false;
 std::string controlRaw,controlBad;uint64_t controlAt=0,scanAt=0;std::map<std::string,ModelInfo> scanCache;
 // ---- game thread only
 struct Owned {std::vector<uint32_t> handles;};
 struct Character {Ptr entity=0;unsigned runtime=0,config=0;} ch;
 sceneDistance::Override distance;
 ControlState ctl;std::vector<ModelInfo> models;long long exportSeen=0,boneRefreshDone=0;unsigned boneRefreshDoneId=0;
 Recent<std::pair<Ptr,uint32_t>,Fingerprint> fpCache{8192};
 Recent<std::pair<Ptr,Ptr>,std::string> rendererNames{2048};
 std::set<std::string> library;
 std::map<unsigned,uint64_t> libraryRetry;
 std::map<unsigned,std::string> libraryError;
 struct BonePolicy {std::map<std::string,std::string> npcs;std::map<std::string,unsigned> models,outfits;std::set<std::string> builtin;};
 std::shared_ptr<const BonePolicy> bonePolicy,bonePolicyScanned;std::string bonePolicyStamp;
 unsigned previewId(const std::string& avatar)const{if(!bonePolicy)return 0;auto o=bonePolicy->outfits.find(avatar);if(o!=bonePolicy->outfits.end())return o->second;
  auto p=avatar.rfind('_');if(p==std::string::npos)return 0;auto m=bonePolicy->models.find(avatar.substr(p+1));return m==bonePolicy->models.end()?0:m->second;}
 bool builtinBones(const std::string& avatar)const{return bonePolicy&&bonePolicy->builtin.count(avatar);}
 std::set<unsigned> libraryPending;std::map<std::string,std::string> boneRefreshCause;
 std::string boneCandidate,manualWait,boneBadList;unsigned boneBadStreak=0;Ptr boneCandidateEntity=0;unsigned boneCandidateId=0;uint64_t boneCandidateAt=0,manualRetryAt=0;bool manualPending=false;
 std::map<unsigned,std::pair<std::string,uint64_t>> libraryWait;uint64_t boneFullSearchAt=0;Ptr boneFullSearchEntity=0;bool exportLodWait=false;std::string boneSource;
 std::atomic<int> tickTid{0},logLevel{int(Level::Info)};
 Ptr rendererTypeObject=0,meshTypeObject=0;unsigned byvalOffset=0;bool typeDumped=false,inTick=false;
 uint64_t next=0,tickAt=0,statusHeartbeatAt=0;
 std::string lastStatus,lastStatusLogged,exportWait;
 unsigned shownCharacter=~0u;bool controlSeen=false;std::map<std::string,long long> keySeen;
 struct LibraryFile {std::string stamp,root;std::vector<SkeletonRenderer> records;};std::map<std::string,LibraryFile> libraryRead;
 // Texture-only mods, phase 1 (texture_diag.hpp): files read by the worker, handed over under sm; the rest on Tick.
 struct TexDiagFile {std::string stamp,error;size_t content=0;std::shared_ptr<texdiag::Doc> doc;std::shared_ptr<texdiag::TextureMod> mod;std::string dir,mapping;};
 std::map<std::string,TexDiagFile> texDiagScanned,texDiagWorker,texDiagDocs;bool texDiagFresh=false;uint64_t texDiagScanAt=0,texDiagAt=0;
 // The PC hash database (GIBox/pc-hashes.json, installed by the App) and this device's hash map (hash-map.json, written
 // here): read by the worker (the database again when its stamp changes, every rule then annotated again), handed over
 // with the documents. The game thread owns the map once it has it and is its only writer.
 std::string pcStamp="?",pcNote,pcScannedNote,pcLogged;bool pcMapRead=false;std::shared_ptr<const pcdb::Db> pcWorker,pcScanned,pcDb;
 std::shared_ptr<pcdb::DeviceMap> mapScanned,devMap;bool devMapDirty=false;uint64_t devMapSaveAt=0;
 // The map that ships with the App (GIBox/device-hashes.json, installed like pc-hashes.json: what a capture on the
 // maintainer's device tied, the same on every device since Android's index data is the PC's): read by the worker when
 // its stamp changes; matching and the report use it under this device's own map (an entry of this device wins).
 std::string bundledStamp="?",bundledNote;std::shared_ptr<const pcdb::DeviceMap> bundledWorker,bundledScanned,bundledMap;std::shared_ptr<pcdb::DeviceMap> matchMap;bool matchDirty=true;
 const pcdb::DeviceMap* deviceMap(){if(matchDirty){matchDirty=false;auto m=std::make_shared<pcdb::DeviceMap>();m->base=bundledMap.get();if(devMap)for(auto& kv:devMap->byIb)m->byIb[kv.first]=kv.second;matchMap=m;}
  return matchMap&&!matchMap->empty()?matchMap.get():nullptr;}
 struct TexDiagSeen {std::string key;texdiag::Renderer info;};std::map<Ptr,TexDiagSeen> texDiagSeen;std::map<std::string,std::string> texDiagLogged,texDiagMatched;
 bool externalVulkan;
 Worker worker;  // last member: destroyed (joined) first, while everything it touches still exists

 Impl(Engine x,std::string p,std::string d,std::string media,bool threaded,Texture icon,bool external):e(std::move(x)),
  synthesis(e,std::move(icon),[this](const std::string& event,const std::string& message){log(event,message);}),pkg(std::move(p)),priv(std::move(d)),externalVulkan(external),worker(threaded){
  require(pkg=="com.miHoYo.Yuanshen"||pkg=="com.miHoYo.ys.bilibili"||pkg=="com.miHoYo.GenshinImpact","不支持的包名");shared=media+"/"+pkg+"/GIBox";modelRoot=shared+"/models";boneRoot=shared+"/skeletons";
  for(auto& s:{priv,shared,modelRoot,boneRoot})std::filesystem::create_directories(s);
  logLevel.store(logThresholdOf(shared));
  // A completed request is acknowledged across game restarts; an uncompleted request in control.json is replayed.
  try{auto ack=JsonParser(text(shared+"/bone-refresh-result.json")).parse();auto n=ack.at("request"),id=ack.at("character");
   require(n.type==Json::Number&&n.number>0&&n.number<=9007199254740991.&&std::floor(n.number)==n.number&&id.type==Json::Number&&id.number>=10000000&&id.number<=10001999&&std::floor(id.number)==id.number,"骨骼重采确认文件无效");
   // This acknowledges a completed operation, not a particular revision of the library. Automatic captures may
   // replace skeleton.json later; that must never revive the old request still present in control.json.
   boneRefreshDone=static_cast<long long>(n.number);boneRefreshDoneId=unsigned(id.number);
  }catch(const std::exception&){}
  worker.start([this]{workerTick(clockMs());});
 }

 // ---------------------------------------------------------------- worker side
 uint64_t logicPersistAt=0;
 void workerTick(uint64_t now){
  if(!externalVulkan&&now>=logicPersistAt&&flushLogicPersist(shared)){logicPersistAt=now+1000;}
  if(now>=controlAt){controlAt=now+100;try{auto file=shared+"/control.json";if(exists(file)){auto raw=text(file);if(raw!=controlRaw){controlRaw=raw;scanAt=0;
     // A file caught while the App replaces it reads cut short ("JSON EOF", 0.7.52 log): read again next time, and
     // report only the same text failing twice.
     try{auto c=parseControl(raw);
      controlBad.clear();logLevel.store(c.logLevel);uid::on.store(c.hideUid);
      if(cameraFade::mode.load()!=c.cameraFadeMode){
       fadeReported=false;cameraFade::intercepted.store(false);cameraFade::mode.store(c.cameraFadeMode);
      }
      std::lock_guard<std::mutex> l(sm);pendingControl=c;controlError.clear();}
     catch(const std::exception& ex){if(raw!=controlBad){controlBad=raw;controlRaw.clear();}else{std::lock_guard<std::mutex> l(sm);controlError=ex.what();}}}}}catch(const std::exception&){}}
  if(!fadeReported&&cameraFade::mode.load()==cameraFade::Mode::Disabled&&cameraFade::intercepted.load()){
   fadeReported=true;log("camera-fade-applied","已拦截角色渐隐请求，透明度保持为 1");
  }
  if(now>=scanAt){scanAt=now+1000;try{auto list=scanModels(modelRoot,scanCache);std::lock_guard<std::mutex> l(sm);scanned=std::move(list);scannedFresh=true;}catch(const std::exception&){}}
  if(now>=texDiagScanAt){texDiagScanAt=now+2000;textureDiagScan();
   try{auto file=shared+"/skeleton-policy.json";auto st=exists(file)?stampOf(file):std::string();if(st!=bonePolicyStamp){
    auto policy=std::make_shared<BonePolicy>();if(!st.empty()){auto j=JsonParser(text(file)).parse();
     for(auto& kv:j.at("npcs").object)policy->npcs[kv.first]=kv.second.string;
     for(auto& kv:j.at("models").object)policy->models[kv.first]=unsigned(kv.second.number);
     for(auto& kv:j.at("outfits").object)policy->outfits[kv.first]=unsigned(kv.second.number);
     for(auto& v:j.at("builtin").array)policy->builtin.insert(v.string);}
    std::lock_guard<std::mutex> l(sm);bonePolicyScanned=policy;bonePolicyStamp=st;}}
   catch(const std::exception& ex){log("bone-policy-error",ex.what());}}

 }
 // GIBox/texture-diag/*.json (TextureDiag.java): parsed here when its stamp changes; Tick gets the set when it differs.
 void textureDiagScan(){std::map<std::string,TexDiagFile> now;std::error_code ec;auto dir=shared+"/"+"texture-diag";bool news=false;
  // The bundled map is still needed for texture LOD targets. Only optional
  // mesh collection needs the PC database, per-device map and INI diagnostics.
  const bool diagnostics=!vkcap::tracker().probeOnly.load(std::memory_order_relaxed);
  if(diagnostics){auto file=shared+"/pc-hashes.json";auto st=exists(file)?stampOf(file):std::string();if(st!=pcStamp){pcStamp=st;texDiagWorker.clear();news=true;   // every rule annotated again
    if(st.empty()){pcWorker.reset();pcNote="未安装（"+file+"，由 App 安装）：贴图 hash 无法区分，索引缓冲 hash 只能按子网格起点对应";}
    else try{auto b=read(file,16u<<20);pcWorker=std::make_shared<const pcdb::Db>(pcdb::parse(std::string(b.begin(),b.end())));
     pcNote=std::to_string(pcWorker->characters.size())+" 个 PC 角色，"+std::to_string(pcWorker->comps.size())+" 个部件，"+std::to_string(pcWorker->byIb.size())+" 个索引缓冲 hash、"+std::to_string(pcWorker->byTexture.size())+" 个贴图 hash，来源 "+pcWorker->source+" @"+pcWorker->commit.substr(0,7)+"（"+pcWorker->date+"）";}
    catch(const std::exception& ex){pcWorker.reset();pcNote=std::string("读取失败（")+ex.what()+"），不使用";}}}
  {auto file=shared+"/device-hashes.json";auto st=exists(file)?stampOf(file):std::string();if(st!=bundledStamp){bundledStamp=st;news=true;bundledWorker.reset();bundledNote.clear();
    if(!st.empty())try{auto b=read(file,32u<<20);bundledWorker=std::make_shared<const pcdb::DeviceMap>(pcdb::parseMap(std::string(b.begin(),b.end())));}
    catch(const std::exception& ex){bundledNote=std::string("device-hashes.json 读取失败（")+ex.what()+"），不使用";}}}
  std::shared_ptr<pcdb::DeviceMap> mapNow;
  if(diagnostics&&!pcMapRead){pcMapRead=true;auto file=shared+"/hash-map.json";mapNow=std::make_shared<pcdb::DeviceMap>();
   if(exists(file))try{auto b=read(file,16u<<20);*mapNow=pcdb::parseMap(std::string(b.begin(),b.end()));}catch(const std::exception& ex){pcNote+=std::string("；hash-map.json 读取失败（")+ex.what()+"），重新开始记录";}
   news=true;}
  if(diagnostics&&std::filesystem::is_directory(dir,ec))for(auto& entry:std::filesystem::directory_iterator(dir,ec)){auto path=entry.path().string(),file=entry.path().filename().string();
   if(file.empty()||file[0]=='.'||entry.path().extension()!=".json"||!entry.is_regular_file(ec)){continue;}if(now.size()>=32)break;
   auto stamp=stampOf(path);auto old=texDiagWorker.find(path);if(old!=texDiagWorker.end()&&old->second.stamp==stamp){now[path]=old->second;continue;}
   // A new stamp with the same text (the media storage put the old time back, 0.7.50 log) is no change.
   TexDiagFile f;f.stamp=stamp;try{auto body=text(path);f.content=std::hash<std::string>()(body);
    if(old!=texDiagWorker.end()&&old->second.content==f.content&&old->second.error.empty()){f.doc=old->second.doc;now[path]=f;continue;}
    f.doc=std::make_shared<texdiag::Doc>(texdiag::parse(body,path));f.doc->stamp=stamp;if(pcWorker)texdiag::annotate(*f.doc,*pcWorker);}catch(const std::exception& ex){f.error=ex.what();}now[path]=f;}
  // Texture-only mods (models/<name>/texture.json, no model.json): their rules are diagnosed the same way.
  if(diagnostics&&std::filesystem::is_directory(modelRoot,ec))for(auto& entry:std::filesystem::directory_iterator(modelRoot,ec)){if(!entry.is_directory(ec))continue;auto dir=entry.path().string(),folder=entry.path().filename().string();
   if(folder.empty()||folder[0]=='.'||exists(dir+"/model.json")||!exists(dir+"/texture.json")){continue;}if(now.size()>=64)break;auto path=dir+"/texture.json";auto stamp=stampOf(path);auto old=texDiagWorker.find(path);
   if(old!=texDiagWorker.end()&&old->second.stamp==stamp){now[path]=old->second;continue;}
   TexDiagFile f;f.stamp=stamp;f.dir=dir;try{auto body=read(path,16u<<20);std::string text(body.begin(),body.end());f.content=std::hash<std::string>()(text);
    if(old!=texDiagWorker.end()&&old->second.content==f.content&&old->second.error.empty()){f.doc=old->second.doc;f.mod=old->second.mod;f.mapping=old->second.mapping;now[path]=f;continue;}
    {std::error_code mec;auto mp=dir+"/texture-mapping.json";if(std::filesystem::is_regular_file(mp,mec)){auto b=read(mp,1u<<20);f.mapping.assign(b.begin(),b.end());}}
    f.mod=std::make_shared<texdiag::TextureMod>(texdiag::parseMod(text,dir));f.mod->name=folder;f.mod->doc.name=folder;f.mod->doc.stamp=stamp;if(pcWorker)texdiag::annotate(f.mod->doc,*pcWorker);f.doc=std::make_shared<texdiag::Doc>(f.mod->doc);}
   catch(const std::exception& ex){f.error=ex.what();}now[path]=f;}
  bool same=now.size()==texDiagWorker.size();if(same)for(auto& kv:now){auto o=texDiagWorker.find(kv.first);same=same&&o!=texDiagWorker.end()&&o->second.content==kv.second.content&&o->second.error==kv.second.error;}
  if(same&&!news){texDiagWorker=now;return;}
  texDiagWorker=now;std::lock_guard<std::mutex> l(sm);texDiagScanned=std::move(now);pcScanned=pcWorker;pcScannedNote=pcNote+(bundledNote.empty()?"":"；"+bundledNote);bundledScanned=bundledWorker;if(mapNow)mapScanned=mapNow;texDiagFresh=true;}
 // "GIBox Log.txt" next to status.json (readable without root), XXMI Launcher line format (logfmt.hpp). The message
 // starts with the state key; the level comes from the key, lines below control.json "logLevel" are dropped here.
 void log(const std::string& state,const std::string& detail=""){auto level=levelOf(state);if(int(level)<logLevel.load(std::memory_order_relaxed))return;
  auto dir=shared,line=logLine("runtime",level,detail.empty()?state:state+' '+detail);bool rss=state=="animation-stats"||state=="animation-ready";worker.post([dir,line,rss]()mutable{if(rss){std::ifstream status("/proc/self/status");std::string row;while(std::getline(status,row))if(row.compare(0,6,"VmRSS:")==0){line.pop_back();line+="，进程 "+row+"（后台线程采样）\n";break;}}appendLog(dir,line);});}
 void writeLater(const std::string& file,const std::string& body){worker.post([file,body]{write(file,body);});}
 // ---------------------------------------------------------------- texture-only mods, phase 1: read-only diagnostics
 // For each texture diagnostic of the controlled character: the character's renderers, their game mesh and materials
 // (under a GIBox model too: the attachment's originals), matched against the INI rules and logged (texture-diag-*).
 // Only getters are called. A renderer is read again only when its key changes (renderer, mesh, materials): a
 // character switch, a rebuilt renderer, a mesh or material change; the match is logged again only when it changes.
 // Per-submesh ranges, counts and texture sizes come from the engine's own Mesh / Texture getters (abi::mesh*, texture*).
 static constexpr const char* texDiagNames[]={"_MainTex","_LightMapTex","_LightMap","_LightmapTex","_Lightmap","_BumpMap","_NormalMap","_BaseNormalMap","_NormalTex",
  "_ShadowRampTex","_RampTex","_FaceMapTex","_MaterialMasksTex","_MTMap","_MTSpecularRamp","_EmissionTex","_DissolveTex","_FaceShadowTex",
  "_PackedShadowRampTex","_ShadowRamp","_RampMap","_MaskTex","_MainMaskTex","_FaceMaskTex","_StockingsTex","_NyxStateRampTex","_NyxStateTex","_NyxRampTex"};
 Ptr texDiagTexture2D=0;   // Texture2D's class (Texture2D.whiteTexture's; abi::textureType, as makeTexture uses it)
 // Submesh indices stay below get_subMeshCount(), which GetIndexStart checks too. This build has no Mesh.get_indexFormat,
 // GetBaseVertex or GetTopology.
 void texDiagMesh(Ptr mesh,texdiag::MeshLayout& l){
  try{int n=e.call<int32_t>(abi::meshSubmeshes,mesh,Ptr(0));l=texdiag::MeshLayout{};l.submeshCount=std::to_string(n);
   l.vertexCount=std::to_string(e.call<int32_t>(abi::meshVertices,mesh,Ptr(0)));l.readable=(e.call<uint32_t>(abi::meshReadable,mesh,Ptr(0))&1u)?"true":"false";
   l.submeshes=n;
   if(n<0||n>64){l.status="子网格数 "+std::to_string(n)+" 超出 0..64，未读取范围";return;}
   for(int i=0;i<n;i++){texdiag::Submesh sm;sm.start=e.call<uint32_t>(abi::meshIndexStart,mesh,i,Ptr(0));sm.count=e.call<uint32_t>(abi::meshIndexCount,mesh,i,Ptr(0));sm.known=true;l.subs.push_back(sm);}
   l.status="read";}
  catch(const std::exception& ex){l.status=texdiag::missing(std::string("引擎 Mesh 接口：")+ex.what());}}
 // Size of any texture, format and mips of a Texture2D.
 void texDiagTexture(texdiag::Texture& t){
  try{if(!texDiagTexture2D){Ptr w=e.call<Ptr>(abi::textureType);if(alive(w))texDiagTexture2D=load<Ptr>(w);}
   t.width=std::to_string(e.call<int32_t>(abi::textureWidth,t.texture,Ptr(0)));t.height=std::to_string(e.call<int32_t>(abi::textureHeight,t.texture,Ptr(0)));t.status.clear();
   if(texDiagTexture2D&&load<Ptr>(t.texture)==texDiagTexture2D){t.cls="UnityEngine.Texture2D";int f=e.call<int32_t>(abi::textureFormat,t.texture,Ptr(0));t.format=texdiag::textureFormat(f);
    t.mips=std::to_string(e.call<int32_t>(abi::textureMips,t.texture,Ptr(0)));}
   else{t.cls.clear();t.format=texdiag::missing("不是 Texture2D");t.mips.clear();}}
  catch(const std::exception& ex){t.status=texdiag::missing(ex.what());}}
 void texDiagLog(const std::string& state,const std::string& key,const std::string& line){auto& old=texDiagLogged[key];if(old==line)return;
  if(texDiagLogged.size()>4096){texDiagLogged.clear();}texDiagLogged[key]=line;log(state,line);}
 std::string texDiagKey(Ptr r){
  Ptr mesh=meshGet(r);std::string k=hex(load<Ptr>(r+0x10))+"|"+hex(mesh)+"|"+(alive(mesh)?hex(load<Ptr>(mesh+0x10))+":"+std::to_string(load<uint32_t>(load<Ptr>(mesh+0x10)+8)):"-");
  Ptr arr=e.get(abi::getMaterials,r);if(arr)for(Ptr m:pointers(arr,64))k+="|"+hex(m);return k;}
 texdiag::Renderer texDiagRead(Ptr r){texdiag::Renderer info;info.renderer=r;Owned roots;
  try{info.native=load<Ptr>(r+0x10);info.name=rendererName(r);
   try{info.avatar=avatarIdentity(r);}catch(const std::exception&){}
   Ptr mesh=meshGet(r);info.mesh=mesh;
   if(alive(mesh)){auto fp=fingerprint(mesh,true);info.meshName=fp.mesh;info.vertices=fp.vertices;info.submeshes=fp.submeshes;info.bones=fp.bones;info.lod=lowerLod(fp.mesh);
    texDiagMesh(mesh,info.layout);}
   else info.error="网格已失效";
   Ptr arr=e.get(abi::getMaterials,r);if(arr){pin(roots,arr);
    for(Ptr m:pointers(arr,64)){texdiag::Material mat;mat.material=m;
     try{require(alive(m),"材质已销毁");mat.name=name(m);Ptr sh=e.get(abi::getShader,m);mat.shader=alive(sh)?name(sh):"none";
      std::map<int32_t,std::string> named;for(auto* n:texDiagNames)named[propertyId(n)]=n;
      std::vector<int32_t> ids;Ptr idArr=e.get(abi::getTextureIds,m);
      if(idArr){pin(roots,idArr);auto n=length(idArr,64);for(uint64_t i=0;i<n;i++)ids.push_back(load<int32_t>(idArr+0x20+4*i));}
      else{mat.error="无法读取贴图属性列表，改为逐个检查候选属性名";for(auto* n:texDiagNames)if(e.call<uint32_t>(abi::hasProperty,m,managedName(n),Ptr(0))&1u)ids.push_back(propertyId(n));}
      for(int32_t id:ids){texdiag::Texture t;auto nm=named.find(id);t.property=nm!=named.end()?nm->second:"#"+std::to_string(id);t.id=id;t.texture=e.call<Ptr>(abi::getTexture,m,id,Ptr(0));
       if(t.texture&&alive(t.texture)){t.name=name(t.texture);texDiagTexture(t);}
       else if(t.texture)t.status="贴图已销毁";
       mat.textures.push_back(std::move(t));}}
     catch(const std::exception& ex){mat.error=ex.what();}
     info.materials.push_back(std::move(mat));}}
   else info.error+=(info.error.empty()?"":"; ")+std::string("没有材质数组");}
  catch(const std::exception& ex){info.error+=(info.error.empty()?"":"; ")+std::string(ex.what());}
  freeOwned(roots);return info;}
 void textureDiagTick(uint64_t now){
  {std::lock_guard<std::mutex> l(sm);if(texDiagFresh){texDiagFresh=false;
    for(auto& kv:texDiagDocs)if(!texDiagScanned.count(kv.first))log("texture-diag-ini",kv.first+"：已移除");
    texDiagDocs=texDiagScanned;texDiagMatched.clear();texDiagLogged.clear();texDiagSeen.clear();
    pcDb=pcScanned;if(mapScanned&&!devMap){devMap=mapScanned;}mapScanned.reset();if(bundledMap!=bundledScanned){bundledMap=bundledScanned;}matchDirty=true;
    if(!vkcap::tracker().probeOnly){std::string note=pcScannedNote+"；设备 hash 表：随 App 提供 "+std::to_string(bundledMap?bundledMap->byIb.size():0)+" 个（device-hashes.json），本机采集 "+std::to_string(devMap?devMap->byIb.size():0)+" 个（hash-map.json）";
     if(note!=pcLogged){pcLogged=note;log("pc-hashes",note);}}
    for(auto& kv:texDiagDocs){auto& f=kv.second;if(!f.doc){texDiagLog("texture-diag-unsupported","file|"+kv.first,kv.first+"："+f.error);continue;}auto& d=*f.doc;
     std::string vars,others;for(auto& v:d.variables)vars+=(vars.empty()?"":"、")+v;for(auto& o:d.others)others+=(others.empty()?"":"、")+o;
     texDiagLog("texture-diag-ini","doc|"+kv.first,d.name+"：文件 "+kv.first+"，标记 "+f.stamp+"，INI "+d.ini+"，角色 "+std::to_string(d.character)+"，规则 "+std::to_string(d.rules.size())+" 条，资源 "+std::to_string(d.resources.size())+" 个"
      +(vars.empty()?"":"，变量 "+vars)+(others.empty()?"":"，其他 INI "+others)+"；只读，不替换任何内容");
     for(auto& r:d.rules)texDiagLog("texture-diag-ini","rule|"+kv.first+"|"+r.section,texdiag::ruleLine(d,r)+(r.pcNote.empty()?"":"；PC："+r.pcNote));
     if(!d.pc.empty())texDiagLog("texture-diag-ini","pc|"+kv.first,d.name+"："+d.pc);
     for(auto& n:d.notes)texDiagLog("texture-diag-ini","note|"+kv.first+"|"+n,d.name+"："+n);}}}
  if(ctl.tex.hash==vkcap::Mode::Off||texDiagDocs.empty()){texDiagSeen.clear();return;}
  if(now<texDiagAt){return;}texDiagAt=now+1000;
  if(!ch.entity){return;}
  std::vector<const texdiag::Doc*> docs;std::string waiting;for(auto& kv:texDiagDocs)if(kv.second.doc){auto& d=*kv.second.doc;if(kv.second.mod&&std::find(ctl.selected.begin(),ctl.selected.end(),d.name)==ctl.selected.end())continue;if(d.character==texdiag::kScene)continue;if(!d.character||d.character==ch.config)docs.push_back(&d);else waiting+=(waiting.empty()?"":", ")+d.name+" ("+std::to_string(d.character)+")";}
  if(docs.empty()&&waiting.empty())return;
  if(docs.empty()){texDiagLog("texture-diag-wait","wait","当前操控角色 "+std::to_string(ch.config)+"，贴图诊断等待："+waiting);return;}
  std::vector<Ptr> world;try{world=worldRenderers();}catch(const std::exception& ex){texDiagLog("texture-diag-unsupported","world",std::string("无法读取角色渲染器：")+ex.what());return;}
  // A world renderer showing a lower LOD (Body_LOD1 on the field, 0.7.50 log) is matched through its full-LOD twin when
  // the scene has one (party / detail page): same avatar, same renderer name, same mesh but full LOD. The LOD one is
  // still read and logged, not matched.
  std::vector<std::pair<Ptr,Ptr>> twins;   // (world renderer, full-LOD twin)
  for(Ptr r:world){try{if(!alive(r))continue;auto it=texDiagSeen.find(r);if(it==texDiagSeen.end()||!it->second.info.lod)continue;auto& w=it->second.info;
    for(Ptr other:sceneRenderers(now)){
     if(r==other||!alive(other)||normalize(rendererName(other))!=normalize(w.name))continue;
     Ptr mesh=meshGet(other);if(!alive(mesh))continue;
     const auto& candidate=fingerprint(mesh).mesh;
     if(lowerLod(candidate)||meshName(candidate)!=meshName(w.meshName)||avatarIdentity(other)!=w.avatar)continue;
     twins.push_back({r,other});break;
    }}
   catch(const std::exception&){}}
  std::vector<Ptr> reading=world;for(auto& t:twins)reading.push_back(t.second);
  std::set<Ptr> present;unsigned reads=0;bool freshLod=false;std::vector<texdiag::Renderer> live;
  for(Ptr r:reading){if(live.size()>=64)break;try{if(!alive(r))continue;present.insert(r);auto key=texDiagKey(r);auto& seen=texDiagSeen[r];
    if(seen.key!=key){if(reads>=8)continue;reads++;seen.key=key;seen.info=texDiagRead(r);freshLod=freshLod||(seen.info.lod&&std::find(world.begin(),world.end(),r)!=world.end());
     for(auto& t:twins)if(t.second==r){auto w=texDiagSeen.find(t.first);if(w!=texDiagSeen.end())seen.info.error+=(seen.info.error.empty()?"":"；")+std::string("场景中另有完整精度的同一网格 ")+texdiag::label(w->second.info)+"，按它匹配";}
     texDiagLog("texture-diag-renderer","r|"+hex(seen.info.native),texdiag::rendererLine(seen.info,ch.config));
     auto subs=texdiag::submeshLines(seen.info);for(size_t i=0;i<subs.size();i++)texDiagLog("texture-diag-submesh","s|"+hex(seen.info.native)+"|"+std::to_string(i),subs[i]);
     if(seen.info.layout.status!="read")texDiagLog("texture-diag-unsupported","layout|"+hex(seen.info.native),texdiag::label(seen.info)+"：未读到各子网格的 indexStart/indexCount（"+seen.info.layout.status+"），只按名称和数量匹配，不判为确定");
     auto mats=texdiag::materialLines(seen.info);for(size_t i=0;i<mats.size();i++)texDiagLog("texture-diag-material","m|"+hex(seen.info.native)+"|"+std::to_string(i),mats[i]);}
    live.push_back(seen.info);}
   catch(const std::exception& ex){texDiagLog("texture-diag-unsupported","read|"+hex(r),"渲染器 "+hex(r)+"："+ex.what());}}
  for(auto it=texDiagSeen.begin();it!=texDiagSeen.end();)if(!present.count(it->first))it=texDiagSeen.erase(it);else ++it;
  if(reads>=8||freshLod)return;   // the rest (or the twin of a lower LOD just read) next second, then one match over all of them
  if(live.empty()){texDiagLog("texture-diag-wait","none","角色 "+std::to_string(ch.config)+" 还没有渲染器（加载中），匹配等待");return;}
  for(auto& t:twins){auto x=std::find_if(live.begin(),live.end(),[&](const texdiag::Renderer& l){return l.renderer==t.first;});if(x!=live.end())live.erase(x);}
  // Materials on several renderers: phase 2 must copy per renderer.
  std::map<Ptr,std::vector<size_t>> users;for(size_t i=0;i<live.size();i++)for(auto& m:live[i].materials)users[m.material].push_back(i);
  for(size_t i=0;i<live.size();i++)for(auto& m:live[i].materials)for(size_t j:users[m.material])if(j!=i)m.sharedWith.push_back(texdiag::label(live[j]));
  std::string stamp;for(auto& r:live)stamp+=texDiagSeen[r.renderer].key+";";
  for(auto* d:docs){auto& last=texDiagMatched[d->path];if(last==d->stamp+"|"+stamp)continue;last=d->stamp+"|"+stamp;
   auto matches=texdiag::match(*d,live,deviceMap());unsigned counts[5]={0,0,0,0,0};
   for(auto& m:matches){counts[int(m.verdict)]++;if(m.verdict==texdiag::Verdict::Skipped)continue;texDiagLog("texture-diag-match","match|"+d->path+"|"+d->rules[m.rule].section+"|"+std::to_string(m.renderer)+"|"+std::to_string(m.slot),texdiag::matchLine(*d,m,live));}
   texDiagLog("texture-diag-match","sum|"+d->path,d->name+"：角色 "+std::to_string(ch.config)+" 的渲染器 "+std::to_string(live.size())+" 个，确定匹配 "+std::to_string(counts[0])+"，高可信候选 "+std::to_string(counts[1])+"，"
    +"存在歧义 "+std::to_string(counts[2])+"，无法匹配 "+std::to_string(counts[3])+"，无贴图 "+std::to_string(counts[4])+"；只读诊断");}}

 texdiag::Renderer texLightRead(Ptr r,const std::string& npcAvatar={}){texdiag::Renderer info;info.renderer=r;info.native=load<Ptr>(r+0x10);info.name=rendererName(r);
  if(!npcAvatar.empty())info.avatar=npcAvatar;
  else try{info.avatar=avatarIdentity(r);}catch(const std::exception&){}
  Ptr mesh=meshGet(r);info.mesh=mesh;if(!alive(mesh)){info.error="网格已失效";return info;}
  auto fp=fingerprint(mesh);info.meshName=fp.mesh;info.vertices=fp.vertices;info.submeshes=fp.submeshes;info.bones=fp.bones;info.lod=lowerLod(fp.mesh);
  info.layout.status="未采集: 尚未读取";texDiagMesh(mesh,info.layout);
  Ptr arr=e.get(abi::getMaterials,r);if(arr)for(Ptr m:pointers(arr,64)){texdiag::Material mat;mat.material=m;if(alive(m))mat.name=name(m);info.materials.push_back(mat);}
  return info;}
 struct SceneMesh {std::string mesh,renderer,owner;unsigned vertices=0;std::vector<std::pair<uint32_t,uint32_t>> subs;bool known=false;};
 uint64_t sceneHashAt=0;
 std::map<std::pair<Ptr,uint32_t>,SceneMesh> sceneMeshes;std::map<std::string,SceneMesh> sceneByKey;std::multimap<std::pair<uint64_t,uint64_t>,std::string> sceneShapes;std::string sceneWhy;
 const SceneMesh& sceneMeshOf(Ptr r,Ptr mesh){Ptr native=load<Ptr>(mesh+0x10);auto key=std::make_pair(native,load<uint32_t>(native+8));auto it=sceneMeshes.find(key);if(it!=sceneMeshes.end())return it->second;
  if(sceneMeshes.size()>20000)sceneMeshes.clear();
  SceneMesh m;auto fp=fingerprint(mesh);m.mesh=fp.mesh;m.vertices=fp.vertices;m.renderer=rendererName(r);texdiag::MeshLayout l;texDiagMesh(mesh,l);bool all=!l.subs.empty();
  for(auto& sb:l.subs){all=all&&sb.known;m.subs.push_back({uint32_t(sb.start),uint32_t(sb.count)});}m.known=all;
  if(all){auto n=pcdb::indices(m.subs);auto k=capKey(m.mesh,m.vertices,n);
   if(!sceneByKey.count(k)){try{m.owner=avatarIdentity(r);if(m.owner.empty())m.owner=ownerOf(r);}catch(const std::exception&){}sceneByKey[k]=m;sceneShapes.insert({{n,uint64_t(m.vertices)},k});}}
  return sceneMeshes[key]=m;}
 // ---------------------------------------------------------------- index-buffer hashes (vk_capture.hpp, 0.7.56)
 // Read-only, off unless control.json textureMods.ibHash was on when the game started. Each index upload the Vulkan
 // wrappers read is checked against every texture-only mod's rule hashes (as 3DMigoto would hash the same bytes on PC);
 // a mesh already confirmed by its submesh starts is shown next to the uploads of its index count with all their hashes,
 // equal or not, so the comparison can be read either way. The current and previous 20000-line upload windows are kept for complete diagnostics.
 // An upload whose hash a rule names, until it is tied to one mesh of the mod's character (or said why not).
 struct IbHit {uint64_t seq=0;uint32_t value=0,bytes=0,max16=0,max32=0;uint8_t variant=0;std::string via;bool done=false;};std::vector<IbHit> ibHits;
 std::deque<vkcap::Blob> ibBlobs;uint64_t ibAt=0,ibSince=0,ibReported=0,ibFileLines=0;std::string ibWantedKey;std::set<std::string> ibWanted;bool devMapRelevant=false;uint64_t ibReportAt=0;bool ibSaidNothing=false,ibFileStarted=false;std::set<std::string> ibSaid;
 std::string shaderCaptureDir;
 std::string evidenceLabel;
 size_t shaderCaptureCount=0;
 void shaderCaptureTick(vkcap::Tracker& gpu){
  std::ifstream trigger(shared+"/vulkan-evidence.txt");
  std::array<char,97> label{};
  if(trigger.getline(label.data(),label.size())&&label[0]&&evidenceLabel!=label.data()){
   evidenceLabel=label.data();
   if(gpu.startEvidence(evidenceLabel)){gpu.noteTextureEvent("vulkan-evidence-window",evidenceLabel);}
  }
  auto samples=gpu.takeShaderDraws();
  if(samples.empty())return;
  if(shaderCaptureDir.empty()){
   shaderCaptureDir=shared+"/shader-regex/"+std::to_string(::getpid())+"-"+std::to_string(clockMs());
  }
  const auto first=shaderCaptureCount;
  shaderCaptureCount+=samples.size();
  worker.post([dir=shaderCaptureDir,first,samples=std::move(samples)]{
   try{
    writeShaderSamples(dir,first,samples);
    vkcap::tracker().noteTextureEvent("vulkan-shader-regex-capture",dir+"，新增 "+std::to_string(samples.size())+" 个绘制样本");
   }catch(const std::exception& ex){
    vkcap::tracker().noteTextureEvent("vulkan-shader-regex-capture-error",ex.what());
   }
  });
 }
 uint64_t drawProbeReportAt=0;
 void drawProbeTick(vkcap::Tracker& capture,uint64_t now){
  if(!externalVulkan)reportVulkanResources(capture,[&](const auto& event,const auto& message){log(event,message);});
  if(!externalVulkan)reportVulkanDraws(capture,now>=drawProbeReportAt,[&](const auto& event,const auto& detail){log(event,detail);});
  if(now>=drawProbeReportAt){drawProbeReportAt=now+10000;
   if(capture.hotReload){
    log("vulkan-cache","贴图 "+std::to_string(capture.gpuTextureBytes.load(std::memory_order_relaxed)>>10)+" KiB，模型 "+
        std::to_string(capture.gpuGeometryBytes.load(std::memory_order_relaxed)>>10)+" KiB，描述符 "+
        std::to_string(capture.gpuDescriptorSets.load(std::memory_order_relaxed))+" 个，已回收贴图 "+
        std::to_string(capture.gpuEvictions.load(std::memory_order_relaxed))+" 个，动态总预算 "+
        std::to_string(capture.gpuBudgetBytes.load(std::memory_order_relaxed)>>20)+" MiB（"+
        (capture.gpuBudgetFromDriver.load(std::memory_order_relaxed)?"驱动与系统":"内存堆与系统")+"）");
    log("vulkan-temporary-images","allocations="+std::to_string(capture.temporaryAllocations.load(std::memory_order_relaxed))+
        " peak_bytes="+std::to_string(capture.temporaryPeakBytes.load(std::memory_order_relaxed))+
        " group_budget_fallbacks="+std::to_string(capture.temporaryBudgetFallbacks.load(std::memory_order_relaxed)));
   }
   if(capture.allSkins){std::shared_lock<std::shared_mutex> lock(capture.registryMutex);auto upload=capture.textureUpload.load(std::memory_order_relaxed);
    for(const auto& miss:capture.takeSkinLayouts())if(miss.profile<capture.skinMods.size())
     log("vulkan-skin-layout",capture.skinMods[miss.profile]+"，管线 "+hex(miss.pipeline)+"，"+miss.details);
    std::map<std::string,uint64_t> draws;for(size_t i=0;i<capture.skinMods.size();i++){
     const auto total=capture.profileDraws[i].load(std::memory_order_relaxed);
     if(total)draws[capture.skinMods[i]]+=total;
     if(i<capture.partMisses.size()){
      auto& part=capture.partMisses[i];
      const auto resources=part.resources.exchange(0),pose=part.pose.exchange(0),budget=part.budget.exchange(0);
      const auto current=part.current.exchange(0),previous=part.previous.exchange(0),host=part.host.exchange(0);
      const auto historyReset=part.historyReset.exchange(0);
      if(resources||pose||budget||current||previous||historyReset)log("vulkan-skin-part",capture.skinMods[i]+" profile="+std::to_string(i)+
       " draws_total="+std::to_string(total)+" resources="+std::to_string(resources)+" pose="+std::to_string(pose)+
       " output_budget="+std::to_string(budget)+" gate_current="+std::to_string(current)+
       " gate_previous="+std::to_string(previous)+" gate_host="+std::to_string(host)+" history_reset="+std::to_string(historyReset));
     }
     if(const auto bones=capture.skinBoneErrors[i].exchange(0,std::memory_order_relaxed))
      log("vulkan-skin-bounds",capture.skinMods[i]+"：MOD 骨骼索引至少需要 "+std::to_string(bones>>16)+" 根，实时矩阵只有 "+std::to_string(bones&0xffffu)+" 根，未确认 PC 矩阵读取范围或额外矩阵来源，保留原版绘制");
    }
    std::string models;for(const auto& entry:draws)models+=(models.empty()?"；":"，")+entry.first+" "+std::to_string(entry.second);
    static constexpr const char* reasons[]={"绘制范围或实例不符","INI 规则冲突","未登记兼容的顶点布局","未关联原版蒙皮输出","骨骼超出实时矩阵","资源未就绪","等待姿势","顶点缓冲绑定不兼容","贴图绑定未确认","蒙皮描述符不兼容","实时 INI 无对应绘制资源","蒙皮生产与消费顺序未验证","原版 Position / Blend 身份未验证","实时矩阵范围与已验证的 PC 视图不符","蒙皮输出等待显存","蒙皮输出分配失败","蒙皮描述符分配失败"};
    static_assert(std::size(reasons)==unsigned(vkcap::SkinMiss::Total));
    for(size_t i=0;i<std::size(reasons);i++){
     const auto n=capture.skinMisses[i].load(std::memory_order_relaxed);if(n)models+="；"+std::string(reasons[i])+" "+std::to_string(n);
    }
    static constexpr const char* orderReasons[]={"ready","recording","previous_pose","submit_context","host_access",
                                                "missing_writer","overwritten","identity","branch_effects","skin_coverage"};
    static_assert(std::size(orderReasons)==unsigned(vkcap::SkinOrder::Total));
    std::string order;
    for(size_t i=1;i<std::size(orderReasons);++i){
     const auto n=capture.skinOrderFailures[i].load(std::memory_order_relaxed);
     if(n){order+=" "+std::string(orderReasons[i])+"="+std::to_string(n);}
    }
    if(!order.empty()){log("vulkan-skin-order",order.substr(1));}
    static constexpr const char* hostReasons[]={"untracked","wait","mapping","sync","fence","query"};
    static_assert(std::size(hostReasons)==unsigned(vkcap::SkinHostReject::Total));
    std::string hostDetail;
    for(size_t i=0;i<std::size(hostReasons);++i){
     const auto n=capture.skinHostFailures[i].load(std::memory_order_relaxed);
     if(n)hostDetail+=" "+std::string(hostReasons[i])+"="+std::to_string(n);
    }
    if(!hostDetail.empty()){
     static constexpr const char* sources[]={"idle","event","query","fence","host_wait","semaphore","unknown_range"};
     static_assert(std::size(sources)==unsigned(vkcap::SkinSync::Total));
     for(size_t i=0;i<std::size(sources);++i){
      const auto n=capture.skinSyncCalls[i].load(std::memory_order_relaxed);
      if(n)hostDetail+=" sync_calls_"+std::string(sources[i])+"="+std::to_string(n);
     }
     log("vulkan-skin-host",hostDetail.substr(1));
    }
    std::string branch;
    for(size_t i=0;i<std::size(vkcap::skinBranchNames);++i){
     const auto n=capture.skinBranchFailures[i].load(std::memory_order_relaxed);
     if(n){branch+=" "+std::string(vkcap::skinBranchNames[i])+"="+std::to_string(n);}
    }
    if(!branch.empty()){log("vulkan-skin-branch-effects",branch.substr(1));}
    const bool ready=capture.skinBackendReady();
    log("vulkan-skin-status",std::string(!std::atomic_load(&capture.activeSkins)->empty()?"开启":"关闭")+
     (upload==1?"，资源已排入队列":upload<0?"，资源准备失败":"，等待上传")+
     (ready?"":"，等待 Vulkan 后端，保留游戏原模")+"，识别 "+std::to_string(capture.skinMatches.load(std::memory_order_relaxed))+
     "，Compute 调用 "+std::to_string(capture.computeDispatches.load(std::memory_order_relaxed))+
     "，已识别蒙皮管线 "+std::to_string(capture.skinKernelDispatches.load(std::memory_order_relaxed))+
     "，已识别原版输出 "+std::to_string(capture.skinOutputCaptures.load(std::memory_order_relaxed))+
     "，已匹配原版蒙皮 "+std::to_string(capture.originalSkinJobs.load(std::memory_order_relaxed))+
     "，Dispatch 前识别 "+std::to_string(capture.earlySkinMatches.load(std::memory_order_relaxed))+
     "，单次原版蒙皮复用 "+std::to_string(capture.nativeSkinReused.load(std::memory_order_relaxed))+
     "，已生成姿态的后续换绑 "+std::to_string(capture.sharedPoseDraws.load(std::memory_order_relaxed))+
     "，已验证跨命令缓冲换绑 "+std::to_string(capture.skinCrossDraws.load(std::memory_order_relaxed))+
     "，独立 MOD 派发 "+std::to_string(capture.skinDispatches.load(std::memory_order_relaxed))+"，双输出派发 "+std::to_string(capture.skinPairedDispatches.load(std::memory_order_relaxed))+"，换绑 "+std::to_string(capture.sharedDraws.load(std::memory_order_relaxed))+
     "，光照贴图换绑 "+std::to_string(capture.lightMapDraws.load(std::memory_order_relaxed))+"，法线贴图换绑 "+std::to_string(capture.normalMapDraws.load(std::memory_order_relaxed))+
     "，保持原样 "+std::to_string(capture.sharedMisses.load(std::memory_order_relaxed))+models);
    log("vulkan-skin-work","original_vertices="+std::to_string(capture.skinOriginalVertices.load(std::memory_order_relaxed))+
     " packed_vertices="+std::to_string(capture.skinPackedVertices.load(std::memory_order_relaxed))+
     " mod_dispatch_vertices="+std::to_string(capture.skinModVertices.load(std::memory_order_relaxed))+
     " trimmed_dispatches="+std::to_string(capture.skinTrimmedDispatches.load(std::memory_order_relaxed))+
     " live_trims="+std::to_string(capture.skinLiveTrims.load(std::memory_order_relaxed))+
     " live_saved="+std::to_string(capture.skinLiveSaved.load(std::memory_order_relaxed))+
     " saved_vertices="+std::to_string(capture.skinSavedVertices.load(std::memory_order_relaxed))+
     " shared_inputs="+std::to_string(capture.skinSharedInputs.load(std::memory_order_relaxed))+
     " native_range_reuse="+std::to_string(capture.skinNativeRangeReuse.load(std::memory_order_relaxed))+
     " paired_dispatches="+std::to_string(capture.skinPairedDispatches.load(std::memory_order_relaxed))+
     " pair_fallbacks="+std::to_string(capture.skinPairFallbacks.load(std::memory_order_relaxed))+
     " pair_state="+std::to_string(capture.skinPairState.load(std::memory_order_relaxed))+
     " pair_pipeline="+std::to_string(capture.skinPairPipeline.load(std::memory_order_relaxed))+
     " pair_pending="+std::to_string(capture.skinPairPending.load(std::memory_order_relaxed))+
     " compact_jobs="+std::to_string(capture.skinCompactJobs.load(std::memory_order_relaxed))+
     " paired_split_jobs="+std::to_string(capture.skinPairedSplits.load(std::memory_order_relaxed))+
     " pair_multiple="+std::to_string(capture.skinPairMultiple.load(std::memory_order_relaxed))+
     " pair_public="+std::to_string(capture.skinPairPublic.load(std::memory_order_relaxed))+
     " separate_mod_dispatches="+std::to_string(capture.skinDispatches.load(std::memory_order_relaxed))+
     " submitted_input_sets="+std::to_string(capture.skinUsageSets.load(std::memory_order_relaxed))+
     " submitted_distinct_vertices="+std::to_string(capture.skinUsedVertices.load(std::memory_order_relaxed))+
     " usage_omitted="+std::to_string(capture.skinUsageOmitted.load(std::memory_order_relaxed))+
     " usage_capture="+(capture.inspectShaders?"full":"off"));
   }else if(capture.tintHooks){std::string line=capture.tintOn.load(std::memory_order_relaxed)?"开启":"关闭";const bool textured=!capture.paimonTextureMod.empty();
    if(textured){const int upload=capture.textureUpload.load(std::memory_order_relaxed);line+=upload==1?"，贴图已排入队列":upload<0?"，贴图准备失败":"，等待贴图上传";}
    for(size_t i=0;i<2;i++)line+=(textured?(i==0?"，槽 0":"，槽 1"):(i==0?"，绿":"，紫"))+std::string("：换绑 ")+std::to_string(capture.tintDraws[i].load(std::memory_order_relaxed))+"，保持原样 "+std::to_string(capture.tintMisses[i].load(std::memory_order_relaxed));
    if(capture.skinnedModel)line+="，已匹配原版蒙皮 "+std::to_string(capture.originalSkinJobs.load(std::memory_order_relaxed))+
     "，独立 MOD 派发 "+std::to_string(capture.skinDispatches.load(std::memory_order_relaxed))+"，双输出派发 "+std::to_string(capture.skinPairedDispatches.load(std::memory_order_relaxed));
    log(capture.skinnedModel?"vulkan-skin-status":textured?"vulkan-texture-status":"vulkan-tint-status",line);
   }}
 }
 static uint64_t meshIndices(const std::vector<std::pair<uint32_t,uint32_t>>& subs){uint64_t n=0;for(auto& s:subs)n=std::max<uint64_t>(n,uint64_t(s.first)+s.second);return n;}
 std::string ibDescribe(const vkcap::Blob& b){std::string head;for(auto v:b.head16)head+=(head.empty()?"":" ")+std::to_string(v);
  return "上传 #"+std::to_string(b.seq)+"（"+b.via+"，"+std::to_string(b.bytes)+" 字节，即 16 位索引 "+std::to_string(b.bytes/2)+" 个或 32 位索引 "+(b.bytes%4?std::string("-"):std::to_string(b.bytes/4))+" 个，16 位最大值 "+std::to_string(b.max16)+"，前几个 16 位值 "+head+"）";}
 // The meshes of the diagnosed renderers whose index count is n (16-bit or 32-bit reading of the upload).
 std::string ibMeshes(const vkcap::Blob& b){std::string out;std::set<std::string> seen;
  for(auto& kv:texDiagSeen){auto& i=kv.second.info;uint64_t n=0;for(auto& s:i.layout.subs)if(s.known)n=std::max<uint64_t>(n,uint64_t(s.start)+s.count);
   if(!n||(n*2!=b.bytes&&n*4!=b.bytes)){continue;}auto k=i.meshName+"|"+i.name;if(!seen.insert(k).second)continue;out+=(out.empty()?"":"，")+texdiag::label(i)+" 网格 "+i.meshName+"（"+std::to_string(n)+" 个 "+(n*2==b.bytes?"16":"32")+" 位索引）";}
  return out.empty()?"诊断到的渲染器中没有这个索引数":out;}
 // An upload of a hash an NPC / monster mod names, tied to the one scene mesh with its index and vertex counts.
 bool sceneConfirm(const IbHit& h,const texdiag::TextureMod& m){auto ib=hex8(h.value);if(const auto* dm=deviceMap())if(dm->find(ib))return true;
  if(tickAt>=sceneHashAt){sceneHashAt=tickAt+2000;
  for(Ptr renderer:sceneRenderers(tickAt)){
   if(!alive(renderer))continue;
   try{Ptr mesh=meshGet(renderer);if(alive(mesh)&&!lowerLod(fingerprint(mesh).mesh))sceneMeshOf(renderer,mesh);}catch(const std::exception&){}
  }}
  uint8_t format=h.variant>>2;std::set<std::string> keys;auto look=[&](uint64_t n,uint64_t v){auto r=sceneShapes.equal_range({n,v});for(auto it=r.first;it!=r.second;++it)keys.insert(it->second);};
  if(format!=2){look(h.bytes/2,uint64_t(h.max16)+1);}if(format!=1&&h.bytes%4==0){look(h.bytes/4,uint64_t(h.max32)+1);}
  std::string what=m.name+"："+ib+"（上传 #"+std::to_string(h.seq)+"，"+vkcap::variantName(h.variant)+"）";
  if(keys.empty()){texSay0("scwait|"+m.name+"|"+ib,"texture-hash-wait",what+"：场景里还没有索引数和顶点数都相符的网格（靠近这个 NPC / 怪物）");return false;}
  if(keys.size()>1){std::string list;for(auto& k:keys)list+=(list.empty()?"":"，")+sceneByKey.at(k).mesh;texSay0("scamb|"+m.name+"|"+ib,"texture-hash-wait",what+"：网格 "+list+" 的索引数和顶点数都相符，无法确定，不关联");return false;}
  const auto& sm=sceneByKey.at(*keys.begin());CapMesh c;c.renderer=sm.renderer;c.mesh=sm.mesh;c.owner=sm.owner;c.vertices=sm.vertices;c.subs=sm.subs;c.indices=pcdb::indices(sm.subs);
  if(!devMap){devMap=std::make_shared<pcdb::DeviceMap>();}devMapPut(ib,vkcap::variantName(h.variant),"","",c);
  texSay0("scok|"+m.name+"|"+ib,"texture-hash-confirm",what+" = 网格 "+sm.mesh+"（"+std::to_string(sm.vertices)+" 顶点，"+std::to_string(c.indices)+" 索引"+(sm.owner.empty()?std::string():"，"+sm.owner)+"；场景里唯一索引数和顶点数都相符的），已记入本机 hash 表");return true;}
 bool ibConfirm(const IbHit& h){bool tied=false;
  for(auto& kv:texDiagDocs){if(!kv.second.mod)continue;auto& m=*kv.second.mod;std::vector<size_t> rules;
   for(size_t i=0;i<m.doc.rules.size();i++){std::string x=m.doc.rules[i].hash;for(auto& c:x)c=char(std::tolower(uint8_t(c)));if(x==hex8(h.value)&&m.doc.rules[i].first>=0)rules.push_back(i);}
   if(rules.empty())continue;
   if(m.character==texdiag::kScene){tied=sceneConfirm(h,m)||tied;continue;}
   // The index width the hash was read with: widened data was 16-bit, narrowed data 32-bit, as uploaded either.
   uint8_t format=h.variant>>2;std::vector<std::pair<uint64_t,uint64_t>> shapes;   // index count, vertex count
   if(format!=2){shapes.push_back({h.bytes/2,uint64_t(h.max16)+1});}if(format!=1&&h.bytes%4==0)shapes.push_back({h.bytes/4,uint64_t(h.max32)+1});
   std::vector<const texdiag::Renderer*> found;std::set<std::string> meshes;
   if(!ch.entity||ch.config!=m.character)continue;   // the diagnosed renderers are the controlled character's
   for(auto& d:texDiagSeen){auto& i=d.second.info;if(i.lod||!i.known()||i.layout.subs.empty())continue;uint64_t n=0;bool all=true;
    for(auto& sb:i.layout.subs){all=all&&sb.known;n=std::max<uint64_t>(n,uint64_t(sb.start)+sb.count);}
    if(!all){continue;}for(auto& sh:shapes)if(n==sh.first&&i.vertices==sh.second){found.push_back(&i);meshes.insert(i.meshName);break;}}
   std::string what=m.name+"："+hex8(h.value)+"（上传 #"+std::to_string(h.seq)+"，"+vkcap::variantName(h.variant)+"）";
   if(meshes.empty()){texSay0("ibwait|"+m.name+"|"+hex8(h.value),"texture-hash-wait",what+"：角色 "+std::to_string(m.character)+" 诊断到的完整网格中还没有索引数和顶点数都相符的（请打开队伍界面或角色详情）");continue;}
   if(meshes.size()>1){std::string list;for(auto& x:meshes)list+=(list.empty()?"":"，")+x;texSay0("ibamb|"+m.name+"|"+hex8(h.value),"texture-hash-wait",what+"：网格 "+list+" 的索引数和顶点数都相符，无法确定，不关联");continue;}
   const auto& R=*found[0];std::string slots;
   for(size_t ri:rules){const auto& r=m.doc.rules[ri];int slot=-1;for(size_t k=0;k<R.layout.subs.size();k++)if(int64_t(R.layout.subs[k].start)==r.first)slot=int(k);
    if(slot<0||R.materials.size()!=R.layout.subs.size()){slots+=(slots.empty()?"":"；")+r.section+"：match_first_index "+std::to_string(r.first)+(slot<0?" 不是子网格起点":" 是子网格起点，但材质数与子网格数不同")+"，不写入";continue;}
    slots+=(slots.empty()?"":"；")+r.section+" → 子网格 "+std::to_string(slot)+"（起点 "+std::to_string(r.first)+"）= 材质槽 "+std::to_string(slot)+" "+(size_t(slot)<R.materials.size()?R.materials[size_t(slot)].name:std::string());}
   texSay0("ibok|"+m.name+"|"+hex8(h.value)+"|"+R.meshName,"texture-hash-confirm",what+" = "+texdiag::label(R)+" 网格 "+R.meshName+"（"+std::to_string(R.vertices)+" 顶点，诊断到的网格中唯一索引数和顶点数都相符的）："+slots);
   // This device's map (hash-map.json): the hash and its mesh, for later sessions and other mods of the hash.
   {if(!devMap)devMap=std::make_shared<pcdb::DeviceMap>();auto ib=hex8(h.value);auto& x=devMap->byIb[ib];
    if(x.mesh!=R.meshName||x.vertices!=R.vertices){x.ib=ib;x.variant=vkcap::variantName(h.variant);x.renderer=normalize(R.name);x.mesh=R.meshName;x.avatar=R.avatar;x.build=abi::buildId;x.vertices=R.vertices;x.bones=R.bones;x.subs.clear();
     for(auto& sb:R.layout.subs){x.subs.push_back({uint32_t(sb.start),uint32_t(sb.count)});}
     if(pcDb){auto pc=pcDb->byIb.find(ib);if(pc!=pcDb->byIb.end()){x.character=pcDb->comps[pc->second[0]].character;x.component=pcDb->comps[pc->second[0]].name;}}devMapDirty=true;matchDirty=true;}}
   tied=true;}
  return tied;}
 void texSay0(const std::string& key,const std::string& state,const std::string& line){if(ibSaid.insert(key).second)log(state,line);}
 void ibHashTick(uint64_t now){auto& T=vkcap::tracker();if(!T.enabled)return;if(!ibSince)ibSince=now;if(now<ibAt)return;ibAt=now+1000;
  if(T.inspectShaders&&!T.publicAudit.enabled){shaderCaptureTick(T);}
  if(T.probing())drawProbeTick(T,now);
  if(T.probeOnly.load(std::memory_order_relaxed))return;
  auto fresh=T.take();const bool full=ctl.tex.hash==vkcap::Mode::Full;
  for(size_t pos=0;full&&pos<fresh.size();){
   constexpr size_t capacity=20000;
   const bool start=!ibFileStarted,rotate=ibFileLines==capacity;
   if(rotate)ibFileLines=0;
   std::string dump;
   while(pos<fresh.size()&&ibFileLines<capacity){
    const auto& b=fresh[pos++];
    dump+="#"+std::to_string(b.seq)+" "+std::to_string(b.bytes)+" bytes via "+b.via+" buffer "+hex(b.buffer)+"+"+std::to_string(b.offset)+" max16 "+std::to_string(b.max16)+" |";
    for(const auto& h:b.hashes)dump+=" "+std::to_string(h.variant)+"="+hex8(h.value);
    dump+="\n";
    ++ibFileLines;
   }
   worker.post([file=shared+"/ib-hashes.txt",chunk=std::move(dump),start,rotate]{
    std::error_code ec;
    if(start)std::filesystem::remove(file+".1",ec);
    if(rotate)std::filesystem::rename(file,file+".1",ec);
    std::ofstream out(file,(start||rotate)?std::ios::trunc:std::ios::app);
    if(start||rotate)out<<"# Vulkan 包装函数读到的索引上传；variant = format*4+kind（见 vk_capture.hpp）\n";
    out<<chunk;
   });
   ibFileStarted=true;
  }
  // Kept for rules switched on later and for uploads that come before their mesh: 50000 in full, 20000 otherwise.
  const size_t cap=full?50000:20000;
  for(auto& b:fresh){
   while(ibBlobs.size()>=cap)ibBlobs.pop_front();
   ibBlobs.push_back(std::move(b));
  }
  // What the mods ask for: rule hash -> the rules naming it.
  std::map<uint32_t,std::string> wanted;std::string key;
  for(auto& kv:texDiagDocs){if(!kv.second.mod)continue;auto& m=*kv.second.mod;for(auto& r:m.doc.rules){if(r.hash.size()!=8)continue;uint32_t v=0;bool ok=true;for(char c:r.hash){int d=std::isdigit(uint8_t(c))?c-'0':(c>='a'&&c<='f')?c-'a'+10:(c>='A'&&c<='F')?c-'A'+10:-1;ok=ok&&d>=0;v=v*16+uint32_t(d<0?0:d);}
    if(!ok){continue;}auto& w=wanted[v];if(w.find(m.name+"/"+r.section)==std::string::npos)w+=(w.empty()?"":", ")+m.name+"/"+r.section;}}
  ibWanted.clear();for(auto& kv:wanted){key+=hex8(kv.first)+kv.second;ibWanted.insert(hex8(kv.first));}bool all=key!=ibWantedKey;ibWantedKey=key;   // new rules: every upload kept is checked again
  size_t from=all?0:ibBlobs.size()-std::min(ibBlobs.size(),fresh.size());
  for(size_t i=from;i<ibBlobs.size();i++){auto& b=ibBlobs[i];for(auto& h:b.hashes){auto w=wanted.find(h.value);if(w==wanted.end())continue;
    if(!ibSaid.insert("hit|"+std::to_string(b.seq)+"|"+std::to_string(h.variant)).second)continue;
    log("ib-hash",hex8(h.value)+"（"+w->second+"）等于"+ibDescribe(b)+"，读取方式 "+vkcap::variantName(h.variant)+"；索引数相同的网格："+ibMeshes(b));
    if(ibHits.size()<4096)ibHits.push_back({b.seq,h.value,b.bytes,b.max16,b.max32,h.variant,b.via,false});}}
  for(auto& h:ibHits)if(!h.done)h.done=ibConfirm(h);
  devMapSave(now);
  auto st=T.stats();
  if(st.uploads!=ibReported&&(ibReported==0||now>=ibReportAt)){ibReported=st.uploads;ibReportAt=now+(full?10000:60000);
   log("ib-capture","已读取索引上传 "+std::to_string(st.uploads)+" 次（"+std::to_string(st.bytes>>20)+" MiB）：复制到索引缓冲 "+std::to_string(st.copies)+"，映射缓冲首次绑定 "+std::to_string(st.mappedBinds)+"；未读取：源未映射 "+std::to_string(st.notMapped)+"，越界 "+std::to_string(st.outOfRange)+"，超过 64 MiB "+std::to_string(st.tooLarge)+"，队列已满 "+std::to_string(st.dropped)+"；已包装的 Vulkan 查询 "+std::to_string(st.wrapped)+"，未包装（加载器未导出）"+std::to_string(st.resolved-st.wrapped));}
  if(!ibSaidNothing&&st.wrapped==0&&now-ibSince>=60000){ibSaidNothing=true;log("ib-capture","GIBox 启动以来游戏没有查询任何已包装的 Vulkan 函数：可能使用 OpenGL ES 绘制，或在 GIBox 加载前已完成查询；没有可读取的内容");}}

 // ---------------------------------------------------------------- every character's index buffers against the PC (0.7.82)
 // control.json textureMods.capture (on at the game's start, like ibHash): every character mesh shown is read (name,
 // vertices, submesh starts and counts; not GIBox's own meshes) and each index upload tied to the one mesh with its
 // index and vertex counts (an upload that came before its mesh was read is tied once it is). Every tied upload goes to
 // hash-map.json: one whose hash the PC database knows names that PC component (and is compared with its PC draw
 // starts in hash-report.txt); any other with its as-uploaded hashes, since Android's index data is the PC's byte for
 // byte and a mod for a character the database lacks names one of them. The matcher finds the mesh by it in later
 // sessions, without the capture. Read-only: nothing is written to the game.
 struct CapMesh {std::string renderer,mesh,avatar,owner;unsigned vertices=0,bones=0;bool lod=false;std::vector<std::pair<uint32_t,uint32_t>> subs;uint64_t indices=0;std::vector<std::string> hashes;};
 struct CapTie {std::string ib,variant,character,component,meshKey,note;uint64_t seq=0;uint32_t bytes=0,max16=0,max32=0;uint8_t form=0;std::vector<std::string> meshes;};
 std::map<std::string,CapMesh> capMeshes;std::multimap<std::pair<uint64_t,uint64_t>,std::string> capShape;std::set<std::pair<Ptr,Ptr>> capRead;std::map<std::string,CapTie> capTies,capOpen;
 std::set<uint64_t> capPending;
 std::set<std::pair<uint64_t,uint64_t>> capNewShapes;
 std::set<Ptr> capMeshRead;std::string capAllKey;uint64_t capAllLast=0,capAllMeshes=0,capAllAdded=0,capClones=0;uint64_t capSeq=0,capAt=0,capReportAt=0,capOther=0;unsigned capSkippedOurs=0;bool capDirty=false,capSaid=false;std::string capLast;
 static std::string capKey(const std::string& mesh,unsigned vertices,uint64_t indices){return mesh+"|"+std::to_string(vertices)+"|"+std::to_string(indices);}
 bool addCaptureMesh(const CapMesh& mesh){
  auto key=capKey(mesh.mesh,mesh.vertices,mesh.indices);
  if(!capMeshes.emplace(key,mesh).second)return false;
  auto shape=std::make_pair(mesh.indices,uint64_t(mesh.vertices));
  capShape.emplace(shape,std::move(key));capNewShapes.insert(shape);
  return true;
 }
 static std::string capKind(uint8_t v){return (v&3)==0?"数据":(v&3)==1?"IB":(v&3)==2?"IB|SRV|UAV":"IMMUTABLE";}
 // The meshes whose index and vertex counts an upload has, read with the index width its hash variant was taken with
 // (as uploaded: either width).
 std::vector<CapMesh*> capShapes(uint32_t bytes,uint32_t max16,uint32_t max32,uint8_t variant){std::vector<std::pair<uint64_t,uint64_t>> shapes;uint8_t format=variant>>2;
  if(format!=2){shapes.push_back({bytes/2,uint64_t(max16)+1});}if(format!=1&&bytes%4==0)shapes.push_back({bytes/4,uint64_t(max32)+1});
  std::vector<CapMesh*> out;for(auto& sh:shapes){auto r=capShape.equal_range(sh);for(auto it=r.first;it!=r.second;++it){auto m=capMeshes.find(it->second);if(m!=capMeshes.end()&&std::find(out.begin(),out.end(),&m->second)==out.end())out.push_back(&m->second);}}return out;}
 // hash-map.json: at most every 5 s; what is matched is matched again with it.
 void devMapSave(uint64_t now){if(!devMap||!devMapDirty||now<devMapSaveAt)return;devMapDirty=false;devMapSaveAt=now+5000;auto file=shared+"/hash-map.json",body=pcdb::writeMap(*devMap);
  worker.post([file,body]{try{writeAtomic(file,body);}catch(...){}});
  // Matching again only when a hash a mod's rule names was added (1.0.3): collecting a hundred other meshes used to
  // re-diagnose every texture mod each time the file was saved.
  if(devMapRelevant){devMapRelevant=false;texDiagMatched.clear();}}
 void devMapPut(const std::string& ib,const std::string& variant,const std::string& character,const std::string& component,const CapMesh& m){auto& e=devMap->byIb[ib];
  if(e.mesh==m.mesh&&e.vertices==m.vertices&&e.subs==m.subs&&e.character==character)return;
  if(ibWanted.count(ib))devMapRelevant=true;
  e=pcdb::Mesh{};e.ib=ib;e.variant=variant;e.character=character;e.component=component;e.renderer=normalize(m.renderer);e.mesh=m.mesh;e.avatar=m.avatar;e.owner=m.owner;e.build=abi::buildId;e.vertices=m.vertices;e.bones=m.bones;e.subs=m.subs;devMapDirty=true;matchDirty=true;}
 // One upload: tied to its mesh when exactly one read mesh has its counts; false while it is not (tried again later).
 bool capTie(const vkcap::Blob& b){const vkcap::Hash* pc=nullptr;const pcdb::Component* comp=nullptr;
  if(pcDb)for(auto& h:b.hashes){auto it=pcDb->byIb.find(hex8(h.value));if(it!=pcDb->byIb.end()){pc=&h;comp=&pcDb->comps[it->second[0]];break;}}
  auto ms=capShapes(b.bytes,b.max16,b.max32,pc?pc->variant:0);
  if(pc){auto ib=hex8(pc->value);CapTie t;t.ib=ib;t.variant=vkcap::variantName(pc->variant);t.character=comp->character;t.component=comp->name;t.seq=b.seq;t.bytes=b.bytes;t.max16=b.max16;t.max32=b.max32;t.form=uint8_t(pc->variant>>2);
   if(ms.size()!=1){for(auto* m:ms)t.meshes.push_back(m->avatar+" "+m->renderer+" "+m->mesh);
    t.note=ms.empty()?"读到的角色网格中没有索引数为 "+std::to_string(b.bytes/2)+"（16 位）或 "+std::to_string(b.bytes/4)+"（32 位）且顶点数相符的":std::to_string(ms.size())+" 个网格的索引数和顶点数都相符";
    if(!capTies.count(ib)){auto& o=capOpen[ib];if(o.note!=t.note)capDirty=true;o=t;}return false;}
   CapMesh& m=*ms[0];t.meshKey=capKey(m.mesh,m.vertices,m.indices);capOpen.erase(ib);auto old=capTies.find(ib);if(old!=capTies.end()&&old->second.meshKey==t.meshKey)return true;capTies[ib]=t;capDirty=true;
   devMapPut(ib,t.variant,comp->character,comp->name,m);
   // The other forms too: a mod made with another 3DMigoto build may carry one of them (the Traveler mod of 0.7.57 had
   // the IB-only one; the database's TravelerGirl has IB|SRV|UAV).
   for(auto& h:b.hashes)if((h.variant>>2)==(pc->variant>>2)&&(h.variant&3)&&h.value!=pc->value)devMapPut(hex8(h.value),vkcap::variantName(h.variant),comp->character,comp->name,m);
   log("hash-capture",ib+" = PC "+comp->character+" "+comp->name+"（上传 #"+std::to_string(b.seq)+"，"+t.variant+"）：网格 "+m.mesh+(m.avatar.empty()?std::string("（已加载，未显示）"):"，"+m.avatar+" / "+m.renderer)+"，"+std::to_string(m.vertices)+" 顶点，"+std::to_string(m.indices)+" 索引；子网格起点 "+capStarts(m.subs)+(pcdb::startsEqual(m.subs,comp->indexes)?"，与 PC 绘制起点一致":"，PC 绘制起点为 "+texdiag::joined(comp->indexes)));
   return true;}
  if(ms.size()!=1)return false;
  CapMesh& m=*ms[0];bool fresh=m.hashes.empty();
  for(auto& h:b.hashes){if((h.variant>>2)!=0)continue;if(fresh)m.hashes.push_back(capKind(h.variant)+" "+hex8(h.value));if(h.variant&3)devMapPut(hex8(h.value),vkcap::variantName(h.variant),"","",m);}
  if(fresh){capOther++;capDirty=true;}return true;}
 // The Type object of a class whose byval_arg sits where the renderer's does (the offset rendererType found).
 Ptr meshType(Ptr mesh){if(meshTypeObject)return meshTypeObject;require(byvalOffset!=0,"byval_arg 偏移尚未确定");Ptr k=load<Ptr>(mesh);
  require(k!=0&&e.call<Ptr>(abi::classFromType,k+byvalOffset,1)==k,"Mesh 类检查失败");Ptr t=e.call<Ptr>(abi::typeObject,k+byvalOffset);
  require(t!=0&&load<Ptr>(t+0x10)!=0,"缺少 Mesh 的 Type 对象");log("hash-capture","已找到 Mesh 的 Type 对象（byval_arg 位于 class+"+hex(byvalOffset)+"）");return meshTypeObject=t;}
 // An upload whose hash the PC database knows but no shown mesh has its counts: often a model the game loaded and does
 // not show (a list, the next character in the archive). Every loaded Mesh (findObjectsNative, mode 2 as
 // Resources.FindObjectsOfTypeAll) with such an upload's vertex count is read, and kept when its index and vertex counts
 // are the upload's; never a copy (an Instantiate'd "(Clone)": GIBox's restore snapshot of a replaced character's mesh
 // has the original's counts). Every second while that set of uploads changes (the archive unloads the previous
 // character within seconds), every 30 s while it does not.
 void capScanLoaded(uint64_t now,const std::vector<Ptr>& pool){if(capOpen.empty())return;std::string key;for(auto& kv:capOpen)key+=kv.first;
  if(now<capAllLast+(key==capAllKey?30000u:1000u))return;
  Ptr sample=0;for(Ptr r:pool){if(!alive(r))continue;Ptr m=meshGet(r);if(alive(m)){sample=m;break;}}if(!sample&&!meshTypeObject)return;
  capAllLast=now;capAllKey=key;
  std::set<std::pair<uint64_t,uint64_t>> want;std::set<uint64_t> verts;
  for(auto& kv:capOpen){auto& t=kv.second;if(t.form!=2){want.insert({t.bytes/2,uint64_t(t.max16)+1});verts.insert(uint64_t(t.max16)+1);}if(t.form!=1&&t.bytes%4==0){want.insert({t.bytes/4,uint64_t(t.max32)+1});verts.insert(uint64_t(t.max32)+1);}}
  Owned tmp;uint64_t looked=0,added=0;
  try{Ptr arr=e.call<Ptr>(abi::findObjectsNative,meshType(sample),int32_t(2));
   if(arr){pin(tmp,arr);for(Ptr m:pointers(arr,65536)){if(!alive(m))continue;looked++;Ptr nm=load<Ptr>(m+0x10);if(capMeshRead.count(nm))continue;
     uint64_t v=uint64_t(e.call<int32_t>(abi::meshVertices,m,Ptr(0)));if(!verts.count(v))continue;capMeshRead.insert(nm);
     texdiag::MeshLayout l;texDiagMesh(m,l);CapMesh c;bool all=!l.subs.empty();
     for(auto& sb:l.subs){all=all&&sb.known;c.subs.push_back({uint32_t(sb.start),uint32_t(sb.count)});}c.indices=pcdb::indices(c.subs);if(!all||!want.count({c.indices,v}))continue;
     auto fp=fingerprint(m);if(fp.mesh.find("(Clone)")!=std::string::npos){capClones++;continue;}c.mesh=fp.mesh;c.vertices=unsigned(v);c.bones=fp.bones;c.lod=lowerLod(fp.mesh);
     if(addCaptureMesh(c))added++;}}}
  catch(...){freeOwned(tmp);throw;}freeOwned(tmp);if(capMeshRead.size()>200000)capMeshRead.clear();
  capAllMeshes=looked;capAllAdded+=added;
  log("hash-capture","为 "+std::to_string(capOpen.size())+" 个未显示网格的 PC 上传扫描已加载网格：共 "+std::to_string(looked)+" 个，索引数和顶点数相符 "+std::to_string(added)+" 个");}
 void captureTick(uint64_t now){auto& T=vkcap::tracker();if(!ctl.tex.capture||!T.enabled||T.probeOnly)return;if(now<capAt)return;capAt=now+1000;
  if(!capSaid){capSaid=true;log("hash-capture","已开启：读取显示中的每个角色、NPC、怪物网格并关联索引上传，与 PC 数据库（"+(pcDb?pcDb->commit.substr(0,7):std::string("未安装"))+"）对比，写入 "+shared+"/hash-report.txt 和 hash-map.json"+(ctl.enabled?std::string():"；模型替换已关闭，只读取当前操控角色的渲染器（开启后读取整个场景）"));}
  if(!devMap)devMap=std::make_shared<pcdb::DeviceMap>();
  // 1. Meshes: what discovery and the controlled character show, at most 32 new ones a second; not a renderer GIBox
  //    has taken over (its mesh is GIBox's, not the game's upload).
  // Every active skinned renderer of the scene too (1.0.3): NPCs and monsters, whose mods name their own hashes.
  std::vector<Ptr> pool;try{pool=worldRenderers();}catch(const std::exception&){}
  {auto& sc=sceneRenderers(now);pool.insert(pool.end(),sc.begin(),sc.end());}unsigned reads=0;
  for(Ptr r:pool){if(reads>=32)break;try{if(!alive(r))continue;
    Ptr native=load<Ptr>(r+0x10);Ptr mesh=meshGet(r);if(!alive(mesh))continue;if(!capRead.insert({native,load<Ptr>(mesh+0x10)}).second)continue;reads++;
    auto info=texLightRead(r);if(!info.known())continue;CapMesh c;c.renderer=info.name;c.mesh=info.meshName;c.avatar=info.avatar;c.vertices=info.vertices;c.bones=info.bones;c.lod=info.lod;
    if(c.avatar.empty()){try{c.owner=ownerOf(r);}catch(const std::exception&){}if(c.owner.empty())continue;}
    for(auto& sb:info.layout.subs){c.subs.push_back({uint32_t(sb.start),uint32_t(sb.count)});}c.indices=pcdb::indices(c.subs);if(!c.indices)continue;
    addCaptureMesh(c);}
   catch(const std::exception&){}}
  if(capRead.size()>20000)capRead.clear();
  if(!rendererTypeObject){for(Ptr r:pool)if(alive(r)){try{rendererType(r);}catch(const std::exception&){}break;}}
  try{capScanLoaded(now,pool);}catch(const std::exception& ex){log("hash-capture",std::string("未能扫描已加载网格：")+ex.what());capAllLast=now+60000;}
  // Upload sequence numbers are monotonic, including across dropped records.
  // Only inspect the new suffix on idle ticks. If a mesh arrived late, prune
  // retries by shape before doing PC hash lookups and the full ambiguity check.
  auto fresh=std::upper_bound(ibBlobs.begin(),ibBlobs.end(),capSeq,
   [](uint64_t seq,const vkcap::Blob& blob){return seq<blob.seq;});
  if(!ibBlobs.empty())capPending.erase(capPending.begin(),capPending.lower_bound(ibBlobs.front().seq));
  if(!capNewShapes.empty()){
   capDirty=true;
   if(!capPending.empty())for(auto it=ibBlobs.begin();it!=fresh;++it){
    const auto& b=*it;
    if(!capNewShapes.count({b.bytes/2,uint64_t(b.max16)+1})&&
       (b.bytes%4||!capNewShapes.count({b.bytes/4,uint64_t(b.max32)+1})))continue;
    if(capPending.count(b.seq)&&capTie(b))capPending.erase(b.seq);
   }
   capNewShapes.clear();
  }
  for(;fresh!=ibBlobs.end();++fresh){
   capSeq=fresh->seq;
   if(!capTie(*fresh))capPending.insert(capSeq);
  }
  devMapSave(now);
  // 3. The report.
  if(capDirty&&now>=capReportAt){capDirty=false;capReportAt=now+5000;auto file=shared+"/hash-report.txt",body=captureReport();worker.post([file,body]{try{writeAtomic(file,body);}catch(...){}});
   std::string sum="已读角色网格 "+std::to_string(capMeshes.size())+" 个，已关联网格的 PC 索引缓冲 hash "+std::to_string(capTies.size())+" 个，尚未关联 "+std::to_string(capOpen.size())+" 个，按自身 hash 记录的其他网格 "+std::to_string(capOther)+" 个";
   if(sum!=capLast){capLast=sum;log("hash-capture",sum+"；报告 "+file);}}}
 static std::string capStarts(const std::vector<std::pair<uint32_t,uint32_t>>& subs){std::string o;for(auto& s:subs)o+=(o.empty()?"":",")+std::to_string(s.first);return "["+o+"]";}
 std::string captureReport(){std::string o="GIBox hash 对比报告：安卓采集的索引缓冲 vs PC（GI-Model-Importer-Assets）\n";
  o+="游戏版本 "+std::string(abi::buildId).substr(0,8)+"；PC 数据库 "+(pcDb?pcDb->source+" @"+pcDb->commit.substr(0,7)+"（"+pcDb->date+"）":std::string("未安装（打开一次 GIBox App 会装上）"))+"\n";
  o+="本次读到角色网格 "+std::to_string(capMeshes.size())+" 个；与 PC 索引缓冲 hash 相同的上传对应到网格 "+std::to_string(capTies.size())+" 个，未对应 "+std::to_string(capOpen.size())+" 个；本机 hash-map.json 共 "+std::to_string(devMap?devMap->byIb.size():0)+" 个 hash（含之前几次；PC 没有的网格按三种上传方式各记一条），随 App 提供的 device-hashes.json "+std::to_string(bundledMap?bundledMap->byIb.size():0)+" 个\n";
  o+="说明：hash 相同 = 安卓上传的索引数据逐字节等于 PC 的；“起点”是各子网格的 indexStart，PC 的是各段 match_first_index。\n";
  if(!ctl.enabled)o+="注意：模型替换总开关关着，场景里只读到当前操控角色的渲染器；其他角色靠“已加载的网格”补读（只限 hash 与 PC 相同的上传）\n";
  if(capAllMeshes)o+="已加载网格扫描：最近一次看了 "+std::to_string(capAllMeshes)+" 个网格，累计补读 "+std::to_string(capAllAdded)+" 个（与 PC 相同、但没显示的上传）"+(capClones?"，跳过 "+std::to_string(capClones)+" 个复制出来的网格（(Clone)，如 GIBox 为还原保存的副本）":"")+"\n";
  // Per PC character with something tied (this session or earlier): every component, tied or not.
  std::map<std::string,std::vector<size_t>> chars;std::set<std::string> any;for(auto& kv:capTies)any.insert(kv.second.character);const pcdb::DeviceMap* known=deviceMap();if(known)known->each([&](const pcdb::Mesh& x){if(!x.character.empty())any.insert(x.character);});
  if(pcDb)for(size_t i=0;i<pcDb->comps.size();i++)if(any.count(pcDb->comps[i].character))chars[pcDb->comps[i].character].push_back(i);
  o+="\n== 和 PC 对上的角色（"+std::to_string(chars.size())+" 个）\n";
  std::set<std::string> tiedMeshes;
  for(auto& kv:chars){unsigned av=pcDb->characters.count(kv.first)?pcDb->characters.at(kv.first):0;o+=kv.first+(av?"（AvatarId "+std::to_string(av)+"）":"（没有对应的 AvatarId）")+"\n";
   for(size_t i:kv.second){auto& c=pcDb->comps[i];o+="  "+(c.name.empty()?std::string("（无名部件）"):c.name)+"  ";
    if(c.ib.empty()){std::string tx;for(auto& sub:c.textures)for(auto& b:sub)tx+=(tx.empty()?"":" ")+b.first+"="+b.second;o+="PC 没有它的索引缓冲 hash（只有贴图："+tx+"）；按部件名对应\n";continue;}
    o+="ib "+c.ib+"  PC 起点 "+texdiag::joined(c.indexes)+(c.counts.empty()?"":" 数量 "+texdiag::joined(c.counts))+"\n";
    auto t=capTies.find(c.ib);const pcdb::Mesh* dm=known?known->find(c.ib):nullptr;
    if(t!=capTies.end()){auto m=capMeshes.find(t->second.meshKey);if(m!=capMeshes.end()){auto& x=m->second;tiedMeshes.insert(t->second.meshKey);bool same=pcdb::startsEqual(x.subs,c.indexes);
      std::string counts;for(auto& sb:x.subs)counts+=(counts.empty()?"":",")+std::to_string(sb.second);
      o+="      = "+(x.avatar.empty()?std::string("（已加载、未显示）"):x.avatar+" / "+x.renderer)+" / 网格 "+x.mesh+"（"+std::to_string(x.vertices)+" 顶点，"+std::to_string(x.indices)+" 索引）；安卓起点 "+capStarts(x.subs)+" 数量 ["+counts+"] "+(same?"与 PC 一致 ✓":"与 PC 不同 ✗")+"；上传方式："+t->second.variant+"\n";continue;}}
    auto op=capOpen.find(c.ib);
    if(dm){o+=std::string(devMap&&devMap->byIb.count(c.ib)?"      之前采集过":"      随 App 提供的 hash 表")+"（版本 "+dm->build.substr(0,8)+"）："+(dm->avatar.empty()?std::string("（已加载、未显示）"):dm->avatar+" / "+dm->renderer)+" / 网格 "+dm->mesh+"（"+std::to_string(dm->vertices)+" 顶点）起点 "+capStarts(dm->subs)+(pcdb::startsEqual(dm->subs,c.indexes)?" 与 PC 一致 ✓":" 与 PC 不同 ✗")+(op!=capOpen.end()?"；本次也见到了 hash 相同的上传":"")+"\n";continue;}
    if(op!=capOpen.end()){o+="      本次见到 hash 相同的上传（#"+std::to_string(op->second.seq)+"，"+op->second.variant+"），但没读到对应网格："+op->second.note;for(auto& x:op->second.meshes){o+="；"+x;}o+="\n";continue;}
    o+="      本次没见到与它 hash 相同的上传（这件衣服/部件没出现，或安卓的索引数据与 PC 不同）\n";}}
  // PC hashes uploaded but tied to no single mesh, of characters not above (a character GIBox replaces by a mesh mod
  // shows GIBox's mesh, not the game's).
  {std::string open;for(auto& kv:capOpen){if(chars.count(kv.second.character))continue;open+="  "+kv.second.character+" "+kv.second.component+"  ib "+kv.first+"（上传 #"+std::to_string(kv.second.seq)+"）："+kv.second.note;
    for(auto& x:kv.second.meshes){open+="；"+x;}open+="\n";}
   if(!open.empty())o+="\n== 上传的 hash 和 PC 相同、但没读到对应网格的（hash 相同已说明数据一致；没读到网格多半是角色只被预加载没显示、显示太短，或正被 GIBox 的模型 MOD 替换）\n"+open;}
  // Character meshes with no PC hash, per character: their own hashes (in hash-map.json, so a mod naming one is found).
  std::map<uint32_t,std::vector<const vkcap::Blob*>> bySize;for(auto& b:ibBlobs)bySize[b.bytes].push_back(&b);
  std::map<std::string,std::vector<const CapMesh*>> byAvatar;unsigned lods=0;for(auto& kv:capMeshes){if(tiedMeshes.count(kv.first))continue;if(kv.second.lod){lods++;continue;}
   byAvatar[kv.second.avatar.empty()&&!kv.second.owner.empty()?"NPC / 怪物 / 其他："+kv.second.owner:kv.second.avatar].push_back(&kv.second);}
  std::string rest;unsigned n=0,recorded=0;
  for(auto& av:byAvatar){rest+=(av.first.empty()?std::string("（已加载、未显示的网格）"):av.first)+"\n";for(auto* x:av.second){if(n>=600)break;n++;
    rest+="  "+x->renderer+" / 网格 "+x->mesh+"（"+std::to_string(x->vertices)+" 顶点，"+std::to_string(x->indices)+" 索引，起点 "+capStarts(x->subs)+"）";
    std::string hs;for(auto& h:x->hashes)hs+=(hs.empty()?"":"，")+h;
    if(hs.empty())for(uint64_t w:{uint64_t(2),uint64_t(4)}){auto it=bySize.find(uint32_t(x->indices*w));if(it==bySize.end())continue;for(auto* b:it->second){uint32_t mx=w==2?b->max16:b->max32;if(uint64_t(mx)+1!=x->vertices)continue;
      for(auto& h:b->hashes){if((h.variant>>2)==0)hs+=(hs.empty()?"":"，")+capKind(h.variant)+" "+hex8(h.value);}break;}if(!hs.empty())break;}
    if(!x->hashes.empty())recorded++;
    rest+=hs.empty()?"：没见到它的上传\n":"：hash "+hs+(x->hashes.empty()?"（同样大小的网格不止一个，没记入 hash-map）\n":"（已记入 hash-map）\n");}}
  o+="\n== 安卓网格（角色、NPC、怪物）里 PC 数据库没有的（"+std::to_string(byAvatar.size())+" 个角色或对象，"+std::to_string(n)+" 个完整模型，"+std::to_string(recorded)+" 个已按自己的 hash 记入 hash-map："
   +"MOD 用到这些 hash 时直接认出网格）"+(lods?"；另有 "+std::to_string(lods)+" 个低精度 LOD 未列出":"")+(capSkippedOurs?"；跳过 "+std::to_string(capSkippedOurs)+" 个正被 GIBox 模型替换的渲染器":"")+"\n"+rest;
  return o;}

 // ---------------------------------------------------------------- material property names
 // Shader.PropertyToID of a property name (a managed string from newString), cached per name: the direct textures and
 // texture-only mods write and read material textures by it.
 std::map<std::string,int32_t> propertyIds;
 Ptr managedName(const char* n){Ptr str=e.call<Ptr>(abi::newString,Ptr(0),n);require(str!=0,"托管字符串分配失败");return str;}
 int32_t propertyId(const char* n){auto it=propertyIds.find(n);if(it!=propertyIds.end())return it->second;int32_t id=e.call<int32_t>(abi::propertyToId,managedName(n),Ptr(0));propertyIds[n]=id;return id;}

 // ---------------------------------------------------------------- engine helpers (game thread)
 std::string name(Ptr p){require(alive(p),"Unity 对象已销毁");Ptr s=e.get(abi::getName,p);if(!s)return {};auto n=load<uint32_t>(s+0x10);require(n<=1024,"Unity 名称超出长度上限");std::string out;for(unsigned i=0;i<n;i++){unsigned a=load<uint16_t>(s+0x14+i*2);if(a>=0xd800&&a<=0xdbff){require(i+1<n,"UTF-16 名称无效");unsigned b=load<uint16_t>(s+0x14+(++i)*2);require(b>=0xdc00&&b<=0xdfff,"UTF-16 名称无效");a=0x10000+((a-0xd800)<<10)+(b-0xdc00);}utf8(out,a);}return out;}
 void pin(Owned& o,Ptr p){if(!p)return;auto h=e.call<uint32_t>(abi::pin,p,2,Ptr(0));require(h!=0,"GC 句柄分配失败");o.handles.push_back(h);}
 void freeOwned(Owned& roots){for(auto handle:roots.handles)e.call<void>(abi::unpin,handle);roots.handles.clear();}
 std::vector<Ptr> managerEntities(Ptr m,unsigned field){std::vector<Ptr> out;Ptr list=load<Ptr>(m+field);if(!list)return out;Ptr a=load<Ptr>(list+0x10);unsigned n=load<uint32_t>(list+0x18);
  if(!a||n>1024||length(a,1024)<n){return out;}
  for(unsigned i=0;i<n;i++){if(Ptr x=load<Ptr>(a+0x20+i*8))out.push_back(x);}
  return out;}
 // Game 7.2 reshuffled the manager's and the entity's fields among others of the same type (offsets.hpp managerLists,
 // managerIds, entityIds). Each tick before they are known, every combination is tried: a manager ID that is nonzero, an
 // entity field whose values are nonzero and distinct over a manager list and equal that ID for exactly one entity (the
 // runtime ID), and another entity field of that entity holding a character config ID (10000000..10001999). What fits is
 // kept across ticks (and character switches) and taken only once a single (manager ID, runtime ID, config ID) is left;
 // until then there is no current character, and the candidates left are logged whenever they change.
 struct Layout {bool known=false;uint16_t list=0,current=0,config=0,runtime=0;std::set<std::array<uint16_t,3>> left;std::map<std::array<uint16_t,3>,uint16_t> lists;bool seeded=false;unsigned agree=0;std::string said;} lay;
 void calibrate(Ptr m){std::set<std::array<uint16_t,3>> fit;std::map<std::array<uint16_t,3>,uint16_t> lists;std::map<std::array<uint16_t,3>,unsigned> config;
  for(uint16_t L:abi::managerLists){auto ents=managerEntities(m,L);if(ents.empty())continue;
   for(uint16_t M:abi::managerIds){unsigned cur=load<uint32_t>(m+M);if(!cur)continue;
    for(uint16_t R:abi::entityIds){std::set<unsigned> seen;bool distinct=true;Ptr hit=0;unsigned hits=0;
     for(Ptr x:ents){unsigned v=load<uint32_t>(x+R);if(!v||!seen.insert(v).second){distinct=false;break;}if(v==cur){hit=x;hits++;}}
     if(!distinct||hits!=1)continue;
     for(uint16_t C:abi::entityIds){if(C==R)continue;unsigned c=load<uint32_t>(hit+C);if(c<10000000||c>10001999)continue;std::array<uint16_t,3> k{M,R,C};fit.insert(k);lists.emplace(k,L);config.emplace(k,c);}}}}
  if(fit.empty())return;   // not in the world yet (no current ID), or nothing reads as it should: wait
  if(!lay.seeded){lay.left=fit;lay.seeded=true;}else{std::set<std::array<uint16_t,3>> both;for(auto& k:lay.left)if(fit.count(k))both.insert(k);lay.left=both;}
  for(auto& k:lay.left)if(lists.count(k))lay.lists[k]=lists[k];
  auto hx=[](unsigned v){char b[8];std::snprintf(b,sizeof b,"0x%x",v);return std::string(b);};
  std::string s;for(auto& k:lay.left){s+=(s.empty()?"":"；")+std::string("manager id ")+hx(k[0])+"，runtime id "+hx(k[1])+"，config id "+hx(k[2])+"（list "+hx(lay.lists[k])+(config.count(k)?"，config "+std::to_string(config[k]):"")+"）";}
  // Fields that always held the same values: several runtime-ID fields left with the same manager and config field,
  // equal on every entity of the list for 30 calibrations in a row, are taken as one (the lowest offset).
  if(lay.left.size()>1){bool same=true;auto first=*lay.left.begin();for(auto& k:lay.left)same=same&&k[0]==first[0]&&k[2]==first[2];
   if(same){auto ents=managerEntities(m,lay.lists[first]);for(Ptr x:ents)for(auto& k:lay.left)same=same&&load<uint32_t>(x+k[1])==load<uint32_t>(x+first[1]);}
   lay.agree=same?lay.agree+1:0;
   if(lay.agree>=30){std::string fs;for(auto& k:lay.left)fs+=(fs.empty()?"":"、")+hx(k[1]);lay.left={first};s+="；runtime ID 字段 "+fs+" 在每个实体上连续 30 次取值相同，按同一字段处理（"+hx(first[1])+"）";}}
  if(lay.left.size()==1){auto k=*lay.left.begin();lay.known=true;lay.current=k[0];lay.runtime=k[1];lay.config=k[2];lay.list=lay.lists[k];
   abi::liveConfig.store(lay.config);abi::liveRuntime.store(lay.runtime);
   log("layout","已按字段内容确定本版本的实体字段："+s);return;}
  if(lay.left.empty()){lay.seeded=false;s="没有符合的组合（之前符合的已不再符合），重新开始";}
  if(s!=lay.said){lay.said=s;log("layout-wait","仍有 "+std::to_string(lay.left.size())+" 种字段组合符合，等待只剩一种："+s);}}
 Character current(){Ptr root=load<Ptr>(e.base+abi::at(abi::manager));if(!root)return {};Ptr m=load<Ptr>(root+abi::managerSlot);if(!m)return {};
  if(!lay.known){calibrate(m);if(!lay.known)return {};}
  unsigned id=load<uint32_t>(m+lay.current);if(!id)return {};for(Ptr ent:managerEntities(m,lay.list)){if(load<uint32_t>(ent+lay.runtime)==id){unsigned config=load<uint32_t>(ent+lay.config);if(config>=10000000&&config<=10001999)return {ent,id,config};}}return {};}
 // The renderer owner is null while the character is still loading: no renderers yet, not an error.
 std::vector<Ptr> worldRenderers(){if(!ch.entity)return {};Ptr o=load<Ptr>(ch.entity+abi::entityVisual);if(!o)return {};Ptr list=load<Ptr>(o+abi::visualRenderers);if(!list)return {};auto renderers=pointers(list,64);if(!skinnedRendererClass)for(Ptr r:renderers)if(alive(r)){skinnedRendererClass=load<Ptr>(r);break;}return renderers;}
 // Original mesh asset under a renderer, even while one of our meshes is attached to it.
 // MeshFilter components are kept distinct from skinned renderers, including their GC roots and native identities.
 Ptr skinnedRendererClass=0;
 bool skinnedRenderer(Ptr r)const{return r&&skinnedRendererClass&&load<Ptr>(r)==skinnedRendererClass&&load<Ptr>(r+0x10)>4096;}
 Ptr bonesGet(Ptr r){return skinnedRenderer(r)?e.get(abi::getBones,r):0;}
 struct SceneRoots {Owned roots;std::vector<Ptr> arrays;};SceneRoots sceneListRoots;
 void scenePin(SceneRoots& roots,Ptr array){if(array){pin(roots.roots,array);roots.arrays.push_back(array);}}
 void sceneClear(SceneRoots& roots){freeOwned(roots.roots);roots.arrays.clear();}
 struct RigidRef:Owned {Ptr native=0,filter=0,filterNative=0;};std::map<Ptr,RigidRef> rigidRefs;Owned rigidTypeRoots;
 Ptr meshGet(Ptr renderer){return skinnedRenderer(renderer)?e.get(abi::getMesh,renderer):0;}
 Fingerprint fingerprint(Ptr mesh,bool fresh=false){Ptr native=load<Ptr>(mesh+0x10);auto key=std::make_pair(native,load<uint32_t>(native+8));if(!fresh)if(auto* hit=fpCache.find(key))return *hit;
  Ptr data=load<Ptr>(native+abi::meshData);require(data!=0,"Mesh 数据为空");Fingerprint f;f.mesh=name(mesh);f.vertices=load<uint32_t>(data+0x74);f.submeshes=load<uint32_t>(data+0xc0);f.bones=uint32_t(load<uint64_t>(data+0xe0));
  fpCache.put(key,f);return f;}
 // System.Type of SkinnedMeshRenderer, for FindObjectsOfType. Il2CppClass is laid out differently in this game, so the
 // offset B of byval_arg is found from two independent signs, read from the renderer class and from the element
 // classes of the renderer's own Material[] / Transform[] arrays:
 //  pair:  every class also keeps this_arg, a copy of byval_arg with only the byref bit set, so each class has two
 //         Il2CppTypes at the same offsets (B, T) with equal data/attrs/kind and flags differing by that one bit,
 //         and the data differs between classes (each class has its own type index);
 //  array: an array class's byval_arg points at the element class's byval_arg, i.e. at element+B.
 // A candidate is confirmed with Class::FromIl2CppType on every class before il2cpp creates (and caches) the Type object.
 // Nothing is assumed about the type enum values, the byref bit position or whether B and T are adjacent.
 static constexpr unsigned typeSpan=0x180;
 static bool typePair(Ptr c,unsigned b,unsigned t){Ptr x=c+b,y=c+t;if(load<uint64_t>(x)!=load<uint64_t>(y)||load<uint16_t>(x+8)!=load<uint16_t>(y+8))return false;
  uint8_t k=load<uint8_t>(x+0xa);if(k==0||k>0x1e||k!=load<uint8_t>(y+0xa))return false;uint8_t fb=load<uint8_t>(x+0xb),ft=load<uint8_t>(y+0xb),d=uint8_t(fb^ft);return d&&!(d&(d-1))&&(ft&d);}
 std::string classDump(const char* label,Ptr c){std::string out=std::string(label)+" "+hex(c)+"\n";for(unsigned off=0;off<typeSpan;off+=8)out+=hex(off)+"="+hex(load<uint64_t>(c+off))+(off%32==24?"\n":" ");return out;}
 Ptr rendererType(Ptr renderer){if(!skinnedRendererClass&&alive(renderer))skinnedRendererClass=load<Ptr>(renderer);if(rendererTypeObject)return rendererTypeObject;Ptr klass=load<Ptr>(renderer);require(klass!=0,"缺少渲染器类");
  std::vector<Ptr> elements,arrays;
  for(abi::Offset getter:{abi::getMaterials,abi::getBones}){Owned tmp;
   try{Ptr arr=e.get(getter,renderer);if(arr){pin(tmp,arr);Ptr ak=load<Ptr>(arr),ek=0;for(Ptr el:pointers(arr,512)){if(el&&(ek=load<Ptr>(el)))break;}
     if(ak&&ek&&ek!=klass&&std::find(elements.begin(),elements.end(),ek)==elements.end()){elements.push_back(ek);arrays.push_back(ak);}}}
   catch(...){freeOwned(tmp);throw;}freeOwned(tmp);}
  std::map<unsigned,unsigned> votes;for(size_t i=0;i<elements.size();i++)for(unsigned b=0;b+16<=typeSpan;b+=8){if(load<Ptr>(arrays[i]+b)==elements[i]+b)votes[b]++;}
  std::map<unsigned,unsigned> pairs;  // B -> T, present in the renderer class and every element class
  if(!elements.empty())for(unsigned b=0;b+16<=typeSpan;b+=8)for(unsigned t=0;t+16<=typeSpan;t+=8){
   if((b<t?t-b:b-t)<16||!typePair(klass,b,t)){continue;}uint8_t kind=load<uint8_t>(klass+b+0xa),bit=uint8_t(load<uint8_t>(klass+t+0xb)^load<uint8_t>(klass+b+0xb));std::set<uint64_t> data{load<uint64_t>(klass+b)};bool ok=true;
   for(Ptr c:elements){if(!typePair(c,b,t)||load<uint8_t>(c+b+0xa)!=kind||uint8_t(load<uint8_t>(c+t+0xb)^load<uint8_t>(c+b+0xb))!=bit||!data.insert(load<uint64_t>(c+b)).second){ok=false;break;}}
   if(ok&&!pairs.count(b))pairs[b]=t;}
  // Both signs first, then a pair, then array votes alone (which still need a plausible, shared kind byte).
  std::vector<std::pair<unsigned,unsigned>> order;std::set<unsigned> all;for(auto& kv:votes)all.insert(kv.first);for(auto& kv:pairs)all.insert(kv.first);
  for(unsigned b:all){unsigned score=(pairs.count(b)?2000u:0u)+(votes.count(b)?1000u+votes[b]:0u);order.push_back({score,b});}std::sort(order.rbegin(),order.rend());
  std::string rejected;
  for(auto& o:order){unsigned b=o.second;uint8_t kind=load<uint8_t>(klass+b+0xa);if(kind==0||kind>0x1e){continue;}bool same=true;for(Ptr c:elements){same=same&&load<uint8_t>(c+b+0xa)==kind;}if(!same){continue;}
   if(e.call<Ptr>(abi::classFromType,klass+b,1)!=klass){rejected+=hex(b)+" ";continue;}bool all_ok=true;for(Ptr c:elements){all_ok=all_ok&&e.call<Ptr>(abi::classFromType,c+b,1)==c;}if(!all_ok){rejected+=hex(b)+"(elements) ";continue;}
   Ptr type=e.call<Ptr>(abi::typeObject,klass+b);require(type!=0&&load<Ptr>(type+0x10)!=0,"缺少 Type 对象");
   log("renderer-type","byval_arg 位于 class+"+hex(b)+(pairs.count(b)?"，this_arg 位于 +"+hex(pairs[b]):std::string("，没有 this_arg 配对"))+"，数组票数 "+std::to_string(votes.count(b)?votes[b]:0)+"，类 "+std::to_string(elements.size()+1)+" 个");
   byvalOffset=b;return rendererTypeObject=type;}
  // Not found: record the classes once so the layout can be read from the log.
  if(!typeDumped){typeDumped=true;std::string v,pr;for(auto& kv:votes)v+=hex(kv.first)+":"+std::to_string(kv.second)+" ";for(auto& kv:pairs)pr+=hex(kv.first)+"/"+hex(kv.second)+" ";
   std::string dump="votes "+v+"\npairs "+pr+"\nrejected "+rejected+"\n"+classDump("renderer",klass);for(size_t i=0;i<elements.size();i++)dump+=classDump(i?"element2":"element1",elements[i])+classDump(i?"array2":"array1",arrays[i]);log("renderer-type-dump",dump);}
  throw std::runtime_error("未找到 SkinnedMeshRenderer 的 Il2CppType（类 "+std::to_string(elements.size()+1)+" 个，配对 "+std::to_string(pairs.size())+" 个，数组票数 "+std::to_string(votes.size())+"）");}
 std::vector<Ptr> sceneList;uint64_t sceneListAt=0;
 const std::vector<Ptr>& sceneRenderers(uint64_t now){if(now<sceneListAt)return sceneList;sceneListAt=now+2000;
  Ptr sample=0;try{for(Ptr r:worldRenderers())if(alive(r)){sample=r;break;}}catch(const std::exception&){}if(!sample&&!rendererTypeObject)return sceneList;
  vkcap::RenderPerf::Scope timing(vkcap::tracker().perf,vkcap::RenderPerf::Unity);
  Owned tmp;try{Ptr found=e.call<Ptr>(abi::findObjectsOfType,rendererType(sample),Ptr(0));sceneClear(sceneListRoots);sceneList.clear();if(found){scenePin(sceneListRoots,found);for(Ptr r:pointers(found,8192))sceneList.push_back(r);}}
  catch(const std::exception& ex){log("find-error",std::string("场景渲染器：")+ex.what());sceneListAt=now+10000;}freeOwned(tmp);return sceneList;}
 // A renderer of no avatar: the name at the top of its skeleton (the NPC's or monster's object), "(Clone)" dropped.
 std::string ownerOf(Ptr renderer){Owned tmp;std::string top;
  try{Ptr ba=bonesGet(renderer);if(ba){pin(tmp,ba);auto bones=pointers(ba,512);Ptr t=bones.empty()?0:bones[0];for(unsigned i=0;i<32&&alive(t);i++){top=name(t);t=e.get(abi::getParent,t);}}}
  catch(...){freeOwned(tmp);throw;}freeOwned(tmp);auto c=top.find("(Clone)");if(c!=std::string::npos)top.erase(c);while(!top.empty()&&top.back()==' ')top.pop_back();return top;}

 struct VulkanActivity {uint64_t draws=0,lastAt=0;};
 std::vector<VulkanActivity> vulkanActivity,vulkanTextureActivity;
 std::vector<bool> vulkanFirstSkinSaid,vulkanWaitingSkinSaid,vulkanFirstTextureSaid,vulkanOriginalSaid;
 std::vector<unsigned> vulkanReportedUi;
 uint64_t vulkanStatusVersion=~0ull;
 void syncVulkanStatus(const vkcap::Tracker& gpu){
  if(vulkanStatusVersion==gpu.registryVersion)return;
  vulkanStatusVersion=gpu.registryVersion;
  vulkanActivity.assign(gpu.skinMods.size(),{});vulkanTextureActivity.assign(gpu.renderMods.size(),{});
  vulkanFirstSkinSaid.assign(gpu.skinMods.size(),false);vulkanWaitingSkinSaid.assign(gpu.skinMods.size(),false);
  vulkanFirstTextureSaid.assign(gpu.renderMods.size(),false);
  vulkanOriginalSaid.assign(gpu.renderMods.size(),false);
  vulkanReportedUi.assign(gpu.renderMods.size(),0);
 }
 void vulkanTextureStatus(std::vector<std::string>& active,uint64_t now){
  auto& gpu=vkcap::tracker();
  if(!gpu.renderTextures)return;
  if(!externalVulkan){for(const auto& [event,message]:gpu.takeTextureEvents()){log(event,message);}}
  if(!gpu.routesReady.load(std::memory_order_acquire))return;
  std::shared_lock<std::shared_mutex> lock(gpu.registryMutex);syncVulkanStatus(gpu);
  const auto enabled=std::atomic_load(&gpu.activeRenderMods);
  for(size_t i=0;i<gpu.renderMods.size();i++){
   auto& recent=vulkanTextureActivity[i];
   const auto draws=gpu.renderDraws[i].load(std::memory_order_relaxed);
   if(!enabled->count(unsigned(i))){recent={draws,0};continue;}
   if(draws&&!vulkanFirstTextureSaid[i]){
    log("vulkan-texture-draw",gpu.renderMods[i]+"：已按绘制上下文换绑贴图");
    vulkanFirstTextureSaid[i]=true;
   }
   if(!vulkanOriginalSaid[i]&&gpu.renderedOriginalIni[i].load(std::memory_order_relaxed)){
    log("vulkan-ini-draw",gpu.renderMods[i]+"：已执行原始 INI 的 Vulkan 绘制规则");
    vulkanOriginalSaid[i]=true;
   }
   const auto ui=gpu.renderedUi[i].load(std::memory_order_relaxed);
   const auto newlyDrawn=ui&~vulkanReportedUi[i];
   if(newlyDrawn&vkcap::AvatarTexture){log("vulkan-ui-draw",gpu.renderMods[i]+"：头像已换绑");}
   if(newlyDrawn&vkcap::NamecardTexture){log("vulkan-ui-draw",gpu.renderMods[i]+"：名片已换绑");}
   if(newlyDrawn&vkcap::LoadingTexture){log("vulkan-ui-draw",gpu.renderMods[i]+"：加载图片已换绑");}
   vulkanReportedUi[i]=ui;
   if(draws!=recent.draws){recent={draws,now};}
   if(recent.lastAt&&now-recent.lastAt<=1000){active.push_back(gpu.renderMods[i]);}
  }
 }
 void vulkanFirstSkinTimes(){
  auto& gpu=vkcap::tracker();
  if(!gpu.allSkins||!gpu.routesReady.load(std::memory_order_acquire))return;
  std::shared_lock<std::shared_mutex> lock(gpu.registryMutex);syncVulkanStatus(gpu);
  using Phase=vkcap::SkinPhase;
  for(size_t i=0;i<gpu.skinMods.size();i++){
   if(vulkanFirstSkinSaid[i])continue;
   const auto& times=gpu.skinTimes[i];
   auto at=[&](Phase p){return times[unsigned(p)].load(std::memory_order_relaxed);};
   const auto start=at(Phase::Index),first=at(Phase::FirstDraw);
   if(!start)continue;
   if(!first){
    const auto now=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if(vulkanWaitingSkinSaid[i]||uint64_t(now)-start<1000000)continue;
    vulkanWaitingSkinSaid[i]=true;
   }
   auto elapsed=[&](Phase p){
    const auto value=at(p);
    return value?std::to_string(int64_t(value)-int64_t(start))+" µs":std::string("未观测");
   };
   log("vulkan-skin-first",gpu.skinMods[i]+"，部件 "+std::to_string(i)+"，首次索引命中 0 µs；贴图就绪 "+
       elapsed(Phase::Textures)+"；蒙皮关联 "+elapsed(Phase::Association)+"；蒙皮输出可用于绘制 "+
       elapsed(Phase::Pose)+"；首次换绑 "+elapsed(Phase::FirstDraw)+"；跨 CB 首次录制 "+elapsed(Phase::Recorded)+
       "；首次换绑前提交回退 "+std::to_string(gpu.partMisses[i].beforeFirst.load(std::memory_order_relaxed)));
   vulkanFirstSkinSaid[i]=first!=0;
  }
 }
 std::string vulkanModelStatus(std::vector<std::string>& active,uint64_t now){
  auto& capture=vkcap::tracker();
  {
   std::shared_lock<std::shared_mutex> lock(capture.registryMutex);syncVulkanStatus(capture);
   if(capture.skinBackendReady())for(size_t i=0;i<capture.skinMods.size();i++){
   auto& activity=vulkanActivity[i];const auto count=capture.profileDraws[i].load(std::memory_order_relaxed);
   if(!capture.skinActive(unsigned(i))){activity={count,0};continue;}
   if(count!=activity.draws)activity={count,now};
   if(activity.lastAt&&now-activity.lastAt<=1000){
    const auto& name=capture.skinMods[i];if(std::find(active.begin(),active.end(),name)==active.end())active.push_back(name);
   }
  }
  }
  for(const auto& m:models)if(std::find(ctl.selected.begin(),ctl.selected.end(),m.name)!=ctl.selected.end()){
   if(!modelSwitchOn(m))continue;
   if(capture.hasSkin(m.name)){
    if(!capture.enabled)return "Vulkan 入口不可用，见运行日志";
    if(capture.textureUpload.load(std::memory_order_relaxed)<0)return "Vulkan 资源准备失败，见运行日志";
    return capture.skinBackendReady()?"等待 Vulkan 匹配模型绘制":"等待 Vulkan 绘制与资源上传";
   }
   if(capture.skinnedModel&&capture.paimonTextureMod==m.name)return "等待 Vulkan 匹配模型绘制";
   return m.name+"：尚未登记 Vulkan 绘制规则，见启动日志";
  }
  return {};
 }
 // A selected model left out only because its own switch (replaceWhen) is off.
 bool modelSwitchOn(const ModelInfo& model)const{
  if(model.replaceWhen.vars.empty())return true;
  const auto selected=ctl.variables.find(model.name);
  Assignment values=selected==ctl.variables.end()?Assignment{}:selected->second;
  vkcap::tracker().effectiveSkinVariables(model.name,values);
  return drawn(model.replaceWhen,pick(model.variants,values));
 }
 bool switchedOff(){for(const auto& n:ctl.selected)for(const auto& m:models)if(m.name==n&&!modelSwitchOn(m))return true;return false;}
 Ptr avatarRoot(Ptr renderer){Owned tmp;Ptr root=0;
  try{Ptr ba=bonesGet(renderer);pin(tmp,ba);auto bones=pointers(ba,512);Ptr t=bones.empty()?0:bones[0];
   for(unsigned i=0;i<24&&alive(t);i++){auto n=meshName(name(t));if(n.compare(0,7,"avatar_")==0){root=t;break;}if(n.compare(0,11,"npc_avatar_")==0)root=t;t=e.get(abi::getParent,t);}
  }catch(...){freeOwned(tmp);throw;}freeOwned(tmp);return root;}
 // The avatar of the character controlled in the world, from its renderers ("" while it has none).
 std::string controlledAvatar(){try{for(Ptr r:worldRenderers())if(alive(r)){auto a=avatarIdentity(r);if(!a.empty())return a;}}catch(const std::exception&){}return {};}
 static std::string playablePrefab(const std::string& key){
  return key.compare(0,7,"avatar_")==0?key.substr(0,key.find("_manekin")):std::string{};
 }
 std::string avatarIdentity(Ptr renderer){Ptr root=avatarRoot(renderer);return root?playablePrefab(meshName(name(root))):std::string{};}
 std::string rendererName(Ptr r){auto key=std::make_pair(r,load<Ptr>(r+0x10));if(auto* hit=rendererNames.find(key))return *hit;return rendererNames.put(key,name(r));}
 // Models imported without a bone library: the first renderer whose skeleton chain carries the model's
 // character name and whose renderer name is the part's group defines the part's target (world character first).
 // A model imported for a chosen character ID (model.json "character" holds that character's model name) learns the same way
 // while the character is not on the field (party, detail page), but only from playable-character skeletons
 // (Avatar_...), and keeps its ID.
 // ---------------------------------------------------------------- outfits (0.7.94)
 // A skin is its own prefab, mesh and bone list: a mod's bone indices only mean something on the outfit it was made
 // for. An outfit is named by its prefab as avatarIdentity() reads it ("avatar_lady_pole_shenhe"); a skin's prefab is
 // the original's with "costume<name>" appended (the game's skin table, outfits.json), so it is told apart by name alone.
 static bool costumeOutfit(const std::string& o){return o.find("costume")!=std::string::npos;}
 static std::string outfitBase(const std::string& o){auto i=o.find("costume");return i==std::string::npos?o:o.substr(0,i);}
 static bool outfitName(const std::string& o){return o.size()<=128&&o.compare(0,7,"avatar_")==0&&o.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_")==std::string::npos;}
 // The library folder of an outfit: the original look (or an outfit not known) keeps skeletons/<id>, a skin its own
 // skeletons/<id>/<prefab>. A capture never writes into another outfit's folder.
 static std::string libraryDirOf(unsigned id,const std::string& outfit){return std::to_string(id)+(costumeOutfit(outfit)&&outfitName(outfit)?"/"+outfit:"");}
 static std::string libKey(unsigned id,const std::string& outfit){return std::to_string(id)+"|"+outfit;}
 // The avatar a skeleton record was taken from, in avatarIdentity() form: "root" is the transform chain from the scene
 // down to the first bone, so like avatarIdentity() the nearest "Avatar_" node above the bone is the one that counts.
 static std::string chainAvatar(const std::string& root){size_t end=root.size();
  while(end>0){auto slash=root.rfind('/',end-1);size_t start=slash==std::string::npos?0:slash+1;auto n=meshName(root.substr(start,end-start));
   if(n.compare(0,7,"avatar_")==0){return n.substr(0,n.find("_manekin"));}if(slash==std::string::npos){break;}end=slash;}
  return "";}
 const LibraryFile* libraryFile(const std::string& file){std::error_code ec;
  if(!std::filesystem::exists(file,ec)){libraryRead.erase(file);return nullptr;}auto stamp=stampOf(file);auto it=libraryRead.find(file);
  if(it==libraryRead.end()||it->second.stamp!=stamp){LibraryFile f;f.stamp=stamp;try{f.records=readSkeleton(file,&f.root);}catch(const std::exception& ex){log("bone-library-read-error",file+"："+ex.what());}
   it=libraryRead.insert_or_assign(file,std::move(f)).first;}
  return it->second.records.empty()?nullptr:&it->second;}
 // The avatar a character's own library folder was recorded from (a model made before outfits was converted from it):
 // proves a hidden party member's renderer belongs to the model's character before any set of it is built.
 std::string libraryAvatar(unsigned id){auto* f=libraryFile(boneRoot+"/"+std::to_string(id)+"/skeleton.json");return f?chainAvatar(f->root):"";}
 // The outfit a model is for: model.json's; for a model made before outfits, the one its library was recorded from.
 std::string modelOutfit(const ModelInfo& m){if(m.id==1){return {};}if(!m.outfit.empty())return m.outfit;return m.id?libraryAvatar(m.id):"";}
 Recent<std::pair<Ptr,Ptr>,std::string> avatarIds{512};
 // Keep the actual root in the scene cache. NPC aliases are for LOD only:
 // a story actor must never supply the playable character's bone library.
 std::string scenePrefabOf(Ptr r){
  auto key=std::make_pair(r,load<Ptr>(r+0x10));
  if(auto* hit=avatarIds.find(key))return *hit;
  std::string prefab;
  try{if(auto root=avatarRoot(r))prefab=meshName(name(root));}
  catch(const std::exception&){return {};}
  return avatarIds.put(key,std::move(prefab));
 }
 // The outfit the controlled character shows in the world ("" before its renderers are there).
 std::string worldOutfit(){try{for(Ptr r:worldRenderers())if(alive(r)){auto a=playablePrefab(scenePrefabOf(r));if(!a.empty())return a;}}catch(const std::exception&){}return "";}
 // ---------------------------------------------------------------- bone library
 // A phone may keep the world model at LOD1 indefinitely. Look for an ACTIVE full-model instance of that same
 // avatar (e.g. its detail/party preview), rather than exporting the LOD palette or waiting on the world forever.
 // A complete replacement group must come from ONE avatar root. Never join parts of different pooled instances,
 // infer a full mesh from its bone count, or change the game's LOD setting. No loaded-asset/prefab search is used.
 std::vector<Ptr> boneRenderers(uint64_t now){
  auto world=worldRenderers();exportWait.clear();exportLodWait=false;std::string low;
  for(Ptr r:world)if(alive(r)){Ptr m=meshGet(r);if(alive(m)){auto fp=fingerprint(m,true);if(lowerLod(fp.mesh)&&low.empty())low=rendererName(r)+" / "+fp.mesh;}}
  if(low.empty())return world;
  exportLodWait=true;exportWait="大世界的 "+low+" 是低精度网格；尚未找到同角色的完整模型。请先在大世界切到该角色，再打开该角色详情或队伍预览并停留；完整模型出现后会自动采集。原骨骼库保留";
  if(boneFullSearchEntity!=ch.entity){boneFullSearchEntity=ch.entity;boneFullSearchAt=0;boneCandidate.clear();}
  if(now<boneFullSearchAt){return {};}boneFullSearchAt=now+2000;
  Owned roots;std::vector<Ptr> result;
  try{
   std::string identity;std::vector<std::pair<std::string,std::string>> required;std::set<std::string> names;
   for(Ptr r:world){if(!alive(r)){boneCandidate.clear();return {};}Ptr m=meshGet(r);if(!alive(m)){boneCandidate.clear();return {};}
    auto avatar=avatarIdentity(r);if(avatar.empty()||(!identity.empty()&&identity!=avatar)){boneCandidate.clear();return {};}identity=avatar;
    auto key=std::make_pair(normalize(rendererName(r)),meshName(fingerprint(m,true).mesh));
    if(std::find(required.begin(),required.end(),key)!=required.end()){boneCandidate.clear();return {};}required.push_back(key);names.insert(key.first);}
   if(required.empty())return {};
   Ptr found=e.call<Ptr>(abi::findObjectsOfType,rendererType(world.front()),Ptr(0));if(!found){boneCandidate.clear();return {};}pin(roots,found);
   std::map<Ptr,std::vector<std::vector<Ptr>>> groups;
   for(Ptr r:pointers(found,8192)){if(!alive(r))continue;auto rn=normalize(rendererName(r));if(!names.count(rn))continue;Ptr m=meshGet(r);if(!alive(m))continue;auto fp=fingerprint(m,true);if(lowerLod(fp.mesh))continue;
    auto key=std::make_pair(rn,meshName(fp.mesh));auto at=std::find(required.begin(),required.end(),key);if(at==required.end())continue;
    Ptr root=avatarRoot(r);if(!root)continue;auto n=meshName(name(root));if(n.substr(0,n.find("_manekin"))!=identity)continue;
    auto& group=groups[root];if(group.empty())group.resize(required.size());group[size_t(at-required.begin())].push_back(r);}
   for(auto& kv:groups){bool complete=true;std::vector<Ptr> candidate;for(auto& part:kv.second){if(part.size()!=1){complete=false;break;}candidate.push_back(part[0]);}
    if(complete){if(!result.empty()){result.clear();exportWait+="；发现多组完整实例，暂不选取";break;}result=std::move(candidate);}}
   freeOwned(roots);
  }catch(...){freeOwned(roots);boneCandidate.clear();throw;}
  if(result.empty()){boneCandidate.clear();return {};}
  std::string source=std::to_string(ch.config)+"：改用同 avatar 的完整模型实例，代替 "+low;
  for(Ptr r:result){auto fp=fingerprint(meshGet(r),true);source+="；"+rendererName(r)+" / "+fp.mesh+"（"+std::to_string(fp.vertices)+" 顶点，"+std::to_string(fp.bones)+" 骨骼）";}
  if(boneSource!=source){boneSource=source;log("bone-library-source",source);}exportLodWait=false;exportWait.clear();return result;
 }
 // One complete capture of the world character. Every listed renderer must be usable; a partial capture is retried.
 // Two identical healthy captures are required before writing. Completion is acknowledged from the worker only.
 // The outfit it shows names the library folder (libraryDirOf): wearing a skin never writes the original's library.
 std::string boneOutfit;
 bool exportBones(uint64_t now,bool libraryDir){
  boneOutfit=worldOutfit();
  auto renderers=boneRenderers(now);if(exportLodWait){library.erase(libKey(ch.config,boneOutfit));return false;}
  return captureBones(now,renderers,libraryDir,boneOutfit,nullptr);}
 // Each preview has independent stability state; it can belong to a different character than the world model.
 struct PreviewCapture {std::string stamp,bad,wait;uint64_t at=0,badAt=0,waitAt=0;};std::map<std::string,PreviewCapture> previewCaptures;std::set<std::string> previewPending;
 bool captureBones(uint64_t now,const std::vector<Ptr>& renderers,bool libraryDir,const std::string& outfit,PreviewCapture* pv,unsigned captureId=0){
  unsigned id=captureId?captureId:ch.config;
  std::vector<SkeletonRenderer> records;std::set<std::string> used;std::string chain;Owned roots;unsigned seenCount=0,loading=0,mismatch=0,unnamed=0,badNames=0;std::string example,badList=std::to_string(id)+":";
  try{for(Ptr r:renderers){seenCount++;if(!alive(r)){loading++;continue;}Ptr mesh=meshGet(r);if(!alive(mesh)){loading++;continue;}Ptr ba=bonesGet(r);if(!ba){loading++;continue;}pin(roots,ba);auto bones=pointers(ba,512);
    Ptr binds=e.get(abi::getBindposes,mesh);if(!binds||bones.empty()){loading++;continue;}pin(roots,binds);
    auto rn=name(r);if(length(binds,512)!=bones.size()){mismatch++;badList+=rn+" ";if(example.empty())example=rn+" 骨骼 "+std::to_string(bones.size())+" 根，绑定矩阵 "+std::to_string(length(binds,512))+" 个";continue;}
    std::string n;for(char c:rn)if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='-')n+=c;if(n.empty()){unnamed++;badList+="（无名称） ";continue;}if(n.size()>60)n.resize(60);auto base=n;for(unsigned duplicate=1;!used.insert(n).second;duplicate++)n=base+"_"+std::to_string(duplicate);
    SkeletonRenderer rec;rec.name=n;bool bad=false;
    for(size_t i=0;i<bones.size()&&!bad;i++){if(!alive(bones[i])){bad=true;break;}auto bn=name(bones[i]);if(bn.empty()||bn.size()>256||bn.find_first_of("\t\r\n")!=bn.npos){bad=true;break;}rec.bones.push_back(bn);Ptr parent=e.get(abi::getParent,bones[i]);auto at=std::find(bones.begin(),bones.end(),parent);rec.parents.push_back(at==bones.end()?-1:int(at-bones.begin()));}
    if(bad){badNames++;badList+=rn+" ";if(example.empty())example=rn+"：有骨骼缺失、无名称、名称过长或含制表符/换行";continue;}
    // Transform chain from the skeleton up to the scene root: carries the character's internal name for the import guess.
    if(chain.empty()){std::vector<std::string> up;Ptr t=bones[0];for(int i=0;i<24&&t&&alive(t);i++){auto tn=name(t);for(auto& c:tn)if(c=='/'||c=='\n'||c=='\r')c='_';up.push_back(tn);t=e.get(abi::getParent,t);}std::reverse(up.begin(),up.end());for(auto& x:up)chain+=(chain.empty()?"":"/")+x;}
    rec.target=fingerprint(mesh,true);rec.target.renderer=rn;rec.bindposes=arrayBytes(binds,64,512);records.push_back(std::move(rec));}}
  catch(...){freeOwned(roots);throw;}
  freeOwned(roots);
  if(records.empty()||records.size()!=seenCount){
   // A renderer that stays structurally unusable (nothing loading, yet its bone and bindpose counts differ, or it or a
   // bone has no usable name) while all the others are complete would hold the library back for ever and keep this full
   // capture running every 500 ms. After 30 s of exactly the same result, the complete renderers are recorded without
   // it (the two-capture check below still applies) and the log names what was left out.
   bool structural=!records.empty()&&loading==0&&(mismatch||unnamed||badNames);
   if(!pv){if(structural&&badList==boneBadList){boneBadStreak++;}else{boneBadList=structural?badList:std::string();boneBadStreak=structural?1:0;}}
   exportWait="骨骼不完整：渲染器 "+std::to_string(seenCount)+" 个，加载中 "+std::to_string(loading)+"，骨骼数与绑定矩阵数不符 "+std::to_string(mismatch)+"，无名称 "+std::to_string(unnamed)+"，骨骼名不可用 "+std::to_string(badNames)+(example.empty()?"":"（例如 "+example+"）");
   if(pv){
    if(pv->wait!=exportWait||now>=pv->waitAt+30000){pv->wait=exportWait;pv->waitAt=now;log("bone-library-preview-wait",std::to_string(id)+"："+exportWait);}
    if(!structural){pv->bad.clear();return false;}
    if(pv->bad!=badList){pv->bad=badList;pv->badAt=now;return false;}
    if(now<pv->badAt+30000)return false;
   }

   if(!pv&&!(structural&&boneBadStreak>=60)){boneCandidate.clear();library.erase(libKey(id,outfit));if(!mismatch&&!unnamed&&!badNames){return false;}throw std::runtime_error(exportWait);}
   if(!pv&&boneBadStreak==60)log("bone-library-partial",std::to_string(id)+"：只记录完整的渲染器，排除 "+badList.substr(badList.find(':')+1)+"（30 秒内无变化："+exportWait+"）");}
  try{validateSkeleton(id,records);}catch(...){if(pv){return false;}boneCandidate.clear();library.erase(libKey(id,outfit));throw;}
  // The skeleton itself names the outfit (the same walk as avatarIdentity()): a capture of another outfit than asked for
  // (the character changed clothes between the two reads) is not written.
  {auto named=chainAvatar(chain);if(!outfit.empty()&&!named.empty()&&named!=outfit){if(!pv){boneCandidate.clear();library.erase(libKey(id,outfit));exportWait="采集期间外观发生变化";}return false;}}
  auto stamp=skeletonStamp(chain,records);
  if(pv){if(pv->stamp!=stamp){pv->stamp=stamp;pv->at=now;return false;}if(now<pv->at+500)return false;}else{
  if(boneCandidateEntity!=ch.entity||boneCandidateId!=id||boneCandidate!=stamp){boneCandidateEntity=ch.entity;boneCandidateId=id;boneCandidate=stamp;boneCandidateAt=now;library.erase(libKey(id,outfit));exportWait="等待第二次完整且一致的骨骼采集";return false;}
  if(now<boneCandidateAt+500){exportWait="等待第二次完整且一致的骨骼采集";return false;}}
  // Only the engine reads happen here; the JSON is built on the worker, and a library record that has not changed since
  // the last session is left as it is (the skeleton library is checked every session, rewritten only after a game update).
  auto dir=libraryDir?libraryDirOf(id,outfit):std::to_string(id)+"-"+std::to_string(now);auto root=boneRoot;auto request=ctl.exportBones;
  auto refresh=libraryDir&&boneRefreshPending()&&id==ctl.refreshBonesCharacter?ctl.refreshBones:0;auto ack=shared+"/bone-refresh-result.json";bool preview=pv!=nullptr;
  if(preview)previewPending.insert(libKey(id,outfit));else if(libraryDir)libraryPending.insert(id);else manualPending=true;
  worker.post([this,root,dir,libraryDir,id,chain,records,request,refresh,ack,outfit,preview]{BoneResult result{id,libraryDir,request,{},refresh,outfit,preview};
   try{auto json=skeletonJson(id,chain,records);json.insert(1,"\"build\":"+quote(abi::buildId)+",");auto file=root+"/"+dir+"/skeleton.json";
    // The character's own folder holding another outfit: a skin recorded there before 0.7.94 moves to its own folder
    // first (never overwritten); a capture that names no outfit leaves a library of a known outfit alone.
    if(libraryDir&&!costumeOutfit(outfit)&&exists(file)){std::string had;try{std::string r;readSkeleton(file,&r);had=chainAvatar(r);}catch(const std::exception&){}
     if(!had.empty()&&had!=outfit){require(!outfit.empty(),"采集结果没有外观信息，保留原先由 "+had+" 采集的骨骼库");
      if(costumeOutfit(had)){auto own=libraryDirOf(id,had);if(!exists(root+"/"+own+"/skeleton.json")){writeSkeleton(root,own,true,text(file));log("bone-library-moved",root+"/"+std::to_string(id)+" 中是皮肤 "+had+" 的骨骼，已移到 "+root+"/"+own);}}}}
    bool unchanged=libraryDir&&exists(file)&&text(file)==json;
    if(!unchanged)writeSkeleton(root,dir,libraryDir,json);
    require(text(file)==json,"骨骼记录校验失败");log(unchanged?"bone-library-unchanged":libraryDir?"bone-library":"bones-exported",root+"/"+dir+(libraryDir&&!outfit.empty()?"（外观 "+outfit+(preview?"，来源 预览":"")+"）":""));
    if(refresh){auto body="{\"request\":"+std::to_string(refresh)+",\"character\":"+std::to_string(id)+"}";writeAtomic(ack,body);require(text(ack)==body,"骨骼重采确认文件校验失败");}
   }catch(const std::exception& ex){result.error=ex.what();}
   std::lock_guard<std::mutex> lock(sm);boneResults.push_back(std::move(result));});return true;}

 // Every outfit of a character is captured again when next seen (a bone refresh request).
 void forgetLibrary(unsigned id){auto k=std::to_string(id)+"|";for(auto it=library.begin();it!=library.end();){if(it->compare(0,k.size(),k)==0)it=library.erase(it);else ++it;}
  for(auto it=previewCaptures.begin();it!=previewCaptures.end();)it=previewCaptures.erase(it);}
 // Archive/party previews: resolve the preview avatar to its own character ID; capture only missing built-ins or an explicit refresh.
 uint64_t previewScanAt=0;
 void previewTick(uint64_t now){
  if(now<previewScanAt){return;}previewScanAt=now+2000;
  try{capturePreviews(now);}catch(const std::exception& ex){log("bone-library-preview-error",ex.what());}
 }
 std::map<Ptr,std::pair<Ptr,std::string>> storyRoots;
 void capturePreviews(uint64_t now){
  storyRoots.clear();
  auto world=worldOutfit();
  if(world.empty()&&!bonePolicy&&!boneRefreshPending()){return;}
  const auto& pool=sceneRenderers(now);
  std::map<Ptr,std::vector<Ptr>> byRoot;std::map<Ptr,std::string> rootOutfit;std::map<Ptr,unsigned> ids;std::set<Ptr> once;
  for(Ptr r:pool){if(!once.insert(r).second||!alive(r))continue;
   auto prefab=scenePrefabOf(r);
   if(prefab.compare(0,11,"npc_avatar_")==0){
    storyRoots.emplace(r,std::make_pair(load<Ptr>(r+0x10),std::move(prefab)));continue;
   }
   auto a=playablePrefab(prefab);if(a.empty()||a==world)continue;
   unsigned id=previewId(a);
   if(!id){if(world.empty()||!outfitName(a)||outfitBase(a)!=outfitBase(world))continue;id=ch.config;}
   bool forced=boneRefreshPending()&&id==ctl.refreshBonesCharacter;
   if(!forced&&builtinBones(a))continue;
   auto key=libKey(id,a);if(library.count(key)||previewPending.count(key))continue;
   Ptr root=avatarRoot(r);if(!root)continue;byRoot[root].push_back(r);rootOutfit[root]=a;ids[root]=id;}
  std::map<std::string,int> instances;for(auto& kv:rootOutfit)instances[kv.second]++;
  for(auto& kv:byRoot){const auto& a=rootOutfit[kv.first];if(instances[a]!=1)continue;
   bool full=true;for(Ptr r:kv.second){Ptr m=meshGet(r);if(!alive(m)||lowerLod(fingerprint(m,true).mesh)){full=false;break;}}if(!full)continue;
   try{captureBones(now,kv.second,true,a,&previewCaptures[a],ids[kv.first]);}catch(const std::exception& ex){log("bone-library-preview-error",a+"："+ex.what());}}}

 // ---------------------------------------------------------------- LOD pin (0.7.103)
 // A level is an index into a per-renderer mesh group. Avatar Awake can
 // shift that group before the loader is paused, making slot zero a lower LOD.
 // Keep the game's own meshes, never build a substitute from an unrelated renderer.
 struct LodSource {
  Ptr group=0,groupNative=0,full=0,fullNative=0,low=0,lowNative=0;
  int count=0;
  Owned roots;
 };
 std::map<Ptr,LodSource> lodSources;
 struct LodRepair {
  Ptr group=0,groupNative=0,rendererNative=0,fullNative=0,backup=0;
  int previousLevel=0;
  std::vector<Ptr> originals;
  Owned roots;
 };
 struct LodPin {
  uint32_t handle=0;Ptr native=0;int held=-1;std::string where;
  unsigned earlyId=0;std::string earlyPrefab;
  std::map<Ptr,Ptr> renderers;
  std::map<Ptr,LodRepair> repairs;
  std::map<Ptr,Ptr> verified;
  uint64_t retry=0;
  unsigned attempts=0;
 };
 std::map<Ptr,LodPin> lodPins;
 std::map<Ptr,std::pair<Ptr,uint64_t>> lodSearched;
 std::set<Ptr> lodNoneSaid;
 int lodApi=-1;uint64_t lodPinAt=0;
 bool lodApiReady(){if(lodApi>=0)return lodApi==1;
  // A wrapper that is a single B (0x14000000 | imm26) into the engine; the fake engine of the host tests has no code.
  std::string bad;if(!e.resolver)for(abi::Offset o:{abi::componentByName,abi::lodPause,abi::lodResume,abi::lodSelfPaused,abi::lodCurrent}){uint32_t w=load<uint32_t>(e.base+abi::at(o));if((w&0xfc000000u)!=0x14000000u)bad+=(bad.empty()?"":"、")+hex(abi::at(o))+"="+hex(w);}
  lodApi=bad.empty()?1:0;log(lodApi?"lod-pin-ready":"lod-pin-unavailable",lodApi?"LOD 固定接口可用（GetComponent(string)、Pause/ResumeLodLoader）":"LOD 固定接口的入口不是预期的跳转指令（"+bad+"），不固定 LOD");return lodApi==1;}
 // Loaders near one renderer: its own GameObject first, then the avatar root and its parent.
 std::vector<std::pair<Ptr,std::string>> lodLoadersOf(Ptr r){std::vector<std::pair<Ptr,std::string>> out;Owned tmp;Ptr lodName=managedName("MiHoYoLodLoader");pin(tmp,lodName);
  auto look=[&](Ptr component,const std::string& where){if(!alive(component))return;Ptr go=e.get(abi::gameObject,component);if(!alive(go))return;
   Ptr l=e.call<Ptr>(abi::componentByName,go,lodName,Ptr(0));if(alive(l)&&std::none_of(out.begin(),out.end(),[&](auto& x){return x.first==l;}))out.push_back({l,where});};
  try{
   look(r,rendererName(r));
   if(out.empty())if(Ptr root=avatarRoot(r)){
    auto label=name(root);look(root,label);
    // A story root can be parented to a container shared by several actors.
    if(out.empty()&&meshName(label).compare(0,11,"npc_avatar_")!=0){
     Ptr up=e.get(abi::getParent,root);look(up,up?name(up):"");
    }
   }
  }
  catch(...){freeOwned(tmp);throw;}freeOwned(tmp);return out;}
 int lodHeldLevel(Ptr loader){if(!(e.call<uint32_t>(abi::lodSelfPaused,loader,Ptr(0))&1))return -1;
  // The native component stores the requested level separately from the level currently displayed.
  unsigned held=load<uint8_t>(load<Ptr>(loader+0x10)+0x93);
  return held<=7?int(held):-2;}
 bool lodGroupApi(){
  if(e.resolver)return true;
  for(auto key:{abi::lodAt,abi::lodSet,abi::lodApply,abi::lodImmediate}){
   auto rva=abi::at(key);
   if(!abi::found(rva)||(load<uint32_t>(e.base+rva)&0xfc000000u)!=0x14000000u)return false;
  }
  return true;
 }
 static bool lodSame(Ptr object,Ptr native){return native&&object&&load<Ptr>(object+0x10)==native;}
 Ptr lodAt(Ptr group,int i){return e.call<Ptr>(abi::lodAt,group,int32_t(i),Ptr(0));}
 int lodCount(Ptr group){return e.call<int32_t>(abi::lodCount,group,Ptr(0));}
 void pruneLodSources(bool all=false){
  for(auto it=lodSources.begin();it!=lodSources.end();){
   auto& src=it->second;
   if(all||!lodSame(src.group,src.groupNative)||!lodSame(src.full,src.fullNative)||!lodSame(src.low,src.lowNative)){
    freeOwned(src.roots);it=lodSources.erase(it);
   }else ++it;
  }
 }
 std::string lodPrefab(Ptr component){
  auto key=meshName(name(component));
  if(bonePolicy&&key.compare(0,11,"npc_avatar_")==0){
   auto found=bonePolicy->npcs.find(key);
   if(found!=bonePolicy->npcs.end())return found->second;
  }
  return playablePrefab(key);
 }
 // The helper runs before the world entity is published. Resolve its own
 // prefab through the same outfit policy as previews, never the previous player.
 std::string lodAvatarName(Ptr component,Ptr& root){
  auto own=lodPrefab(component);
  if(outfitName(own)&&previewId(own)){root=component;return own;}
  auto t=e.get(abi::uiComponentTransform,component);
  for(unsigned i=0;i<12&&alive(t);i++,t=e.get(abi::getParent,t)){
   auto key=lodPrefab(t);if(outfitName(key)&&previewId(key)){root=t;return key;}
  }
  return {};
 }
 // Resolve the registry against the bundled full-detail IB table once per
 // publication. Never call game APIs while holding the Vulkan registry lock.
 uint64_t textureLodVersion=0;
 std::weak_ptr<const pcdb::DeviceMap> textureLodMap;
 std::map<std::string,std::set<std::string>> textureLodOutfits;
 void refreshTextureLodTargets(){
  auto& capture=vkcap::tracker();
  std::shared_lock<std::shared_mutex> lock(capture.registryMutex);
  if(textureLodVersion==capture.registryVersion&&textureLodMap.lock()==bundledMap)return;
  textureLodOutfits.clear();
  for(const auto& [mod,segments]:capture.textureLodSegments){
   for(const auto& segment:segments){
    const auto* mesh=bundledMap->find(segment.ib);
    if(!mesh||mesh->avatar.rfind("avatar_",0)!=0||lowerLod(mesh->mesh))continue;
    for(const auto& [first,count]:mesh->subs){
     if(count&&first==segment.first&&(!segment.count||segment.count==count)){
      textureLodOutfits[mod].insert(mesh->avatar);break;
     }
    }
   }
  }
  textureLodVersion=capture.registryVersion;textureLodMap=bundledMap;
 }
 bool lodTarget(unsigned id,const std::string* prefab=nullptr){
  auto& capture=vkcap::tracker();
  if(!ctl.enabled||!id||!capture.enabled||!capture.routesReady.load(std::memory_order_acquire))return false;
  std::string world;
  auto matches=[&](const std::string& want,bool allowUnknown=false){
   if(want.empty())return true;
   if(!prefab){world=worldOutfit();prefab=&world;}
   return *prefab==want||(allowUnknown&&prefab->empty());
  };
  const bool inWorld=!prefab;
  if(capture.allSkins)for(const auto& m:models){
   if(std::find(ctl.selected.begin(),ctl.selected.end(),m.name)==ctl.selected.end())continue;
   bool match=false;
   if(m.id==id){
    // Only the normal world tick may consult legacy skeleton files.
    match=matches(inWorld?modelOutfit(m):m.outfit,inWorld);
   }
   for(const auto& target:m.lodTargets){
    if(target.first==id&&matches(target.second)){match=true;break;}
   }
   if(match&&capture.hasSkin(m.name)&&modelSwitchOn(m))return true;
  }
  if(capture.renderTextures&&bundledMap){
   refreshTextureLodTargets();
   for(const auto& mod:ctl.selected){
    auto target=textureLodOutfits.find(mod);
    if(target==textureLodOutfits.end())continue;
    for(const auto& outfit:target->second){
     if(previewId(outfit)==id&&matches(outfit))return true;
    }
   }
  }
  return false;
 }
 // Awake can precede publication of the controlled entity. Own the loader
 // independently of the current world renderer list until the MOD is disabled.
 bool holdLod(Ptr loader,const std::string& where,Ptr renderer=0,unsigned id=0){
  if(!alive(loader))return false;
  auto it=lodPins.find(loader);
  if(it!=lodPins.end()&&!lodSame(loader,it->second.native))return false;
  if(it!=lodPins.end()&&id){
   const int held=lodHeldLevel(loader);
   if(held==-2)return false;
   if(held!=0){
    it->second.held=held;
    e.call<void>(abi::lodPause,loader,int32_t(0),Ptr(0));
   }
  }
  if(it==lodPins.end()){
   if(id&&lodPins.size()>=32)return false;
   const int held=lodHeldLevel(loader);
   if(held==-2)return false;
   LodPin pin;pin.held=held;pin.native=load<Ptr>(loader+0x10);pin.where=where;
   pin.handle=e.call<uint32_t>(abi::pin,loader,2,Ptr(0));require(pin.handle!=0,"无法固定加载器引用");
   const auto handle=pin.handle;
   try{it=lodPins.emplace(loader,std::move(pin)).first;}
   catch(...){e.call<void>(abi::unpin,handle);throw;}
   try{if(held!=0)e.call<void>(abi::lodPause,loader,int32_t(0),Ptr(0));}
   catch(...){lodPins.erase(it);e.call<void>(abi::unpin,handle);throw;}
   log(id?"lod-early":"lod-pin",where+"：请求 LOD0，原固定等级 "+std::to_string(held));
  }
  auto& pin=it->second;
  if(renderer)pin.renderers.insert_or_assign(renderer,load<Ptr>(renderer+0x10));
  if(id){
   pin.earlyId=id;pin.earlyPrefab=where;pin.retry=0;pin.attempts=0;
   pin.verified.clear();
   lodPinAt=0;
  }
  return true;
 }
 void earlyLod(Ptr root,unsigned id,const std::string& avatar){
  if(!alive(root))return;
  auto go=e.get(abi::gameObject,root);if(!alive(go))return;
  Owned tmp;
  try{
   auto type=managedName("MiHoYoLodLoader");pin(tmp,type);
   auto loader=e.call<Ptr>(abi::componentByName,go,type,Ptr(0));
   if(!holdLod(loader,avatar,0,id)){
    log("lod-early-wait",avatar+"：加载器尚未就绪，等待世界渲染器");
   }else if(lodGroupApi()&&lodHeldLevel(loader)==0){
    // A pooled preview loader may still display its previous level while
    // already requesting level zero. Do not wait for the next world tick.
    const auto current=e.call<int32_t>(abi::lodCurrent,loader,Ptr(0));
    if(current>0&&current<=7)e.call<bool>(abi::lodImmediate,loader,false,Ptr(0));
   }
  }catch(...){freeOwned(tmp);throw;}
  freeOwned(tmp);
 }
 struct DeferredLodGroup {
  Ptr group=0,native=0;
  std::vector<Ptr> levels;
 };
 struct DeferredLod {
  unsigned id=0;
  int shift=0;
  std::string avatar;
  std::vector<DeferredLodGroup> groups;
  Owned roots;
 };
 std::map<Ptr,DeferredLod> deferredLods;
 bool lodTableUnchanged(const DeferredLodGroup& g){
  if(!lodSame(g.group,g.native)||lodCount(g.group)!=int(g.levels.size()))return false;
  for(size_t i=0;i<g.levels.size();i++){
   auto mesh=lodAt(g.group,int(i));
   if((alive(mesh)?load<Ptr>(mesh+0x10):0)!=g.levels[i])return false;
  }
  return true;
 }
 bool deferAvatarLod(Ptr helper,int shift,Ptr array,unsigned count){
  if(!ctl.enabled||!bonePolicy||!lodApiReady()||(!e.resolver&&!abi::found(abi::at(abi::lodShiftGroup))))return false;
  Ptr root=0;auto avatar=lodAvatarName(helper,root);
  if(avatar.empty()){
   for(unsigned i=0;i<count;i++){
    auto group=load<Ptr>(array+0x20+i*sizeof(Ptr));if(!alive(group))continue;
    auto key=lodAvatarName(group,root);if(key.empty())continue;
    if(!avatar.empty()&&key!=avatar)return false;
    avatar=key;
   }
  }
  const unsigned id=avatar.empty()?0:previewId(avatar);
  if(!lodTarget(id,&avatar)){
   log("lod-allow",name(helper)+" prefab="+avatar+" id="+std::to_string(id)+"：未匹配已启用的模型或贴图规则，保留游戏降级");return false;
  }
  try{earlyLod(root,id,avatar);}
  catch(const std::exception& ex){log("lod-early-wait",avatar+"："+ex.what());}
  if(!shift||!count)return false;
  // Awake has one return value for the entire list. Defer only if the whole
  // operation can be replayed on the exact groups, including unrenamed parts.
  // The helper can be destroyed immediately after Awake. Key by the pinned first group.
  const auto first=load<Ptr>(array+0x20);
  if(auto old=deferredLods.find(first);old!=deferredLods.end()){
   auto& d=old->second;
   if(d.id!=id||d.avatar!=avatar||d.shift!=shift||d.groups.size()!=count)return false;
   for(unsigned i=0;i<count;i++)
    if(load<Ptr>(array+0x20+i*sizeof(Ptr))!=d.groups[i].group||!lodTableUnchanged(d.groups[i]))return false;
   return true;
  }
  if(deferredLods.size()>=32){log("lod-allow",avatar+"：待恢复的角色数量已达上限");return false;}
  DeferredLod pending;pending.id=id;pending.avatar=avatar;pending.shift=shift;
  std::set<Ptr> seen;
  for(unsigned i=0;i<count;i++){
   Ptr group=load<Ptr>(array+0x20+i*sizeof(Ptr));if(!alive(group))return false;
   DeferredLodGroup g;g.group=group;g.native=load<Ptr>(group+0x10);
   if(!seen.insert(g.native).second)return false;
   const int n=lodCount(group);if(n<0||n>32)return false;
   for(int k=0;k<n;k++){
    auto mesh=lodAt(group,k);
    g.levels.push_back(alive(mesh)?load<Ptr>(mesh+0x10):0);
   }
   pending.groups.push_back(std::move(g));
  }
  try{
   for(auto& g:pending.groups)pin(pending.roots,g.group);
   deferredLods.emplace(first,std::move(pending));
  }catch(...){freeOwned(pending.roots);throw;}
  log("lod-prevent",avatar+" id="+std::to_string(id)+"：已拦截加载时降级，偏移 "+std::to_string(shift)+" → 0，网格组 "+std::to_string(count));
  return true;
 }
 void resumeLodGroup(const DeferredLodGroup& g,int shift){
  // The game's per-group routine also handles absent levels and the last
  // usable mesh. Do not reimplement the shift or replay the whole Awake.
  require(e.call<bool>(abi::lodShiftGroup,g.group,int32_t(shift),Ptr(0)),"游戏未应用降级");
  if(g.levels.empty()||!g.levels.front())return;
  const auto top=lodAt(g.group,0);if(!alive(top)||lodSame(top,g.levels.front()))return;
  const auto go=e.get(abi::gameObject,g.group);
  if(!alive(go))return;
  for(auto& [loader,owner]:lodPins){
   if(!lodSame(loader,owner.native)||e.call<int32_t>(abi::lodCurrent,loader,Ptr(0))!=0)continue;
   for(const auto& [r,native]:owner.renderers){
    if(!lodSame(r,native)||e.get(abi::gameObject,r)!=go||!lodSame(meshGet(r),g.levels.front()))continue;
    require(lodApply(loader,g.group,r,load<Ptr>(top+0x10)),"降级后等待渲染器刷新");
    return;
   }
  }
 }
 void releaseDeferredLods(bool all=false){
  for(auto it=deferredLods.begin();it!=deferredLods.end();){
   auto& d=it->second;
   bool live=std::any_of(d.groups.begin(),d.groups.end(),[](const auto& g){return lodSame(g.group,g.native);});
   if(live&&!all&&(!vkcap::tracker().routesReady.load(std::memory_order_acquire)||lodTarget(d.id,&d.avatar))){++it;continue;}
   unsigned restored=0;
   for(const auto& g:d.groups){
    try{
     if(!lodTableUnchanged(g))continue;
     resumeLodGroup(g,d.shift);restored++;
    }catch(const std::exception& ex){log("lod-restore-wait",d.avatar+"："+ex.what());}
   }
   log("lod-resume",d.avatar+"：已交还游戏降级 "+std::to_string(restored)+"/"+std::to_string(d.groups.size())+" 组");
   freeOwned(d.roots);it=deferredLods.erase(it);
  }
 }
 // Preserve the original mesh evidence for late activation and older profiles.
 bool beforeAvatarLodShift(Ptr helper,int shift){
  if(!alive(helper)||shift<0||shift>=32||!lodGroupApi())return false;
  if(!shift)return deferAvatarLod(helper,0,0,0);
  Ptr list=e.get(abi::lodGroups,helper);
  if(!list)return false;
  auto count=load<uint32_t>(list+0x18);auto array=load<Ptr>(list+0x10);
  if(!count||count>128||!array||length(array,512)<count)return false;
  pruneLodSources();
  unsigned saved=0;
  for(unsigned i=0;i<count&&lodSources.size()<128;i++){
   Ptr group=load<Ptr>(array+0x20+i*sizeof(Ptr));
   if(!alive(group))continue;
   int n=lodCount(group);if(n<=shift||n>32)continue;
   LodSource src;src.count=n;src.group=group;src.groupNative=load<Ptr>(group+0x10);
   src.full=lodAt(group,0);src.low=lodAt(group,shift);
   if(!alive(src.full)||!alive(src.low)||src.full==src.low)continue;
   auto high=name(src.full),low=name(src.low);
   if(lowerLod(high)||!lowerLod(low)||meshName(high)!=meshName(low))continue;
   src.fullNative=load<Ptr>(src.full+0x10);src.lowNative=load<Ptr>(src.low+0x10);
   try{
    pin(src.roots,group);pin(src.roots,src.full);pin(src.roots,src.low);
    auto& dest=lodSources[src.groupNative];freeOwned(dest.roots);dest=std::move(src);saved++;
   }catch(...){freeOwned(src.roots);throw;}
  }
  if(saved){
   for(auto& entry:lodPins)entry.second.retry=0;
   log("lod-source","角色降级前记录 "+std::to_string(saved)+" 个网格组，偏移 "+std::to_string(shift));
  }
  return deferAvatarLod(helper,shift,array,count);
 }
 Ptr lodMeshArray(Owned& roots,Ptr type,const std::vector<Ptr>& meshes){
  auto a=e.call<Ptr>(abi::arrayCreate,type,int32_t(meshes.size()),Ptr(0));pin(roots,a);
  require(length(a,32)==meshes.size(),"LOD 数组长度不符");
  for(size_t i=0;i<meshes.size();i++)if(meshes[i])
   e.call<void>(abi::arraySet,a,meshes[i],int32_t(i),Ptr(0));
  require(pointers(a,32)==meshes,"LOD 数组内容不符");
  return a;
 }
 bool lodApply(Ptr loader,Ptr group,Ptr r,Ptr expected,int level=0){
  // ApplyLodMeshToSkinnedMeshRenderer updates the game's own bone binding too.
  e.call<bool>(abi::lodApply,loader,group,r,int32_t(level),Ptr(0));
  return lodSame(meshGet(r),expected);
 }
 void restoreLodGroup(Ptr loader,LodPin& owner,Ptr r,LodRepair& repair){
  try{
   // If an outfit/scene change has replaced any slot, the table belongs to the game again.
   if(lodSame(repair.group,repair.groupNative)&&lodCount(repair.group)==int(repair.originals.size())&&
      lodSame(lodAt(repair.group,0),repair.fullNative)){
    bool ours=true;
    for(size_t i=1;i<repair.originals.size();i++){
     auto slot=lodAt(repair.group,int(i));
     if(slot?!lodSame(slot,repair.originals[i]):repair.originals[i]!=0){ours=false;break;}
    }
    if(repair.backup&&!lodSame(load<Ptr>(repair.backup+0x20),repair.originals.front()))ours=false;
    if(ours){
     if(repair.backup)e.call<void>(abi::lodSet,repair.group,repair.backup,Ptr(0),Ptr(0));
     const Ptr previous=repair.originals[repair.previousLevel];
     if(lodSame(loader,owner.native)&&lodSame(r,repair.rendererNative)&&lodSame(meshGet(r),repair.fullNative)&&
        lodSame(lodAt(repair.group,repair.previousLevel),previous)){
      bool ok=lodApply(loader,repair.group,r,previous,repair.previousLevel);
      log("lod-restore",owner.where+(ok?"：已恢复游戏网格":"：已恢复原始网格组，等待游戏刷新"));
     }
    }
   }
  }catch(const std::exception& ex){log("lod-pin-error",owner.where+"：恢复网格组失败："+ex.what());}
  freeOwned(repair.roots);
 }
 void repairLodRenderer(Ptr loader,LodPin& owner,Ptr r,Ptr mesh,const std::string& low){
  Owned tmp;
  try{
   const auto go=e.get(abi::gameObject,r),label=managedName("MiHoYoLodMeshGroup");pin(tmp,label);
   const auto group=alive(go)?e.call<Ptr>(abi::componentByName,go,label,Ptr(0)):0;
   require(alive(group),"渲染器上没有对应网格组");
   const int n=lodCount(group);require(n>0&&n<=32,"网格组长度不可用");
   auto top=lodAt(group,0);require(alive(top),"网格组首项未加载");
   const auto native=load<Ptr>(group+0x10);
   const auto high=name(top);
   auto existing=owner.repairs.find(r);
   if(existing!=owner.repairs.end()){
    const auto& saved=existing->second;
    require(saved.groupNative==native&&lodSame(top,saved.fullNative)&&lodSame(mesh,saved.originals[saved.previousLevel]),
            "游戏已经更换网格或网格组");
    require(lodApply(loader,group,r,saved.fullNative),"重新应用未切换网格");
    freeOwned(tmp);return;
   }
   LodRepair repair;repair.group=group;repair.groupNative=native;repair.rendererNative=load<Ptr>(r+0x10);
   std::vector<Ptr> levels;
   for(int i=0;i<n;i++){
    Ptr level=lodAt(group,i);
    require(!level||(alive(level)&&load<Ptr>(level)==load<Ptr>(top)),"原始层级资源不可用");
    levels.push_back(level);repair.originals.push_back(level?load<Ptr>(level+0x10):0);
   }
   pin(tmp,group);pin(tmp,r);
   Ptr replacement=0;
   if(!lowerLod(high)){
    require(meshName(high)==meshName(low),"网格组与当前网格不一致");
    for(int i=1;i<n;i++)if(lodSame(mesh,repair.originals[i])){repair.previousLevel=i;break;}
    require(repair.previousLevel!=0,"当前网格不属于该组");
    repair.fullNative=load<Ptr>(top+0x10);
    pin(tmp,top);pin(tmp,mesh);
   }else{
    const auto at=lodSources.find(native);
    require(at!=lodSources.end(),"首项为 "+high+"，未记录该组降级前的原始网格");
    const auto& src=at->second;
    require(group==src.group&&src.count==n&&lodSame(top,src.lowNative)&&lodSame(mesh,src.lowNative)&&
            lodSame(src.full,src.fullNative)&&load<Ptr>(src.full)==load<Ptr>(top),"网格组或渲染器已改变");
    repair.fullNative=src.fullNative;
    auto type=e.get(abi::objectGetType,src.full);require(type!=0,"Mesh 类型不可用");
    repair.backup=lodMeshArray(tmp,type,levels);
    levels[0]=src.full;
    replacement=lodMeshArray(tmp,type,levels);
   }
   auto& saved=owner.repairs[r];saved=std::move(repair);saved.roots=std::move(tmp);
   try{
    // Same API as the game's level-down helper. Only slot zero changes.
    if(replacement)e.call<void>(abi::lodSet,group,replacement,Ptr(0),Ptr(0));
    require(lodSame(lodAt(group,0),saved.fullNative)&&lodApply(loader,group,r,saved.fullNative),"应用后网格未切换");
   }catch(...){restoreLodGroup(loader,owner,r,saved);owner.repairs.erase(r);throw;}
   log("lod-repair",owner.where+"："+low+" → "+name(meshGet(r))+"，已核对挂载网格");
  }catch(...){freeOwned(tmp);throw;}
  freeOwned(tmp);
 }
 void verifyLodMeshes(uint64_t now,Ptr loader,LodPin& owner){
  if(now<owner.retry||!lodGroupApi()||lodHeldLevel(loader)!=0)return;
  const auto current=e.call<int32_t>(abi::lodCurrent,loader,Ptr(0));
  if(current<0||current>7)return;
  bool pending=false;
  if(current!=0){
   e.call<bool>(abi::lodImmediate,loader,false,Ptr(0));
   pending=e.call<int32_t>(abi::lodCurrent,loader,Ptr(0))!=0;
  }
  if(!pending)for(const auto& [r,native]:owner.renderers){
   if(!lodSame(r,native))continue;
   const auto mesh=meshGet(r);if(!alive(mesh))continue;
   const auto meshNative=load<Ptr>(mesh+0x10);
   if(owner.verified[r]==meshNative)continue;
   const auto low=name(mesh);if(!lowerLod(low)){owner.verified[r]=meshNative;continue;}
   try{repairLodRenderer(loader,owner,r,mesh,low);}
   catch(const std::exception& ex){
    if(!owner.attempts)log("lod-repair-wait",owner.where+" / "+low+"："+ex.what());
    pending=true;
   }
  }
  if(pending){owner.attempts++;owner.retry=now+(owner.attempts<3?2000:30000);}
  else{owner.attempts=0;owner.retry=0;}
 }
 void lodUnpin(Ptr l,const char* why){auto it=lodPins.find(l);if(it==lodPins.end())return;
  for(auto& [r,repair]:it->second.repairs)restoreLodGroup(l,it->second,r,repair);
  try{if(it->second.held!=0&&alive(l)&&load<Ptr>(l+0x10)==it->second.native&&lodHeldLevel(l)==0){int held=it->second.held;
    if(held>0){e.call<void>(abi::lodPause,l,int32_t(held),Ptr(0));log("lod-unpin",it->second.where+"：恢复游戏原来固定的 LOD"+std::to_string(held)+"（"+why+"）");}
    else{e.call<void>(abi::lodResume,l,Ptr(0));log("lod-unpin",it->second.where+"：恢复游戏的 LOD 切换（"+why+"）");}}}
  catch(const std::exception& ex){log("lod-pin-error",it->second.where+"：恢复失败："+ex.what());}
  e.call<void>(abi::unpin,it->second.handle);lodPins.erase(it);}
 void lodUnpinAll(const char* why){std::vector<Ptr> all;for(auto& kv:lodPins)all.push_back(kv.first);for(Ptr l:all)lodUnpin(l,why);lodSearched.clear();lodNoneSaid.clear();}
 // Full diagnosis only. Sample the controlled renderers even while the pin
 // lookup is on cooldown. Never use the diagnostic range matches for replacement.
 struct LodTrace {
  std::string context;
  std::map<vkcap::LodRange,std::string> candidates;
  std::map<Ptr,std::pair<int,unsigned>> levels;
  std::vector<std::string> meshes;
  std::set<std::string> draws;
  uint64_t heartbeat=0;
 } lodTrace;
 void stopLodTrace(){
  if(lodTrace.context.empty())return;
  vkcap::tracker().lodWindow(true,false);lodTrace={};
 }
 void lodTraceTick(uint64_t now,const std::set<Ptr>& renderers){
  LodTrace next;
  next.context="worldId="+std::to_string(ch.config)+" runtime="+std::to_string(ch.runtime);
  std::set<vkcap::LodRange> ranges;
  const bool readable=lodApiReady();
  for(auto r:renderers){
   try{
    const auto renderer=rendererName(r);
    std::string line="renderer="+renderer+" native="+hex(load<Ptr>(r+0x10));
    if(readable)for(const auto& entry:lodLoadersOf(r)){
     const auto loader=entry.first,native=load<Ptr>(loader+0x10);
     line+=" loader="+hex(native);
     if(!next.levels.count(native)){
      const int requested=lodHeldLevel(loader);
      const unsigned current=e.call<uint32_t>(abi::lodCurrent,loader,Ptr(0))&0xff;
      next.levels[native]={requested,current};
     }
    }
    const auto mesh=meshGet(r);
    if(!alive(mesh)){next.meshes.push_back(line+" mesh=unavailable");continue;}
    const auto meshName=name(mesh);
    texdiag::MeshLayout layout;texDiagMesh(mesh,layout);
    line+=" mesh="+meshName+" meshNative="+hex(load<Ptr>(mesh+0x10))+" vertices="+layout.vertexCount;
    if(layout.status!="read"){next.meshes.push_back(line+" ranges=unknown "+layout.status);continue;}
    uint64_t total=0,indices=0;std::string parts;
    for(const auto& sub:layout.subs){
     indices+=sub.count;
     total=std::max(total,uint64_t(sub.start)+sub.count);
     if(!parts.empty())parts+=",";
     parts+=std::to_string(sub.start)+"+"+std::to_string(sub.count);
    }
    next.meshes.push_back(line+" indices="+std::to_string(indices)+" indexEnd="+std::to_string(total)+" ranges=["+parts+"]");
    if(total>UINT32_MAX)continue;
    for(const auto& sub:layout.subs)if(sub.count){
     const vkcap::LodRange range{uint32_t(total),sub.start,sub.count};
     ranges.insert(range);
     auto& label=next.candidates[range];if(!label.empty())label+=",";
     label+=renderer+"/"+meshName;
    }
   }catch(const std::exception& ex){next.meshes.push_back("renderer="+hex(r)+" unavailable="+ex.what());}
  }
  auto& prior=lodTrace;
  const bool changed=prior.context!=next.context||prior.meshes!=next.meshes;
  const bool refresh=changed||prior.levels!=next.levels||now>=prior.heartbeat;
  auto samples=vkcap::tracker().lodWindow(changed,true,std::move(ranges));
  // Drain using the OLD labels: the avatar can change between recording and this tick.
  for(const auto& sample:samples){
   const auto& d=sample.draw;
   const auto at=prior.candidates.find({sample.total,d.relativeFirst,d.count});
   vkcap::D3D11BufferDesc desc;desc.byteWidth=sample.total*(d.indexBits/8);desc.bindFlags=0x8a;
   const auto ib=vkcap::crc32c(sample.raw,&desc,sizeof desc);
   auto row="IB="+hex8(ib)+" raw="+hex8(sample.raw)+" rule="+(sample.ruleHash?hex8(*sample.ruleHash):"-")+
    " upload="+std::to_string(d.upload)+" buffer="+hex(d.buffer)+" generation="+std::to_string(sample.generation)+
    " indexBits="+std::to_string(d.indexBits)+" total="+std::to_string(sample.total)+" uploadOffset="+std::to_string(d.uploadOffset)+
    " bindOffset="+std::to_string(d.bindOffset)+
    " firstIndex="+std::to_string(d.first)+" relativeFirst="+std::to_string(d.relativeFirst)+" indexCount="+std::to_string(d.count)+
    " baseVertex="+std::to_string(d.baseVertex)+" instances="+std::to_string(d.instances)+" firstInstance="+std::to_string(d.firstInstance)+
    " rangeCandidate="+(at==prior.candidates.end()?"-":at->second);
   if(prior.draws.size()<128&&prior.draws.insert(row).second)log("lod-draw",prior.context+" submitted "+row);
  }
  if(!refresh)return;
  if(!prior.context.empty()&&prior.draws.empty())log("lod-draw",prior.context+" no submitted range or INI sample");
  next.heartbeat=now+10000;
  if(next.levels.empty()){
   log("lod-requested",next.context+" loader=unavailable");log("lod-current",next.context+" loader=unavailable");
  }
  for(const auto& [loader,levels]:next.levels){
   const auto tag=next.context+" loader="+hex(loader);
   log("lod-requested",tag+" level="+(levels.first==-1?"auto":levels.first<0?"unknown":std::to_string(levels.first)));
   log("lod-current",tag+" level="+(levels.second<=7?std::to_string(levels.second):"unknown("+std::to_string(levels.second)+")"));
  }
  if(next.meshes.empty())log("lod-mesh",next.context+" renderers=unavailable");
  for(const auto& line:next.meshes)log("lod-mesh",next.context+" "+line);
  prior=std::move(next);
 }
 // A MOD can be enabled after the story actor's Awake. Reuse the pinned
 // scene list and the preview scan's identities, without another scene search
 // or bone walk. Resolve each distinct prefab once per tick for live switches.
 void storyLodRenderers(std::set<Ptr>& renderers){
  if(storyRoots.empty()||!bonePolicy||bonePolicy->npcs.empty()||ctl.selected.empty())return;
  std::map<std::string,bool> targets;
  for(Ptr r:sceneList){
   auto actor=storyRoots.find(r);
   if(actor==storyRoots.end()||!lodSame(r,actor->second.first))continue;
   auto found=bonePolicy->npcs.find(actor->second.second);
   if(found==bonePolicy->npcs.end())continue;
   const auto& prefab=found->second;
   auto [it,fresh]=targets.emplace(prefab,false);
   if(fresh&&outfitName(prefab))it->second=lodTarget(previewId(prefab),&prefab);
   if(it->second)renderers.insert(r);
  }
 }
 void lodPinTick(uint64_t now){
  if(now<lodPinAt){return;}
  lodPinAt=now+1000;pruneLodSources();
  std::set<Ptr> renderers;
  releaseDeferredLods();
  auto& capture=vkcap::tracker();
  const bool mine=ch.entity&&!ctl.selected.empty()&&lodTarget(ch.config);
  const bool trace=ch.entity&&ctl.tex.hash==vkcap::Mode::Full&&capture.enabled&&capture.inspectResources&&capture.allForms;
  if(mine||trace)try{for(Ptr r:worldRenderers())if(alive(r))renderers.insert(r);}catch(const std::exception&){}
  if(trace){
   try{lodTraceTick(now,renderers);}catch(const std::exception& ex){stopLodTrace();log("lod-trace-error",ex.what());}
  }else stopLodTrace();
  if(!mine)renderers.clear();
  storyLodRenderers(renderers);
  std::vector<Ptr> drop;
  for(auto& [loader,pin]:lodPins){
   for(auto it=pin.renderers.begin();it!=pin.renderers.end();){
    Ptr r=it->first;
    if(renderers.count(r)&&lodSame(r,it->second)){++it;continue;}
    if(auto saved=pin.repairs.find(r);saved!=pin.repairs.end()){
     restoreLodGroup(loader,pin,r,saved->second);pin.repairs.erase(saved);
    }
    lodSearched.erase(r);pin.verified.erase(r);it=pin.renderers.erase(it);
   }
   const bool owned=pin.earlyId&&(!capture.routesReady.load(std::memory_order_acquire)||lodTarget(pin.earlyId,&pin.earlyPrefab));
   if(pin.renderers.empty()&&!owned){drop.push_back(loader);continue;}
   if(!alive(loader)||load<Ptr>(loader+0x10)!=pin.native){for(auto& [renderer,native]:pin.renderers){(void)native;lodSearched.erase(renderer);}drop.push_back(loader);continue;}
   try{int held=lodHeldLevel(loader);if(held==-1||held>0){pin.held=held;e.call<void>(abi::lodPause,loader,int32_t(0),Ptr(0));log("lod-pin",pin.where+"：加载器状态改变，重新固定在 LOD0");}}
   catch(const std::exception& ex){log("lod-pin-error",pin.where+"："+ex.what());}
  }
  for(Ptr l:drop)lodUnpin(l,"该角色不再被替换");
  if(!renderers.empty()&&lodApiReady())for(Ptr r:renderers){Ptr native=load<Ptr>(r+0x10);auto seen=lodSearched.find(r);if(seen!=lodSearched.end()&&seen->second.first==native&&now<seen->second.second)continue;
   // Found: not searched again for this renderer; none yet (the loader may come with the model later): again in 30 s.
   lodSearched[r]={native,~0ull};
   try{auto loaders=lodLoadersOf(r);if(loaders.empty()){lodSearched[r].second=now+30000;if(lodNoneSaid.insert(r).second)log("lod-pin-none",rendererName(r)+"：渲染器、角色根节点上暂时没有 MiHoYoLodLoader，不固定（30 秒后再找）");continue;}
    for(auto& [l,where]:loaders){
     if(holdLod(l,where,r))continue;
     if(lodNoneSaid.insert(r).second)log("lod-pin-skip",where+"：无法确认游戏原来固定的 LOD");
     lodSearched[r].second=now+30000;
    }}
   catch(const std::exception& ex){lodSearched[r].second=now+30000;log("lod-pin-error",rendererName(r)+"："+ex.what());}}
  for(auto& [loader,owner]:lodPins){
   try{verifyLodMeshes(now,loader,owner);}
   catch(const std::exception& ex){owner.retry=now+30000;log("lod-pin-error",owner.where+"："+ex.what());}
  }
  for(auto it=lodSearched.begin();it!=lodSearched.end();)if(!renderers.count(it->first)){lodNoneSaid.erase(it->first);it=lodSearched.erase(it);}else ++it;}

 // ---------------------------------------------------------------- status
 void status(const std::string& state,const std::string& detail,const std::vector<std::string>& active,const std::vector<std::string>& errors){
  const std::string model=active.empty()?std::string{}:active.front();
  auto list=[](const std::vector<std::string>& v){std::string s="[";for(size_t i=0;i<v.size();i++)s+=(i?",":"")+quote(v[i]);return s+"]";};
  std::string s="{\"state\":"+quote(state)+",\"detail\":"+quote(detail)+",\"characterId\":"+std::to_string(ch.config)+",\"model\":"+quote(model)+",\"models\":"+list(active)+",\"errors\":"+list(errors)+",\"scan\":"+quote(rendererTypeObject?"ok":"pending")+",\"buildId\":"+quote(abi::buildId)+"}";
  std::string refreshState,refreshDetail;
  if(ctl.refreshBones){
   if(!boneRefreshPending()){refreshState="complete";refreshDetail="骨骼已重新采集";}
   else if(!ch.entity||ch.config!=ctl.refreshBonesCharacter){refreshState="waiting-character";refreshDetail="等待图鉴/预览中出现角色 "+std::to_string(ctl.refreshBonesCharacter)+"，也可在大世界切换到该角色";}
   else if(libraryPending.count(ch.config)){refreshState="saving";refreshDetail="骨骼已通过校验，正在保存并回读检查";}
   else{refreshState=exportLodWait?"waiting-full-mesh":libraryError.count(ch.config)?"retrying":"capturing";refreshDetail=exportWait;}
  }
   s.pop_back();s+=",\"boneRefreshRequest\":"+std::to_string(ctl.refreshBones)+",\"boneRefreshCharacter\":"+std::to_string(ctl.refreshBonesCharacter)+",\"boneRefreshState\":"+quote(refreshState)+",\"boneRefreshDetail\":"+quote(refreshDetail)+"}";
  const auto full=externalVulkan?s:logicStatusJson(s,ctl);
  if(full==lastStatus&&tickAt<statusHeartbeatAt)return;
  lastStatus=full;statusHeartbeatAt=tickAt+5000;
  if(s!=lastStatusLogged){lastStatusLogged=s;log(state,detail);}
  auto dir=shared;worker.post([dir,snapshot=withStatusHeartbeat(full)]{writeAtomic(dir+"/status.json",snapshot);});}

 // ---------------------------------------------------------------- tick
 bool boneRefreshPending()const{return ctl.refreshBones&&(boneRefreshDone!=ctl.refreshBones||boneRefreshDoneId!=ctl.refreshBonesCharacter);}
 void consume(){
  std::optional<ControlState> control;
  std::string error;
  std::deque<BoneResult> bones;
  {
   std::lock_guard<std::mutex> lock(sm);
   control.swap(pendingControl);error.swap(controlError);bones.swap(boneResults);bonePolicy=bonePolicyScanned;
   if(scannedFresh){models=std::move(scanned);scannedFresh=false;}
  }
  for(auto& b:bones){auto key=libKey(b.id,b.outfit);
   if(b.preview){previewPending.erase(key);if(b.error.empty()){library.insert(key);if(b.refresh&&b.refresh==ctl.refreshBones&&b.id==ctl.refreshBonesCharacter){boneRefreshDone=b.refresh;boneRefreshDoneId=b.id;libraryRead.clear();log("bone-refresh-complete",std::to_string(b.id)+"：图鉴/预览采集完成");}}else{auto& last=libraryError[b.id];if(last!=b.error){last=b.error;log("bone-library-error",std::to_string(b.id)+"，外观 "+b.outfit+"（预览）："+b.error);}}continue;}
   if(b.library)libraryPending.erase(b.id);else manualPending=false;
   if(b.error.empty()){if(b.library){
     if(b.refresh&&b.refresh==ctl.refreshBones&&b.id==ctl.refreshBonesCharacter){boneRefreshDone=b.refresh;boneRefreshDoneId=b.id;libraryRead.clear();log("bone-refresh-complete",std::to_string(b.id)+"：请求 "+std::to_string(b.refresh));}
     // An old in-flight capture must not satisfy a newer request for the same character.
     if(boneRefreshPending()&&b.id==ctl.refreshBonesCharacter){library.erase(key);}else{library.insert(key);libraryError.erase(b.id);}
    }else{exportSeen=b.request;manualWait.clear();}}
   else{if(b.library)library.erase(key);auto& last=b.library?libraryError[b.id]:manualWait;if(last!=b.error){last=b.error;log(b.library?"bone-library-error":"bone-export-error",std::to_string(b.id)+"："+b.error+"；自动重试");}}}
  // A bone export is a request made while the game runs: the count found at start-up is not one.
  const bool openGuide=control&&controlSeen&&control->enabled&&control->gimiGuideRequest>ctl.gimiGuideRequest;
  if(control&&!controlSeen){controlSeen=true;exportSeen=control->exportBones;
   // Key presses already in control.json were made before this game start: taken as done, never replayed.
   for(auto& kv:control->keys)for(auto& k:kv.second)keySeen[kv.first]=std::max(keySeen[kv.first],k.seq);}
  if(control&&control->exportBones!=exportSeen&&control->exportBones!=ctl.exportBones){boneCandidate.clear();manualRetryAt=0;manualWait.clear();}
  if(control&&control->refreshBones&&(control->refreshBones!=ctl.refreshBones||control->refreshBonesCharacter!=ctl.refreshBonesCharacter)&&
     (control->refreshBones!=boneRefreshDone||control->refreshBonesCharacter!=boneRefreshDoneId)){
   auto id=control->refreshBonesCharacter;forgetLibrary(id);libraryRead.clear();libraryRetry[id]=0;libraryError.erase(id);
   boneCandidate.clear();boneBadList.clear();boneBadStreak=0;exportWait.clear();boneFullSearchAt=0;libraryWait.erase(id);log("bone-refresh-request",std::to_string(id)+"：请求 "+std::to_string(control->refreshBones));
  }
  if(control){
   const bool choicesChanged=ctl.variables!=control->variables||ctl.variableEdits!=control->variableEdits;
   const bool finishLogic=(ctl.enabled&&!control->enabled)||ctl.selected!=control->selected;
   if(!abi::streamingProfileSlot&&control->sceneDistancePercent!=100&&ctl.sceneDistancePercent!=control->sceneDistancePercent)
    log("scene-distance-disabled","当前客户端不支持场景渲染距离");
   ctl=std::move(*control);synthesis.setEnabled(ctl.synthesisButton);
   if(!externalVulkan){
    vulkanSettings(ctl,openGuide,choicesChanged,finishLogic);
    if(finishLogic)worker.post([this]{flushLogicPersist(shared);});
   }
  }
  if(!error.empty())log("control-error",error);
 }
 // The step a failing tick was in, for tick-error (0.7.106: a whole minute of "托管数组超出上限" said nothing more).
 const char* tickPhase="";std::string tickErrorSaid;uint64_t tickErrorAt=0,perfReportAt=0;unsigned tickErrorRepeats=0;
 void tick(uint64_t now){
  if(inTick||now<next)return;
  tickAt=now;inTick=true;next=now+100;tickPhase="开始";
  try{
   if(!tickTid.load())tickTid.store(threadId());
   auto& perf=vkcap::tracker().perf;
   if(!externalVulkan&&perf.enabled.load(std::memory_order_relaxed)&&now>=perfReportAt){
    if(perfReportAt){log("vulkan-perf",perf.report());}
    perfReportAt=now+5000;
   }
   tickPhase="读取文件与当前角色";if(!worker.background()){workerTick(now);}consume();synthesis.collect();
   tickPhase="场景渲染距离";
   if(distance.update(e,ctl.sceneDistancePercent))
    log("scene-distance",ctl.sceneDistancePercent==100?"已恢复原版":"区块距离与场景模型细节 "+std::to_string(ctl.sceneDistancePercent)+"%，图层预加载与激活保持原版");
   if(distance.reportDue(now))log("scene-distance-stats",sceneDistance::counters.report());
   tickPhase="读取当前角色";
   const auto previous=ch;ch=current();
   if(previous.entity!=ch.entity||previous.config!=ch.config)lodPinAt=0;
   tickPhase="骨骼库与预览";
   if(ch.config!=shownCharacter){shownCharacter=ch.config;log("character",ch.entity?std::to_string(ch.config):std::string("无"));}
   if(!externalVulkan)routeVulkanKeys(ctl,keySeen);
   try{textureDiagTick(now);}catch(const std::exception& ex){log("texture-diag-unsupported",std::string("本轮诊断中止：")+ex.what());}
   try{ibHashTick(now);}catch(const std::exception& ex){log("ib-capture",std::string("本轮中止：")+ex.what());}
   try{captureTick(now);}catch(const std::exception& ex){log("hash-capture",std::string("本轮中止：")+ex.what());}
   if(ch.entity&&ctl.exportBones!=exportSeen&&!manualPending&&now>=manualRetryAt){manualRetryAt=now+500;
    try{if(!exportBones(now,false)&&manualWait!=exportWait){manualWait=exportWait;log("bone-export-wait",exportWait+"；自动重试");}}
    catch(const std::exception& ex){if(manualWait!=ex.what()){manualWait=ex.what();log("bone-export-error",manualWait+"；自动重试");}}}
   // The bone library feeds one-click import, so it is recorded even while replacement is switched off:
   // First capture or an explicitly invalidated capture only. Retry every 500 ms without a limit until validated;
   // after the worker confirms the write/read-back, stop scanning this character until a new capture is requested.
   if(ch.entity&&(!builtinBones(worldOutfit())||(boneRefreshPending()&&ch.config==ctl.refreshBonesCharacter))&&!library.count(libKey(ch.config,worldOutfit()))&&!libraryPending.count(ch.config)&&now>=libraryRetry[ch.config]){
    libraryRetry[ch.config]=now+500;
    try{if(!exportBones(now,true)){libraryRetry[ch.config]=now+500;auto& last=libraryWait[ch.config];if(last.first!=exportWait||now>=last.second+30000){last={exportWait,now};log("bone-library-wait",std::to_string(ch.config)+(exportWait.empty()?"":"："+exportWait));}}}
    catch(const std::exception& ex){libraryRetry[ch.config]=now+500;auto& last=libraryError[ch.config];if(last!=ex.what()){last=ex.what();log("bone-library-error",std::to_string(ch.config)+"："+ex.what()+"；自动重试");}}}
   if(ctl.enabled||bonePolicy||boneRefreshPending())previewTick(now);
   if(!ctl.enabled){stopLodTrace();releaseDeferredLods(true);if(!lodPins.empty())lodUnpinAll("模型替换已关闭");status("disabled","",{},{});inTick=false;return;}
   tickPhase="LOD 固定";lodPinTick(now);
   std::vector<std::string> active;
   const auto waiting=vulkanModelStatus(active,now);
   vulkanTextureStatus(active,now);vulkanFirstSkinTimes();
   if(!active.empty())status("active","",active,{});
   else if(!waiting.empty())status("waiting",waiting,{},{});
   else if(ctl.selected.empty())status("waiting","没有启用的 MOD",{},{});
   else status("waiting",switchedOff()?"款式已关闭替换":"等待匹配 Vulkan 绘制",{},{});
  }catch(const std::exception& ex){std::string what=std::string(ex.what())+"（步骤："+tickPhase+"）";
   // The same failure every 100 ms is logged once per 10 s, with how often it came in between.
   if(what!=tickErrorSaid||now>=tickErrorAt+10000){log("tick-error",what+(tickErrorRepeats?"；前 10 秒内又发生 "+std::to_string(tickErrorRepeats)+" 次":""));tickErrorSaid=what;tickErrorAt=now;tickErrorRepeats=0;}else tickErrorRepeats++;
   status("error",what,{},{what});}
  inTick=false;}
};
Runtime::Runtime(Engine e,std::string pkg,std::string priv,std::string media,bool threaded,Texture icon,bool externalVulkan):p(std::make_unique<Impl>(std::move(e),std::move(pkg),std::move(priv),std::move(media),threaded,std::move(icon),externalVulkan)){}
Runtime::~Runtime()=default; // Engine cleanup requires shutdown() on the game thread; the worker is joined here.
void Runtime::tick(uint64_t now){p->tick(now);}
int32_t Runtime::beforeAvatarLodShift(Ptr helper,int32_t shift)noexcept{
 try{if(shift>=0&&p->tickTid.load()==threadId()&&!p->inTick&&p->beforeAvatarLodShift(helper,shift))return 0;}
 catch(const std::exception& ex){p->log("lod-source-error",ex.what());}
 return shift;
}
void Runtime::shutdown(){
 if(!p->externalVulkan)p->worker.post([impl=p.get()]{flushLogicPersist(impl->shared);});
 p->distance.reset(p->e);
 p->synthesis.setEnabled(false);
 p->stopLodTrace();
 p->releaseDeferredLods(true);
 try{p->lodUnpinAll("运行时关闭");}catch(const std::exception&){}
 p->pruneLodSources(true);
 p->sceneClear(p->sceneListRoots);p->sceneList.clear();
}
}

void ms::Runtime::synthesisFrame(Ptr controller,uint64_t now)noexcept{
 try{if(p->tickTid.load()==threadId()&&!p->inTick)p->synthesis.frame(controller,now);}catch(const std::exception& ex){p->log("synthesis-error",ex.what());}
}
bool ms::Runtime::synthesisClick(Ptr event)noexcept{
 return p->tickTid.load()==threadId()&&p->synthesis.click(event);
}
