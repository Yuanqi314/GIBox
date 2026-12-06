#include "runtime.hpp"
#include "json.hpp"
#include "logfmt.hpp"
#include "logic_import.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <jni.h>
#include <link.h>
#include <iterator>
#include <thread>
#include <unistd.h>
#include "dobby.h"
#include "vk_capture.hpp"
#include "uid_hide.hpp"
#include "camera_fade.hpp"
#include "ui_input.hpp"

extern "C" JNIEXPORT void JNICALL Java_com_gibox_tool_NativeBridge_inputKey(JNIEnv*,jclass,jint code,jboolean down){
 ms::uiInput().key(unsigned(code),down==JNI_TRUE);
}
extern "C" JNIEXPORT void JNICALL Java_com_gibox_tool_NativeBridge_inputWindow(JNIEnv*,jclass,jint width,jint height,jint dpi){
 ms::uiInput().window(unsigned(std::max(0,width)),unsigned(std::max(0,height)),unsigned(std::max(0,dpi)));
}
extern "C" JNIEXPORT jboolean JNICALL Java_com_gibox_tool_NativeBridge_inputMotion(JNIEnv*,jclass,jfloat sx,jfloat sy,jfloat x,jfloat y,
                                                                                  jboolean mouse,jboolean visible,jboolean requireHit){
 return ms::uiInput().motion(sx,sy,x,y,mouse==JNI_TRUE,visible==JNI_TRUE,requireHit==JNI_TRUE)?JNI_TRUE:JNI_FALSE;
}
extern "C" JNIEXPORT void JNICALL Java_com_gibox_tool_NativeBridge_inputReset(JNIEnv*,jclass){ms::uiInput().reset();}

namespace {
std::atomic<bool> started{false};std::unique_ptr<ms::Runtime> runtime;
std::atomic<ms::Runtime*> published{nullptr};
// Process lifetime: partial hook installation still needs its passthroughs.
uint64_t now(){return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
void onTick(void*,DobbyRegisterContext*){
 if(auto* p=published.load(std::memory_order_acquire))p->tick(now());
}
// The game's async model hand-off (abi::receive): attach before its own callback, check after (Runtime::spawned).
using ReceiveFn=void(*)(uintptr_t,uint64_t,bool,uint32_t,uintptr_t,uintptr_t);
ReceiveFn receiveOriginal=nullptr;
void onReceive(uintptr_t self,uint64_t key,bool ok,uint32_t handle,uintptr_t asset,uintptr_t method){
 auto* p=published.load(std::memory_order_acquire);const bool handled=p&&ok&&asset;
 if(handled)p->spawned(asset);
 receiveOriginal(self,key,ok,handle,asset,method);
 if(handled)p->spawnedAfter();
}
// The game's own mesh + bone binding: the mesh argument is swapped before the original runs (Runtime::bindMesh). Up to
// eight integer arguments and x0 are passed through untouched; neither entry takes floating-point arguments.
using BindFn=uint64_t(*)(uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t);
BindFn lodBindOriginal=nullptr,meshBonesOriginal=nullptr;
uint64_t onLodBind(uintptr_t loader,uintptr_t mesh,uintptr_t renderer,uintptr_t a3,uintptr_t a4,uintptr_t a5,uintptr_t a6,uintptr_t a7){
 if(auto* p=published.load(std::memory_order_acquire))mesh=p->bindMesh(renderer,mesh);
 auto result=lodBindOriginal(loader,mesh,renderer,a3,a4,a5,a6,a7);
 if(auto* p=published.load(std::memory_order_acquire))p->meshBound(renderer);
 return result;}
uint64_t onMeshBones(uintptr_t renderer,uintptr_t mesh,uintptr_t hashes,uintptr_t bones,uintptr_t a4,uintptr_t a5,uintptr_t a6,uintptr_t a7){
 if(auto* p=published.load(std::memory_order_acquire))mesh=p->bindMesh(renderer,mesh);
 auto result=meshBonesOriginal(renderer,mesh,hashes,bones,a4,a5,a6,a7);
 if(auto* p=published.load(std::memory_order_acquire))p->meshBound(renderer);
 return result;}
// UID hiding (uid_hide.hpp): Text.set_text runs, then a Text that now shows a UID label is switched off; a Text laid
// out with one draws nothing. Neither changes the string; ms::uid::on is the live switch.
using TextSetFn=void(*)(uintptr_t,uintptr_t,uintptr_t);using PopulateFn=void(*)(uintptr_t,uintptr_t,uintptr_t);
using ClearFn=void(*)(uintptr_t,uintptr_t);using EnabledFn=void(*)(uintptr_t,bool,uintptr_t);
TextSetFn textSetOriginal=nullptr;PopulateFn populateOriginal=nullptr;ClearFn vertexClear=nullptr;EnabledFn setEnabled=nullptr;
std::atomic<unsigned> uidHidden{0};
void onTextSet(uintptr_t text,uintptr_t value,uintptr_t method){
 const bool hide=ms::uid::on.load(std::memory_order_relaxed)&&ms::uid::managedUid(value);
 textSetOriginal(text,value,method);
 if(hide&&text){setEnabled(text,false,0);uidHidden.fetch_add(1,std::memory_order_relaxed);}}
void onPopulate(uintptr_t text,uintptr_t helper,uintptr_t method){
 if(text&&helper&&ms::uid::on.load(std::memory_order_relaxed)&&ms::uid::managedUid(*reinterpret_cast<const uintptr_t*>(text+ms::abi::uiTextString))){vertexClear(helper,0);uidHidden.fetch_add(1,std::memory_order_relaxed);return;}
 populateOriginal(text,helper,method);}
using CameraFadeFn=void(*)(uintptr_t,float,uintptr_t);
CameraFadeFn cameraFadeOriginal=nullptr;
void onCameraFade(uintptr_t self,float value,uintptr_t method){cameraFadeOriginal(self,ms::cameraFade::adjust(self,value),method);}
using UiLifeFn=void(*)(uintptr_t,uintptr_t);
UiLifeFn synthesisClickOriginal=nullptr;
void onSynthesisClick(uintptr_t event,uintptr_t method){
 if(auto* p=published.load(std::memory_order_acquire);p&&p->synthesisClick(event))return;
 synthesisClickOriginal(event,method);
}
void onSynthesisFrame(void*,DobbyRegisterContext* ctx){
 if(auto* p=published.load(std::memory_order_acquire))p->synthesisFrame(ctx->general.regs.x0,now());
}
using LoadingFrameFn=void(*)(uintptr_t);LoadingFrameFn loadingRenderOriginal=nullptr;
void onLoadingRender(uintptr_t method){if(auto* p=published.load(std::memory_order_acquire))p->loadingFrame();loadingRenderOriginal(method);}
UiLifeFn loadingStartOriginal=nullptr,loadingDestroyOriginal=nullptr,imageEnableOriginal=nullptr,imageDisableOriginal=nullptr;
UiLifeFn profileOriginal[2]{};
UiLifeFn loginSceneOriginal=nullptr;
void onLoginSceneUpdate(uintptr_t scene,uintptr_t method){
 loginSceneOriginal(scene,method);
 if(auto* p=published.load(std::memory_order_acquire))p->loginFrame(scene,now());
}
template<unsigned Page> void onProfileInit(uintptr_t self,uintptr_t method){
 profileOriginal[Page](self,method);
 if(auto* p=published.load(std::memory_order_acquire))p->profileView(self,now());
}
void onLoadingStart(uintptr_t self,uintptr_t method){loadingStartOriginal(self,method);if(auto* p=published.load(std::memory_order_acquire))if(self)p->loadingCanvas(self,ms::load<uintptr_t>(self+0x28));}
void onLoadingDestroy(uintptr_t self,uintptr_t method){if(auto* p=published.load(std::memory_order_acquire))p->loadingDestroyed(self);loadingDestroyOriginal(self,method);}
void onImageEnable(uintptr_t self,uintptr_t method){imageEnableOriginal(self,method);if(auto* p=published.load(std::memory_order_acquire))p->loadingImage(self,true);}
void onImageDisable(uintptr_t self,uintptr_t method){imageDisableOriginal(self,method);if(auto* p=published.load(std::memory_order_acquire))p->loadingImage(self,false);}
// The recorded entry bytes (7.1) against this build's: equal, except the immediates that move with the code's address
// (ADRP / ADR pages, B / BL / conditional branch offsets, literal loads, and the low 12 bits of a load / store / add
// off a register other than SP: an ADRP's page offset). 7.2's get_gameObject and resource receiver differ only there.
uint32_t codeMask(uint32_t w){
 if((w&0x9F000000)==0x90000000||(w&0x9F000000)==0x10000000)return 0x9F00001F;
 if((w&0x7C000000)==0x14000000)return 0xFC000000;
 if((w&0xFF000010)==0x54000000||(w&0x7E000000)==0x34000000)return 0xFF00001F;
 if((w&0x7E000000)==0x36000000)return 0xFFF8001F;
 if((w&0x3B000000)==0x18000000)return 0xFF00001F;
 if((w&0x3B000000)==0x39000000&&((w>>5)&31)!=31)return 0xFFC003FF;
 if((w&0x7F800000)==0x11000000&&((w>>5)&31)!=31)return 0xFFC003FF;
 return 0xFFFFFFFF;}
bool codeMatches(uintptr_t base,const ms::abi::CodeCheck& c){auto* p=reinterpret_cast<const unsigned char*>(base+ms::abi::at(c.rva));auto digit=[](char x){return x<='9'?x-'0':x-'a'+10;};
 for(size_t i=0;i<16;i+=4){uint32_t want=0,got=0;for(size_t b=0;b<4;b++){want|=uint32_t(digit(c.hex[2*(i+b)])*16+digit(c.hex[2*(i+b)+1]))<<(8*b);got|=uint32_t(p[i+b])<<(8*b);}
  uint32_t m=codeMask(want);if((want&m)!=(got&m))return false;}
 return true;}
struct Image{uintptr_t base=0;const ElfW(Phdr)* ph=nullptr;size_t count=0;};
int findImage(dl_phdr_info* info,size_t,void* ptr){std::string name=info->dlpi_name?info->dlpi_name:"";auto p=name.find_last_of('/');name=name.substr(p==name.npos?0:p+1);if(name!="libyuanshen.so")return 0;auto& out=*static_cast<Image*>(ptr);out={info->dlpi_addr,info->dlpi_phdr,info->dlpi_phnum};return 1;}
std::string jstringValue(JNIEnv* env,jstring s){ms::require(s!=nullptr,"Java 字符串为空");const char* p=env->GetStringUTFChars(s,nullptr);ms::require(p!=nullptr,"无法解码 Java 字符串");std::string out=p;env->ReleaseStringUTFChars(s,p);return out;}
ms::Texture readSynthesisIcon(JNIEnv* env,jbyteArray data){
 if(!data)return {};
 auto size=env->GetArrayLength(data);
 if(size<8||size>8+256*256*4)return {};
 ms::Bytes rgba(size);env->GetByteArrayRegion(data,0,size,reinterpret_cast<jbyte*>(rgba.data()));
 if(env->ExceptionCheck())return {};
 auto w=ms::u32(rgba.data()),h=ms::u32(rgba.data()+4);
 if(!w||!h||w>256||h>256||rgba.size()!=8+4u*w*h)return {};
 ms::Texture icon{w,h,ms::Bytes(4u*w*h)};
 // Android gives rows from the top; the game's LoadRawTextureData expects the bottom row first.
 for(unsigned y=0;y<h;++y)std::memcpy(icon.pixels.data()+4u*w*(h-1-y),rgba.data()+8+4u*w*y,4u*w);
 return icon;
}
void exception(JNIEnv* env,const std::exception& e){env->ThrowNew(env->FindClass("java/lang/IllegalArgumentException"),e.what());}
std::string sharedDir(const std::string& pkg){return "/storage/emulated/0/Android/media/"+pkg+"/GIBox";}
// Start-up lines go to the same "GIBox Log.txt" as the runtime (logger "bootstrap", XXMI line format).
void bootLog(const std::string& pkg,const std::string& state,const std::string& detail=""){try{auto dir=sharedDir(pkg);auto level=ms::levelOf(state);if(int(level)<ms::logThresholdOf(dir))return;
 std::filesystem::create_directories(dir);ms::appendLog(dir,ms::logLine("bootstrap",level,detail.empty()?state:state+' '+detail));}catch(const std::exception&){}}
void bootStatus(const std::string& pkg,const std::string& state,const std::string& detail){auto dir=sharedDir(pkg);try{std::filesystem::create_directories(dir);auto s="{\"state\":"+ms::quote(state)+",\"detail\":"+ms::quote(detail)+",\"characterId\":0,\"model\":\"\"}";ms::write(dir+"/status.json.tmp",s);std::filesystem::rename(dir+"/status.json.tmp",dir+"/status.json");}catch(const std::exception&){}bootLog(pkg,state,detail);}
}
extern "C" JNIEXPORT jstring JNICALL Java_com_gibox_tool_NativeBridge_missingLibrarySymbols(JNIEnv* env,jclass,jstring shared,jstring converted){
 try{
  const auto result=ms::vkhook::missingPublicLibraries(jstringValue(env,shared),jstringValue(env,converted));
  return env->NewStringUTF(result.c_str());
 }catch(const std::exception& error){if(!env->ExceptionCheck()){exception(env,error);}return nullptr;}
}
extern "C" JNIEXPORT void JNICALL Java_com_gibox_tool_NativeBridge_start(JNIEnv* env,jclass,jstring jp,jstring jd,jbyteArray iconData){try{
 auto pkg=jstringValue(env,jp),priv=jstringValue(env,jd);auto icon=readSynthesisIcon(env,iconData);if(env->ExceptionCheck())return;ms::require(pkg=="com.miHoYo.Yuanshen"||pkg=="com.miHoYo.ys.bilibili"||pkg=="com.miHoYo.GenshinImpact","不支持的包名");if(started.exchange(true))return;
 // Prepare Vulkan even in Unity mode so the backend switch can take effect in the running game.
 {auto mode=ms::vkcap::Mode::Off;std::vector<uint32_t> probes;std::vector<std::string> selected;bool paimonTint=false,master=false,skinned=false,sharedSkins=false;std::string paimonTextureMod;
  bool useUnityModels=false;std::string loadingFit;std::vector<std::string> compatibility;
  auto& tracker=ms::vkcap::tracker();std::string detail;bool installed=false;
  auto install=[&](){
   try{installed=ms::vkhook::install(detail);}catch(const std::exception& e){detail=e.what();}
  };
  try{auto c=ms::JsonParser(ms::text(sharedDir(pkg)+"/control.json")).parse();const auto& t=c.at("textureMods");
   const auto& unity=c.at("useUnityModels");useUnityModels=unity.type==ms::Json::Bool&&unity.boolean;
   if(t.type==ms::Json::Object||t.type==ms::Json::Null){auto flag=[&](const char* k){return t.at(k).type==ms::Json::Bool&&t.at(k).boolean;};
    mode=ms::vkcap::modeFrom(t.at("hashMode").type==ms::Json::String?t.at("hashMode").string:std::string(),flag("ibHash"),flag("capture"));
    master=c.at("enabled").type==ms::Json::Bool&&c.at("enabled").boolean;
    loadingFit=c.at("loadingFit").string;
    for(const auto& m:c.at("selected").array)if(m.type==ms::Json::String)selected.push_back(m.string);
    const auto models=sharedDir(pkg)+"/models/";
    sharedSkins=std::any_of(selected.begin(),selected.end(),[&](const auto& name){
     return !name.empty()&&name!="."&&name!=".."&&name.find_first_of("/\\")==name.npos&&access((models+name+"/model.json").c_str(),R_OK)==0;
    });
    tracker.renderTextures=std::any_of(selected.begin(),selected.end(),[&](const auto& name){
     if(name.empty()||name=="."||name==".."||name.find_first_of("/\\")!=name.npos)return false;
     const auto dir=models+name+"/";
     return access((dir+"texture.json").c_str(),R_OK)==0||access((dir+"profile.json").c_str(),R_OK)==0||access((dir+"loading.json").c_str(),R_OK)==0;
    });
    tracker.allForms=mode==ms::vkcap::Mode::Full;tracker.probeOnly=mode==ms::vkcap::Mode::Off;
    tracker.inspectResources=mode>=ms::vkcap::Mode::Collect;
    tracker.inspectShaders=mode==ms::vkcap::Mode::Full;
    for(const auto& m:t.at("vulkanSkinCompatibility").array){if(m.type==ms::Json::String){compatibility.push_back(m.string);}}
    ms::vkcap::SkinChoices choices;
    for(const auto& model:c.at("variables").object)for(const auto& var:model.second.object)
     if(var.second.type==ms::Json::Number&&std::abs(var.second.number)<=1000000&&var.second.number==std::floor(var.second.number))
      choices[model.first][var.first]=int(var.second.number);
    tracker.setSkinChoices(choices,ms::vkcap::skinChoiceEditsOf(c));
    paimonTint=flag("vulkanPaimonTint");
    const auto& skin=t.at("vulkanPaimonModel");skinned=skin.type==ms::Json::String&&!skin.string.empty();
    const auto& preset=skinned?skin:t.at("vulkanPaimonTextures");
    if(!sharedSkins&&!tracker.renderTextures&&preset.type==ms::Json::String&&!preset.string.empty()){
     const auto& name=preset.string;
     if(name.size()<=128&&name!="."&&name!=".."&&name.find_first_of("/\\")==name.npos){
      try{ms::vkhook::preparePaimonTextures(sharedDir(pkg)+"/models/"+name,skinned);paimonTextureMod=name;}
      catch(const std::exception& e){paimonTint=false;bootLog(pkg,"vulkan-texture-disabled",e.what());}
     }else{paimonTint=false;bootLog(pkg,"vulkan-texture-disabled","派蒙贴图 MOD 目录无效");}
    }
    if(!sharedSkins&&(paimonTint||!paimonTextureMod.empty()))probes.push_back(ms::vkcap::paimonBodyHash);
    size_t invalid=0;
    auto add=[&](const ms::Json& value){auto hash=value.type==ms::Json::String?ms::vkcap::drawHash(value.string):std::nullopt;
     if(!hash){++invalid;return;}if(std::find(probes.begin(),probes.end(),*hash)!=probes.end())return;
     probes.push_back(*hash);};
    const auto& single=t.at("vulkanDrawHash");if(single.type!=ms::Json::Null)add(single);
    const auto& list=t.at("vulkanDrawHashes");
    if(list.type==ms::Json::Array){for(const auto& value:list.array)add(value);}else if(list.type!=ms::Json::Null){++invalid;}
    if(invalid)bootLog(pkg,"vulkan-draw-config-warning","忽略无效哈希或配置 "+std::to_string(invalid)+" 项");
   }}catch(const std::exception&){}
  const bool presetOnly=!sharedSkins&&!tracker.renderTextures&&(paimonTint||!paimonTextureMod.empty());
  if(presetOnly){
   tracker.tintHooks=true;tracker.paimonTextureMod=paimonTextureMod;
   tracker.skinnedModel=skinned&&!paimonTextureMod.empty();
   tracker.setDrawHashes(probes);
   tracker.setPaimonReplacement(master&&!(skinned&&useUnityModels),paimonTint,paimonTextureMod);
   install();
  }else{
   tracker.hotReload=true;tracker.allSkins=true;tracker.skinnedModel=true;tracker.renderTextures=true;tracker.tintHooks=true;
   tracker.routesReady.store(false,std::memory_order_relaxed);
   tracker.probeOnly=mode==ms::vkcap::Mode::Off;
   tracker.setDrawHashes(probes);
   ms::vkhook::configureVulkanProbes(probes);
   install();
   tracker.perf.enabled.store(installed,std::memory_order_relaxed);
   if(installed)try{
    ms::vkhook::stageVulkanRegistry(sharedDir(pkg),selected,compatibility);
    for(const auto& note:ms::vkhook::publishVulkanRegistry(master,useUnityModels,selected,compatibility,loadingFit,[](const auto&){return true;})){
     const auto split=note.find(' ');bootLog(pkg,note.substr(0,split),note.substr(split+1));
    }
   }catch(const std::exception& e){bootLog(pkg,"vulkan-reload-error",e.what());}
  }
  bootLog(pkg,installed?"vulkan-capture":"vulkan-capture-disabled",installed?"已安装："+detail+"（索引采集模式 "+ms::vkcap::modeName(mode)+"）":detail);
 }
 std::thread([pkg,priv,icon=std::move(icon)]() mutable{try{bootStatus(pkg,"waiting","等待 libyuanshen.so");Image image;for(unsigned n=0;n<480&&!image.base;n++){dl_iterate_phdr(findImage,&image);if(!image.base)std::this_thread::sleep_for(std::chrono::milliseconds(500));}ms::require(image.base!=0,"等待 libyuanshen.so 加载超时");
 auto actual=ms::loadedBuildId(image.base,image.ph,image.count,sizeof(ElfW(Phdr)));if(!ms::abi::select(actual)){bootStatus(pkg,"buildid-mismatch","实际 Build ID："+actual);return;}
 // UID hiding: hooked only when "hideUid" is on at this start. Each address must be inside an executable segment and
 // start a function body (not a B to elsewhere: hooking a 4-byte wrapper would write over the next method).
 {bool want=false;try{auto c=ms::JsonParser(ms::text(sharedDir(pkg)+"/control.json")).parse();want=c.at("hideUid").type==ms::Json::Bool&&c.at("hideUid").boolean;}catch(const std::exception&){}
  if(want){ms::uid::on.store(true);std::string bad;
   auto exec=[&](uintptr_t rva){uintptr_t a=image.base+rva;for(size_t i=0;i<image.count;i++){auto& h=image.ph[i];if(h.p_type==PT_LOAD&&(h.p_flags&PF_X)&&a>=image.base+h.p_vaddr&&a-(image.base+h.p_vaddr)<h.p_memsz)return (rva&3)==0;}return false;};
   for(auto o:{ms::abi::uiTextSet,ms::abi::uiTextPopulate,ms::abi::uiVertexClear,ms::abi::behaviourEnabled}){auto rva=ms::abi::at(o);char b[24];std::snprintf(b,sizeof(b),"0x%llx ",static_cast<unsigned long long>(rva));
    if(!exec(rva))bad+=std::string(b)+"不在可执行段 ";else if(o==ms::abi::uiTextSet||o==ms::abi::uiTextPopulate){uint32_t w=*reinterpret_cast<const uint32_t*>(image.base+rva);if((w&0xfc000000u)==0x14000000u)bad+=std::string(b)+"是跳转 ";}}
   if(!bad.empty())bootLog(pkg,"uid-hide-disabled","地址检查未通过："+bad);
   else{setEnabled=reinterpret_cast<EnabledFn>(image.base+ms::abi::at(ms::abi::behaviourEnabled));vertexClear=reinterpret_cast<ClearFn>(image.base+ms::abi::at(ms::abi::uiVertexClear));
    bool a=DobbyHook(reinterpret_cast<void*>(image.base+ms::abi::at(ms::abi::uiTextSet)),reinterpret_cast<dobby_dummy_func_t>(onTextSet),reinterpret_cast<dobby_dummy_func_t*>(&textSetOriginal))==0&&textSetOriginal;
    bool b=DobbyHook(reinterpret_cast<void*>(image.base+ms::abi::at(ms::abi::uiTextPopulate)),reinterpret_cast<dobby_dummy_func_t>(onPopulate),reinterpret_cast<dobby_dummy_func_t*>(&populateOriginal))==0&&populateOriginal;
    bootLog(pkg,a||b?"uid-hide":"uid-hide-disabled",std::string("UI.Text.set_text ")+(a?"已挂钩":"挂钩失败")+"，UI.Text.OnPopulateMesh "+(b?"已挂钩":"挂钩失败")+"（按“UID:数字”识别，不改动 UID 本身）");
    if(a||b)std::thread([pkg]{unsigned said=0;for(int i=0;i<90;i++){std::this_thread::sleep_for(std::chrono::seconds(20));unsigned n=uidHidden.load();if(n!=said){said=n;bootLog(pkg,"uid-hide-count","已隐藏 UID 文本 "+std::to_string(n)+" 次");}}}).detach();}}}
 // Offsets of this build not found yet (offsets.hpp pendingRequired): nothing is hooked or called.
 if(*ms::abi::pendingRequired){bootStatus(pkg,"offsets-pending",std::string("此版本还缺偏移：")+ms::abi::pendingRequired);return;}
 ms::Engine engine(image.base);
 bool hasSynthesisIcon=!icon.pixels.empty();
 auto rt=std::make_unique<ms::Runtime>(std::move(engine),pkg,priv,"/storage/emulated/0/Android/media",true,std::move(icon));
 // Publish before Dobby makes Tick executable through its trampoline.
 runtime=std::move(rt);published.store(runtime.get(),std::memory_order_release);
 int result=DobbyInstrument(reinterpret_cast<void*>(image.base+ms::abi::at(ms::abi::tick)),onTick);
 if(result!=0){published.store(nullptr,std::memory_order_release);runtime.reset();throw std::runtime_error("DobbyInstrument 失败："+std::to_string(result));}bootStatus(pkg,"ready","模型运行时已就绪");
 // Camera opacity remains a passthrough until selected in Settings.
 if(ms::abi::found(ms::abi::at(ms::abi::cameraFadeSet))){
  if(!codeMatches(image.base,ms::abi::cameraFadeCheck))bootLog(pkg,"camera-fade-disabled","相机入口校验未通过");
  else if(DobbyHook(reinterpret_cast<void*>(image.base+ms::abi::at(ms::abi::cameraFadeSet)),reinterpret_cast<dobby_dummy_func_t>(onCameraFade),reinterpret_cast<dobby_dummy_func_t*>(&cameraFadeOriginal))!=0||!cameraFadeOriginal)bootLog(pkg,"camera-fade-disabled","相机渐隐挂钩失败");
 }
 // Native HUD button: install the isolated click handler before allowing the HUD hook to create it.
 if(ms::abi::found(ms::abi::at(ms::abi::synthesisHudFrame))){
  bool matched=true;
  for(const auto& check:ms::abi::synthesisChecks)if(!codeMatches(image.base,check))matched=false;
  if(!hasSynthesisIcon)bootLog(pkg,"synthesis-disabled","合成台图标资源不可用");
  else if(!matched)bootLog(pkg,"synthesis-disabled","合成台界面入口校验未通过");
  else if(DobbyHook(reinterpret_cast<void*>(image.base+ms::abi::at(ms::abi::synthesisClick)),reinterpret_cast<dobby_dummy_func_t>(onSynthesisClick),reinterpret_cast<dobby_dummy_func_t*>(&synthesisClickOriginal))!=0||!synthesisClickOriginal)bootLog(pkg,"synthesis-disabled","合成台点击挂钩失败");
  else if(DobbyInstrument(reinterpret_cast<void*>(image.base+ms::abi::at(ms::abi::synthesisHudFrame)),onSynthesisFrame)!=0)bootLog(pkg,"synthesis-disabled","合成台界面挂钩失败");
 }
 // Loading backgrounds: only this build's verified entries; the tiny get_bgImg getter is not patched.
 if(ms::abi::at(ms::abi::loadingStart)<ms::abi::notFound){
  struct UiHook{ms::abi::Offset offset;UiLifeFn replacement;UiLifeFn* original;};
  bool installed=true;size_t hookIndex=0;for(const auto& h:{UiHook{ms::abi::loadingStart,onLoadingStart,&loadingStartOriginal},UiHook{ms::abi::loadingDestroy,onLoadingDestroy,&loadingDestroyOriginal},UiHook{ms::abi::imageEnable,onImageEnable,&imageEnableOriginal},UiHook{ms::abi::imageDisable,onImageDisable,&imageDisableOriginal}}){
   if(!codeMatches(image.base,ms::abi::loadingChecks[hookIndex++])){installed=false;bootLog(pkg,"loading-image-hook-error","加载界面入口代码不符");continue;}
   auto address=image.base+ms::abi::at(h.offset);if(DobbyHook(reinterpret_cast<void*>(address),reinterpret_cast<dobby_dummy_func_t>(h.replacement),reinterpret_cast<dobby_dummy_func_t*>(h.original))!=0||!*h.original){installed=false;bootLog(pkg,"loading-image-hook-error","加载图片界面事件挂钩失败");}
  }
  if(!codeMatches(image.base,ms::abi::loadingChecks[4])||DobbyHook(reinterpret_cast<void*>(image.base+ms::abi::at(ms::abi::loadingRender)),reinterpret_cast<dobby_dummy_func_t>(onLoadingRender),reinterpret_cast<dobby_dummy_func_t*>(&loadingRenderOriginal))!=0||!loadingRenderOriginal){installed=false;bootLog(pkg,"loading-image-hook-error","加载界面渲染事件挂钩失败");}
  if(installed)bootLog(pkg,"loading-image-hook","加载界面事件已安装");}
 {const UiLifeFn hooks[]={onProfileInit<0>,onProfileInit<1>};
  for(size_t i=0;i<std::size(ms::abi::profileChecks);i++){
   const auto& check=ms::abi::profileChecks[i];
   if(!codeMatches(image.base,check)||DobbyHook(reinterpret_cast<void*>(image.base+ms::abi::at(check.rva)),reinterpret_cast<dobby_dummy_func_t>(hooks[i]),reinterpret_cast<dobby_dummy_func_t*>(&profileOriginal[i]))!=0||!profileOriginal[i])
    bootLog(pkg,"profile-image-hook-error","个人资料页入口 "+std::to_string(i+1)+" 挂钩失败");
  }}
 if(!codeMatches(image.base,ms::abi::loginSceneCheck)||DobbyHook(reinterpret_cast<void*>(image.base+ms::abi::at(ms::abi::loginSceneUpdate)),reinterpret_cast<dobby_dummy_func_t>(onLoginSceneUpdate),reinterpret_cast<dobby_dummy_func_t*>(&loginSceneOriginal))!=0||!loginSceneOriginal)
  bootLog(pkg,"login-door-hook-error","登录场景入口挂钩失败");
 else bootLog(pkg,"login-door-hook","已安装登录场景更新入口");
 // Replacement at the hand-off; without it the scan still replaces, just not before activation.
 {std::string bad;for(auto& c:ms::abi::handoffChecks)if(!codeMatches(image.base,c)){char b[24];std::snprintf(b,sizeof(b),"0x%llx ",static_cast<unsigned long long>(ms::abi::at(c.rva)));bad+=b;}
  if(!bad.empty())bootLog(pkg,"spawn-hook-disabled","代码不符："+bad);
  else if(DobbyHook(reinterpret_cast<void*>(image.base+ms::abi::at(ms::abi::receive)),reinterpret_cast<dobby_dummy_func_t>(onReceive),reinterpret_cast<dobby_dummy_func_t*>(&receiveOriginal))!=0||!receiveOriginal)bootLog(pkg,"spawn-hook-disabled","DobbyHook 失败");
  else bootLog(pkg,"spawn-hook","已安装");}
 // Mesh + bone binding: each entry is hooked only when its own code bytes match.
 for(size_t i=0;i<std::size(ms::abi::bindChecks);i++){auto& c=ms::abi::bindChecks[i];const bool lod=i==0;const char* what=lod?"lod-bind-hook":"mesh-bones-hook";
  if(!ms::abi::found(ms::abi::at(c.rva))){bootLog(pkg,std::string(what)+"-disabled","本版本尚未找到偏移");continue;}
  if(!codeMatches(image.base,c)){bootLog(pkg,std::string(what)+"-disabled","代码不符");continue;}
  auto replacement=lod?reinterpret_cast<dobby_dummy_func_t>(onLodBind):reinterpret_cast<dobby_dummy_func_t>(onMeshBones);auto* original=reinterpret_cast<dobby_dummy_func_t*>(lod?&lodBindOriginal:&meshBonesOriginal);
  if(DobbyHook(reinterpret_cast<void*>(image.base+ms::abi::at(c.rva)),replacement,original)!=0||!*original)bootLog(pkg,std::string(what)+"-disabled","DobbyHook 失败");else bootLog(pkg,what,"已安装");}
 }catch(const std::exception& e){bootStatus(pkg,"error",e.what());}}).detach();
 }catch(const std::exception& e){exception(env,e);} }
// The converter's 3DMigoto backend: what the INI draws (logic_import.hpp drawsJson), UTF-8 JSON in and out.
extern "C" JNIEXPORT jbyteArray JNICALL Java_com_gibox_tool_NativeBridge_drawsUtf8(JNIEnv* env,jclass,jbyteArray input){try{ms::require(input!=nullptr,"绘制请求为空");auto n=env->GetArrayLength(input);ms::require(n>0&&n<=16*1024*1024,"绘制请求大小无效");
 std::string request(size_t(n),'\0');env->GetByteArrayRegion(input,0,n,reinterpret_cast<jbyte*>(request.data()));if(env->ExceptionCheck())return nullptr;auto out=ms::drawsJson(request);
 auto a=env->NewByteArray(jsize(out.size()));if(!a)return nullptr;env->SetByteArrayRegion(a,0,jsize(out.size()),reinterpret_cast<const jbyte*>(out.data()));return a;}catch(const std::exception& e){exception(env,e);return nullptr;}}
// The converter's Present rehearsal (logic_import.hpp): UTF-8 JSON in, UTF-8 JSON out.
extern "C" JNIEXPORT jbyteArray JNICALL Java_com_gibox_tool_NativeBridge_rehearseUtf8(JNIEnv* env,jclass,jbyteArray input){try{ms::require(input!=nullptr,"预演请求为空");auto n=env->GetArrayLength(input);ms::require(n>0&&n<=16*1024*1024,"预演请求大小无效");
 std::string request(size_t(n),'\0');env->GetByteArrayRegion(input,0,n,reinterpret_cast<jbyte*>(request.data()));if(env->ExceptionCheck())return nullptr;auto out=ms::rehearseJson(request);
 auto a=env->NewByteArray(jsize(out.size()));if(!a)return nullptr;env->SetByteArrayRegion(a,0,jsize(out.size()),reinterpret_cast<const jbyte*>(out.data()));return a;}catch(const std::exception& e){exception(env,e);return nullptr;}}
static jbyteArray decodeDdsPayload(JNIEnv* env,jbyteArray input,bool model,bool linear,ms::TextureColor color){try{
 ms::require(input!=nullptr,"DDS 数据为空");const auto n=env->GetArrayLength(input);ms::require(n>=128&&n<=256*1024*1024,"DDS input size");
 ms::Bytes bytes(n);env->GetByteArrayRegion(input,0,n,reinterpret_cast<jbyte*>(bytes.data()));if(env->ExceptionCheck())return nullptr;
 auto t=model?ms::decodeModelDds(bytes,linear,color):ms::shrinkTexture(ms::decodeDds(bytes),1024);
 ms::Bytes header(model?16:8);ms::put32(header.data(),t.w);ms::put32(header.data()+4,t.h);
 if(model){ms::put32(header.data()+8,t.mips);ms::put32(header.data()+12,unsigned(t.color));}
 auto out=env->NewByteArray(jsize(header.size()+t.pixels.size()));if(!out)return nullptr;
 env->SetByteArrayRegion(out,0,jsize(header.size()),reinterpret_cast<const jbyte*>(header.data()));
 env->SetByteArrayRegion(out,jsize(header.size()),jsize(t.pixels.size()),reinterpret_cast<const jbyte*>(t.pixels.data()));
 return out;
 }catch(const std::exception& e){exception(env,e);return nullptr;}}
extern "C" JNIEXPORT jbyteArray JNICALL Java_com_gibox_tool_NativeBridge_decodeDds(JNIEnv* env,jclass,jbyteArray input){return decodeDdsPayload(env,input,false,false,ms::TextureColor::Role);}
extern "C" JNIEXPORT jbyteArray JNICALL Java_com_gibox_tool_NativeBridge_decodeModelDds(JNIEnv* env,jclass,jbyteArray input,jboolean linear,jint color){
 return decodeDdsPayload(env,input,true,linear,static_cast<ms::TextureColor>(std::clamp(color,0,2)));
}
static jbyteArray gpuTexturePayload(JNIEnv* env,const ms::Texture& packed){
 const uint32_t values[]={packed.w,packed.h,packed.mips,unsigned(packed.color),unsigned(packed.storage)};
 std::array<uint8_t,20> header{};for(size_t i=0;i<std::size(values);i++){ms::put32(header.data()+4*i,values[i]);}
 auto out=env->NewByteArray(jsize(header.size()+packed.pixels.size()));if(!out)return nullptr;
 env->SetByteArrayRegion(out,0,jsize(header.size()),reinterpret_cast<const jbyte*>(header.data()));
 env->SetByteArrayRegion(out,jsize(header.size()),jsize(packed.pixels.size()),reinterpret_cast<const jbyte*>(packed.pixels.data()));
 return out;
}
extern "C" JNIEXPORT jbyteArray JNICALL Java_com_gibox_tool_NativeBridge_packDdsBlocks(JNIEnv* env,jclass,jbyteArray input){try{
 ms::require(input!=nullptr,"DDS 数据为空");const auto n=env->GetArrayLength(input);
 ms::require(n>=128&&n<=256*1024*1024,"DDS input size");
 ms::Bytes data(n);env->GetByteArrayRegion(input,0,n,reinterpret_cast<jbyte*>(data.data()));
 if(env->ExceptionCheck())return nullptr;
 auto packed=ms::packBlockDds(data);if(!packed)return nullptr;
 return gpuTexturePayload(env,*packed);
 }catch(const std::exception& e){exception(env,e);return nullptr;}}
extern "C" JNIEXPORT jbyteArray JNICALL Java_com_gibox_tool_NativeBridge_encodeGpuTexture(
 JNIEnv* env,jclass,jbyteArray input,jboolean dds,jboolean linear,jint color,jint role,jboolean flip,jboolean circle,jfloat aspect,jint fit){try{
 if(started.load(std::memory_order_acquire))return nullptr;
 ms::require(input&&color>=0&&color<=2&&role>=0&&role<=3&&std::isfinite(aspect)&&
             (aspect==0||(aspect>=.25f&&aspect<=4.f))&&fit>=-1&&fit<=2,"GPU 贴图转换参数无效");
 const auto n=env->GetArrayLength(input);
 ms::require(n>=8&&n<=(256<<20)+8,"GPU 贴图输入大小无效");
 ms::Bytes data(n);env->GetByteArrayRegion(input,0,n,reinterpret_cast<jbyte*>(data.data()));
 if(env->ExceptionCheck())return nullptr;
 const auto colorSpace=ms::TextureColor(color);
 const auto use=ms::TextureUse(role);
 std::optional<ms::Texture> pixels;
 if(dds){pixels=ms::decodeGpuDds(data,colorSpace);}
 else{
  auto w=ms::u32(data.data()),h=ms::u32(data.data()+4);
  ms::require(w&&h&&w<=8192&&h<=8192,"GPU RGBA 尺寸无效");
  if(data.size()==8+4ull*w*h){
   data.erase(data.begin(),data.begin()+8);
   pixels=ms::Texture{w,h,std::move(data),1,colorSpace};
   if(use!=ms::TextureUse::Exact){ms::buildTextureMips(*pixels,linear);}
  }else{
   ms::require(data.size()>=16&&w<=1024&&h<=1024,"GPU 模型贴图尺寸无效");
   const auto mips=ms::u32(data.data()+8);
   ms::require(mips&&mips<=ms::textureMipCount(w,h)&&data.size()==16+ms::textureBytes(w,h,mips),"GPU 模型贴图 mipmap 数据无效");
   data.erase(data.begin(),data.begin()+16);
   pixels=ms::Texture{w,h,std::move(data),mips,colorSpace};
  }
 }
 if(!pixels)return nullptr;
 auto result=ms::encodeAstc(std::move(*pixels),linear,use,flip,circle,aspect,fit);
 return result?gpuTexturePayload(env,*result):nullptr;
 }catch(const std::exception& e){exception(env,e);return nullptr;}}
