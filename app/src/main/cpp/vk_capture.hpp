#pragma once
// Index buffers as the game uploads them through Vulkan, hashed the way 3DMigoto hashes a D3D11 buffer (0.7.56): a
// read-only diagnostic, off by default (control.json textureMods.ibHash, read once at start). It answers one question:
// are this build's index buffers byte for byte the PC ones, so that a GIMI hash such as "hash = 773fbe7b" can be
// recomputed on Android? Nothing here changes what the game draws.
//
// 3DMigoto (XXMI-Libs-Package a7847eae, DirectX11/HackerDevice.cpp CreateBuffer):
//   hash = data_hash = crc32c_hw(0, pInitialData->pSysMem, pDesc->ByteWidth);
//   hash = crc32c_hw(hash, pDesc, sizeof(D3D11_BUFFER_DESC));
// crc32c_hw (util.h) is crc32c_append (crc32c-hw-1.0.5): CRC-32C, the seed and the result inverted, so appending
// continues the same CRC. The PC desc is not stored anywhere on Android; the 0.7.57 device capture solved it from the
// rule hashes of two mods: ByteWidth = the data's size, Usage DEFAULT, BindFlags INDEX_BUFFER | SHADER_RESOURCE |
// UNORDERED_ACCESS (0x8A, Linnea: head/body/dress, bangs, eyes, book, crystal) or INDEX_BUFFER alone (0x2, the
// Traveler), CPU access, misc flags and stride 0. Both are hashed, IMMUTABLE too, for the data as uploaded, widened from
// 16 to 32 bit, or narrowed from 32 to 16 bit.
//
// Modes (1.0.3, control.json textureMods.hashMode, read at the game's start), after XXMI's normal play and its hunting /
// frame analysis: "match" hashes each upload once, as uploaded (every hash this device ever tied to a PC one was that
// form), and checks it against the mods' rules; "collect" also ties every shown mesh (characters, NPCs, monsters) to
// its upload for hash-map.json; "full" is the old diagnostic: every form, ib-hashes.txt, per-mesh candidate lines.
// The optional draw probe watches a set of hashes against the same uploads without enabling mesh collection.
#include <algorithm>
#include <initializer_list>
#include <iterator>
#include <array>
#include <chrono>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <deque>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#if defined(__aarch64__)
#include <arm_acle.h>
#include <sys/auxv.h>
#endif

namespace ms::vkcap {
enum class Mode {Off=0,Match=1,Collect=2,Full=3};
// hashMode when given; else the switches of 1.0.2 and earlier: capture -> collect, ibHash -> match.
inline Mode modeFrom(const std::string& mode,bool ibHash,bool capture){
 if(mode=="off"){return Mode::Off;}if(mode=="match"){return Mode::Match;}if(mode=="collect"){return Mode::Collect;}if(mode=="full"){return Mode::Full;}
 return capture?Mode::Collect:ibHash?Mode::Match:Mode::Off;}
inline const char* modeName(Mode m){return m==Mode::Match?"匹配":m==Mode::Collect?"采集":m==Mode::Full?"完整诊断":"关闭";}
inline std::optional<uint32_t> drawHash(const std::string& value){
 if(value.size()!=8)return std::nullopt;
 uint32_t hash=0;auto r=std::from_chars(value.data(),value.data()+value.size(),hash,16);
 if(r.ec!=std::errc{}||r.ptr!=value.data()+value.size())return std::nullopt;
 return hash;
}
inline const std::array<uint32_t,256>& crcTable(){static const auto table=[]{std::array<uint32_t,256> t{};
  for(uint32_t i=0;i<256;i++){uint32_t c=i;for(int k=0;k<8;k++)c=(c&1)?(c>>1)^0x82F63B78u:c>>1;t[i]=c;}return t;}();return table;}
#if defined(__aarch64__)
__attribute__((target("crc"))) inline uint32_t crcArm(uint32_t c,const uint8_t* p,size_t n){
 for(;n&&(reinterpret_cast<uintptr_t>(p)&7);n--)c=__crc32cb(c,*p++);
 for(;n>=8;n-=8,p+=8){uint64_t v;std::memcpy(&v,p,8);c=__crc32cd(c,v);}
 for(;n;n--)c=__crc32cb(c,*p++);return c;}
inline bool crcHardware(){static const bool on=(getauxval(AT_HWCAP)&(1ul<<7))!=0;return on;}   // HWCAP_CRC32
#endif
// crc32c_append: crc32c(crc32c(0,a),b) is the CRC of a followed by b.
inline uint32_t crc32c(uint32_t seed,const void* data,size_t n){auto* p=static_cast<const uint8_t*>(data);uint32_t c=~seed;
#if defined(__aarch64__)
 if(crcHardware())return ~crcArm(c,p,n);
#endif
 auto& t=crcTable();for(size_t i=0;i<n;i++)c=t[(c^p[i])&0xff]^(c>>8);return ~c;}

// XXMI ResourceHash.cpp: the data CRC seeds the 44-byte Texture2D
// descriptor. Only compare byte-identical, single-layer sampled formats.
inline uint32_t pcTextureHash(uint32_t data,uint32_t width,uint32_t height,uint32_t mips,uint32_t dxgi,uint32_t usage){
 const uint32_t desc[]={width,height,mips,1,dxgi,1,0,usage,8,0,0};
 return crc32c(data,desc,sizeof(desc));
}
// Concatenate CRC32C ranges without retaining staging memory or image pixels.
inline uint32_t joinImageCrc(uint32_t left,uint32_t right,uint32_t bytes){
 using Matrix=std::array<uint32_t,32>;
 const auto apply=[](const Matrix& m,uint32_t v){
  uint32_t r=0;
  for(unsigned i=0;v;++i,v>>=1)if(v&1)r^=m[i];
  return r;
 };
 static const auto shift=[&]{
  std::array<Matrix,32> table{};
  for(unsigned i=0;i<32;i++){
   uint32_t v=1u<<i;
   for(unsigned b=0;b<8;b++)v=(v>>1)^((v&1)?0x82f63b78u:0u);
   table[0][i]=v;
  }
  for(unsigned n=1;n<32;n++)for(unsigned i=0;i<32;i++)table[n][i]=apply(table[n-1],table[n-1][i]);
  return table;
 }();
 for(unsigned i=0;bytes;++i,bytes>>=1)if(bytes&1)left=apply(shift[i],left);
 return left^right;
}

struct D3D11BufferDesc {uint32_t byteWidth=0,usage=0,bindFlags=0,cpuAccessFlags=0,miscFlags=0,structureByteStride=0;};
static_assert(sizeof(D3D11BufferDesc)==24,"D3D11_BUFFER_DESC is 24 bytes");
// variant = format * 4 + kind; format: 0 as uploaded, 1 widened 16->32 bit, 2 narrowed 32->16 bit; kind: 0 the data
// alone (3DMigoto's data_hash), 1 DEFAULT + INDEX_BUFFER, 2 DEFAULT + INDEX_BUFFER | SHADER_RESOURCE | UNORDERED_ACCESS,
// 3 IMMUTABLE + INDEX_BUFFER.
struct Hash {uint32_t value=0;uint8_t variant=0;};
inline std::string variantName(uint8_t v){static const char* formats[]={"as uploaded","16-bit widened to 32-bit","32-bit narrowed to 16-bit"};
 static const char* kinds[]={"data only","desc DEFAULT, Bind=IB","desc DEFAULT, Bind=IB|SRV|UAV","desc IMMUTABLE, Bind=IB"};
 return std::string(formats[(v>>2)%3])+", "+kinds[v&3];}
inline void hashVariants(uint32_t data,size_t n,uint8_t format,std::vector<Hash>& out){out.push_back({data,uint8_t(format*4)});
 const uint32_t kinds[3][2]={{0,0x2},{0,0x8A},{1,0x2}};   // Usage, BindFlags
 for(uint8_t k=0;k<3;k++){D3D11BufferDesc d;d.byteWidth=uint32_t(n);d.usage=kinds[k][0];d.bindFlags=kinds[k][1];out.push_back({crc32c(data,&d,sizeof d),uint8_t(format*4+k+1)});}}
inline void hashFormat(const uint8_t* p,size_t n,uint8_t format,std::vector<Hash>& out){hashVariants(crc32c(0,p,n),n,format,out);}
inline uint32_t pcVertexHash(uint32_t data,uint32_t bytes){
 D3D11BufferDesc desc;desc.byteWidth=bytes;desc.bindFlags=0x1; // DEFAULT + VERTEX_BUFFER, verified for both GIMI skin streams
 return crc32c(data,&desc,sizeof(desc));
}
template<class From,class To>
inline void indexWidthHashes(const uint8_t* p,size_t n,uint8_t format,std::vector<Hash>& out){
 std::array<To,1024> converted;uint32_t crc=0;const size_t count=n/sizeof(From);
 for(size_t at=0;at<count;at+=converted.size()){
  const auto batch=std::min(converted.size(),count-at);
  for(size_t i=0;i<batch;i++){
   From v;std::memcpy(&v,p+(at+i)*sizeof(From),sizeof v);
   if constexpr(sizeof(From)>sizeof(To)){if(v>0xffff)return;}
   converted[i]=To(v);
  }
  crc=crc32c(crc,converted.data(),batch*sizeof(To));
 }
 hashVariants(crc,count*sizeof(To),format,out);
}
inline std::vector<Hash> ibHashes(const uint8_t* p,size_t n){std::vector<Hash> out;hashFormat(p,n,0,out);
 if(n%2==0)indexWidthHashes<uint16_t,uint32_t>(p,n,1,out);
 if(n%4==0)indexWidthHashes<uint32_t,uint16_t>(p,n,2,out);
 return out;}

// One index upload: where it came from, its hashes and enough of its content to compare by hand.
struct Blob {uint64_t seq=0,buffer=0,offset=0;uint32_t bytes=0;std::string via;std::vector<Hash> hashes;std::vector<uint16_t> head16;uint32_t max16=0,max32=0;};
struct Stats {uint64_t uploads=0,bytes=0,copies=0,mappedBinds=0,notMapped=0,outOfRange=0,tooLarge=0,dropped=0,resolved=0,wrapped=0,indexedDraws=0,drawProbeUploads=0;bool installed=false;std::string error;};
struct Copy {uint64_t srcOffset=0,dstOffset=0,size=0;};   // VkBufferCopy
struct Draw {
 uint64_t upload=0,buffer=0,uploadOffset=0,bindOffset=0;
 uint32_t first=0,relativeFirst=0,count=0,instances=0,firstInstance=0;
 int32_t baseVertex=0;uint32_t indexBits=0,hash=0;
};
struct DrawStats {uint32_t hash=0;uint64_t uploads=0;size_t draws=0;};
struct SkinHit {
 unsigned profile=~0u,slot=0;uint32_t first=0,count=0;
 std::optional<uint32_t> iniHash{};
 explicit operator bool()const{return profile!=~0u;}
};
struct SkinRoute {uint32_t hash=0,total=0;unsigned profile=0;std::vector<std::pair<uint32_t,uint32_t>> ranges;bool pcRule=false;};
struct IniSkinRule {unsigned profile=0,slot=0;int64_t first=-1,count=-1;};
enum class ResourceKind : uint8_t {Index,Vertex,Texture,Shader,Constant,Storage,Total};
struct ResourceSlot {
 ResourceKind kind;uint32_t set=0,binding=0,element=0;
 bool operator==(const ResourceSlot& other)const{return std::tie(kind,set,binding,element)==std::tie(other.kind,other.set,other.binding,other.element);}
 bool operator<(const ResourceSlot& other)const{return std::tie(kind,set,binding,element)<std::tie(other.kind,other.set,other.binding,other.element);}
};
struct ResourceMatch {ResourceSlot slot;uint32_t hash;std::optional<uint32_t> raw{};};
struct ObservationIdentity {
 ResourceMatch resource;
 uint64_t handle=0,generation=0,offset=0,view=0,viewGeneration=0,set=0,setGeneration=0,upload=0;
 unsigned mip=0,layer=0;
};
struct IndexIdentity {uint32_t hash,first,total;bool observable=true;uint64_t upload=0;std::optional<uint32_t> raw{};};
struct NativeIndirectDraw {
 enum Entry {None,Indirect,Count,CountKHR} entry=None;
 uint64_t arguments=0,offset=0,countBuffer=0,countOffset=0;
 uint32_t drawCount=0,stride=0;
};
struct NativeMultiDraw {
 // Driver consumes these arrays during the hooked call. A replay never outlives that call.
 const void* ranges=nullptr;
 const int32_t* vertexOffset=nullptr;
 uint32_t drawCount=0,stride=0;
 bool active=false;
};
struct RenderDraw {
 bool indexed=false;
 uint32_t count=0,instances=0,first=0,firstInstance=0;
 int32_t baseVertex=0;
 std::vector<IndexIdentity> indices{};
 NativeIndirectDraw indirect{};
 NativeMultiDraw multi{};
 bool indirectCall()const{return indirect.entry!=NativeIndirectDraw::None;}
 bool opaque()const{return indirectCall()||multi.active;}
 bool hasWork()const{return indirectCall()?indirect.drawCount!=0:instances&&(multi.active?multi.drawCount:count);}
};
struct ResourceRule {IniSkinRule draw;std::vector<ResourceMatch> all;};
enum UiTexture : unsigned {AvatarTexture=1,NamecardTexture=2,LoadingTexture=4};
using Profiles=std::set<unsigned>;
struct SkinFrameSelection {
 uint64_t version=0;
 std::vector<unsigned> profiles;
 unsigned resolve(unsigned profile)const{return profile<profiles.size()?profiles[profile]:profile;}
};
struct Registration {
 std::vector<std::string> skinMods,renderMods;
 std::unordered_map<uint32_t,SkinRoute> skinRoutes;
 std::unordered_map<uint32_t,std::vector<IniSkinRule>> iniSkinRules;
 std::map<uint32_t,Profiles> renderIndexPrograms;
 std::map<uint32_t,uint32_t> renderIndexLengths;
 std::vector<ResourceRule> resourceRules;
 bool renderResourceContexts=false,logicResources=false;
};
struct ResourceSample {ResourceMatch identity;bool compute=false;uint64_t pass=0;uint32_t first=0,count=0;};
struct ResourceBinding {ResourceKind kind;uint64_t handle=0,offset=0,size=~0ull,generation=0;};
struct SampledShape {
 uint32_t width,height,layers,mips;uint64_t generation;
 uint32_t dimensions=2,depth=1,samples=0,format=0,usage=0;
 bool texture2DView=true;
};
struct BufferShape {uint64_t bytes;uint32_t usage;};
struct SkinInputIdentity {
 uint64_t generation=0,revision=0,bytes=0;
 std::optional<uint32_t> hash;
 uint64_t offset=0;
 bool operator==(const SkinInputIdentity& rhs)const{
  return generation==rhs.generation&&revision==rhs.revision&&bytes==rhs.bytes&&hash==rhs.hash&&offset==rhs.offset;
 }
};
struct ImageCopy {uint64_t offset;uint32_t rowLength,mip,layer,width,height;bool whole;
 uint32_t x=0,y=0,layerStrideRows=0,layerIndex=0;bool rectangle=false;};
inline std::string resourceSlotName(const ResourceSlot& s){
 switch(s.kind){
  case ResourceKind::Index:return "ib";
  case ResourceKind::Vertex:return "vb"+std::to_string(s.binding);
  case ResourceKind::Shader:switch(s.binding){case 1:return "vs";case 2:return "hs";case 4:return "ds";case 8:return "gs";case 16:return "ps";case 32:return "cs";default:return "shader";}
  default:return std::string(s.kind==ResourceKind::Texture?"tex":s.kind==ResourceKind::Constant?"cb":"sb")+
                 std::to_string(s.set)+"."+std::to_string(s.binding)+(s.element?"."+std::to_string(s.element):"");
 }
}
inline std::optional<std::vector<ResourceMatch>> resourceMatches(std::string_view text){
 auto trim=[](std::string_view s){auto a=s.find_first_not_of(" \t");return a==s.npos?std::string_view{}:s.substr(a,s.find_last_not_of(" \t")-a+1);};
 auto number=[](std::string_view s,unsigned& n){if(s.empty())return false;auto p=std::from_chars(s.data(),s.data()+s.size(),n);return p.ec==std::errc{}&&p.ptr==s.data()+s.size();};
 std::vector<ResourceMatch> out;std::set<ResourceSlot> seen;
 while(!text.empty()&&out.size()<8){
  auto comma=text.find(',');auto item=trim(text.substr(0,comma));auto colon=item.find(':');
  if(colon==item.npos)return std::nullopt;
  auto key=trim(item.substr(0,colon));auto hash=drawHash(std::string(trim(item.substr(colon+1))));if(!hash)return std::nullopt;
  ResourceSlot s{ResourceKind::Index};
  if(key!="ib"){
   constexpr std::string_view names[]={"vs","hs","ds","gs","ps","cs"};
   const auto stage=std::find(std::begin(names),std::end(names),key);
   if(stage!=std::end(names)){s.kind=ResourceKind::Shader;s.binding=1u<<(stage-names);}
   else if(key.substr(0,2)=="vb"){
    s.kind=ResourceKind::Vertex;if(!number(key.substr(2),s.binding)||s.binding>=32)return std::nullopt;
   }else{
    auto prefix=key.substr(0,3);size_t width=2;
    if(prefix=="tex"){s.kind=ResourceKind::Texture;width=3;}
    else if(key.substr(0,2)=="cb")s.kind=ResourceKind::Constant;
    else if(key.substr(0,2)=="sb")s.kind=ResourceKind::Storage;
    else return std::nullopt;
    auto fields=key.substr(width);auto dot=fields.find('.');if(dot==fields.npos||!number(fields.substr(0,dot),s.set)||s.set>=8)return std::nullopt;
    fields.remove_prefix(dot+1);dot=fields.find('.');
    if(!number(fields.substr(0,dot),s.binding)||s.binding>=4096)return std::nullopt;
    if(dot!=fields.npos&&(!number(fields.substr(dot+1),s.element)||s.element>=1024))return std::nullopt;
   }
  }
  if(!seen.insert(s).second)return std::nullopt;
  out.push_back({s,*hash});
  if(comma==text.npos)return out;
  text.remove_prefix(comma+1);
 }
 return std::nullopt;
}
struct SkinLayoutMiss {unsigned profile;uintptr_t pipeline;std::string details;};
struct EvidenceBinding {
 ResourceSlot slot;ResourceBinding resource;
 std::optional<uint32_t> hash;
 std::vector<std::optional<uint32_t>> words;
 uint64_t writer=0;
};
struct EvidenceWindow {std::string label;uint64_t startUs,endUs;};
struct EvidenceCall {
 enum Kind {Draw,DrawIndexed,DrawIndirect,DrawIndexedIndirect,Dispatch,DispatchIndirect,DrawMulti,DrawMultiIndexed} kind;
 uint64_t command=0,pipeline=0,atUs=0;
 std::array<uint64_t,6> arguments{};
 uint32_t indirectEntry=0;
 std::shared_ptr<const EvidenceWindow> window;
 std::vector<EvidenceBinding> bindings;
};
struct ShaderDrawSample {
 std::string mod,entry;
 SkinHit draw;
 std::vector<int32_t> colorFormats;
 uint32_t subpass=0,setCount=0;
 std::shared_ptr<const std::vector<uint32_t>> fragment;
 std::string vertexEntry;
 std::shared_ptr<const std::vector<uint32_t>> vertex;
 std::string computeEntry{};
 std::shared_ptr<const std::vector<uint32_t>> compute{};
 std::optional<EvidenceCall> evidence{};
};
enum class SkinMiss : unsigned {DrawRange,Ambiguous,Graphics,SkinOutput,Bones,Resources,Pose,VertexBindings,Material,ComputeDescriptors,Logic,PoseOrder,InputEvidence,PaletteLayout,Total};
enum class SkinOrder : unsigned {Ready,Recording,Previous,SubmitContext,HostAccess,MissingWriter,Overwritten,Identity,BranchEffects,Coverage,Total};
enum class SkinBranch : unsigned {IniParams,ImageCopy,BufferCopy,Clear,Output,Compute,TexFx,Total};
inline constexpr const char* skinBranchNames[]={"customshader_iniparams","image_copy","buffer_copy","clear","attachment_binding","customshader_compute","texfx_layers"};
static_assert(std::size(skinBranchNames)==unsigned(SkinBranch::Total));
constexpr unsigned skinBranchBit(SkinBranch effect){return 1u<<unsigned(effect);}
enum class SkinPhase : unsigned {Index,Textures,Association,Pose,FirstDraw,Total};
using SkinChoices=std::map<std::string,std::map<std::string,int>>;
using SkinChoiceEdits=std::map<std::string,std::map<std::string,uint64_t>>;
struct SkinChoiceSnapshot {
 SkinChoices values;
 SkinChoiceEdits edits;
 uint64_t edit(const std::string& mod,const std::string& var)const{
  const auto model=edits.find(mod);
  if(model==edits.end())return 0;
  const auto value=model->second.find(var);
  return value==model->second.end()?0:value->second;
 }
};
template<class Json>
SkinChoiceEdits skinChoiceEditsOf(const Json& doc){
 SkinChoiceEdits edits;
 for(const auto& [mod,vars]:doc.at("variableEdits").object){
  for(const auto& [var,rev]:vars.object){
   if(rev.type==Json::Number&&rev.number>0&&rev.number<=9007199254740991.&&std::floor(rev.number)==rev.number){
    edits[mod][var]=uint64_t(rev.number);
   }
  }
 }
 return edits;
}
struct LogicPersist {std::string main;std::map<std::string,float> values;std::map<std::string,uint64_t> appEdits{};std::string trace{};};
struct SkinKey {std::string mod,section;size_t file=0;int select=-1,hold=0;bool back=false;};
struct LogicKeyState {std::string name;int current=-1;bool active=false,matches=false;size_t file=0;};
struct ModelLogicStatus {std::vector<LogicKeyState> keys;std::map<std::string,int> variables;};
inline constexpr uint32_t paimonBodyHash=0x5b4cdc9cu;
// A narrow test route. Do not allow a partial match (instances, index format, range or base vertex).
inline int paimonTintPart(uint32_t hash,uint64_t uploadBytes,uint32_t first,uint32_t count,uint32_t width,uint32_t instances,int32_t baseVertex,uint32_t firstInstance){
 if(hash!=paimonBodyHash||uploadBytes!=61224||width!=2||instances!=1||baseVertex||firstInstance)return -1;
 return first==0&&count==26226?0:first==26226&&count==4386?1:-1;
}
// SPIR-V OpName and OpDecorate suffice for this deliberately narrow prototype. A shader stripped of names,
// using decoration groups or containing an unexpected binding does not prove this target.
inline std::optional<ResourceSlot> namedTextureSlot(const uint32_t* code,size_t words,std::initializer_list<const char*> names){
 if(!code||words<5||words>(1u<<18)||code[0]!=0x07230203u)return std::nullopt;
 uint32_t id=0;
 for(size_t i=5;i<words;){size_t n=code[i]>>16;if(!n||n>words-i)return std::nullopt;
  if((code[i]&0xffff)==5&&n>=3)for(const auto* name:names){
   const size_t length=std::strlen(name)+1;
   if((n-2)*4>=length&&!std::memcmp(code+i+2,name,length)){
    if(!code[i+1]||(id&&id!=code[i+1]))return std::nullopt;
    id=code[i+1];break;
   }
  }
  i+=n;}
 if(!id)return std::nullopt;
 std::optional<uint32_t> set,binding;
 for(size_t i=5;i<words;){size_t n=code[i]>>16;
  if((code[i]&0xffff)==71&&n==4&&code[i+1]==id){
   if(code[i+2]==34){if(set&&*set!=code[i+3])return std::nullopt;set=code[i+3];}
   if(code[i+2]==33){if(binding&&*binding!=code[i+3])return std::nullopt;binding=code[i+3];}}
  i+=n;}
 if(!set||!binding||*set>=8)return {};
 return ResourceSlot{ResourceKind::Texture,*set,*binding};
}
inline bool mainTextureBinding(const uint32_t* code,size_t words){
 const auto slot=namedTextureSlot(code,words,{"_MainTex"});
 return slot&&slot->set==0&&slot->binding==0;
}
using MaterialTextureSlots=std::array<std::optional<ResourceSlot>,4>;
inline MaterialTextureSlots materialTextureSlots(const uint32_t* code,size_t words){
 return {namedTextureSlot(code,words,{"_MainTex"}),
         namedTextureSlot(code,words,{"_LightMapTex","_LightMap","_LightmapTex","_Lightmap"}),
         namedTextureSlot(code,words,{"_BumpMap","_NormalMap","_BaseNormalMap","_NormalTex"}),
         namedTextureSlot(code,words,{"_ShadowRamp","_ShadowRampTex","_RampTex"})};
}

// The buffers, memory bindings and host mappings needed to find index data in CPU memory: a staging buffer copied
// into an index buffer (read when the copy is recorded), or an index buffer in mapped memory (read at its first bind).
struct RenderPerf {
 using Clock=std::chrono::steady_clock;
 enum Time { Resources,Ini,Plan,LockWait,LockHeld,Unity,Submit,MappedCompare,TimeCount };
 enum Count { CrcCalls,CrcBytes,CrcNs,MappedEqual,MappedResourceEqual,MappedCompareBytes,SkinHit,SkinMiss,SkinUnmatched,
              DrawHit,DrawMiss,DrawBinding,DrawContent,DrawOverflow,CountCount };
 std::atomic<bool> enabled{false};
 std::array<std::atomic<uint64_t>,CountCount> counts{};
 std::array<std::atomic<uint64_t>,TimeCount> samples{},times{};
 std::array<std::atomic<uint64_t>,513> frames{};
 std::atomic<uint64_t> previousPresent{0},frameNs{0};
 static uint64_t nanos(){return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();}
 void count(Count id,uint64_t value=1){
  if(enabled.load(std::memory_order_relaxed)){counts[id].fetch_add(value,std::memory_order_relaxed);}
 }
 bool sample(Time id)const{
  static thread_local std::array<unsigned,TimeCount> sequence{};
  return enabled.load(std::memory_order_relaxed)&&(!(sequence[id]++&63u)||id==Unity);
 }
 void duration(Time id,uint64_t ns){
  samples[id].fetch_add(1,std::memory_order_relaxed);times[id].fetch_add(ns,std::memory_order_relaxed);
 }
 struct Scope {
  RenderPerf& perf;Time id;uint64_t start;
  Scope(RenderPerf& p,Time i):perf(p),id(i),start(p.sample(i)?nanos():0){}
  ~Scope(){if(start){perf.duration(id,nanos()-start);}}
 };
 void present(){
  if(!enabled.load(std::memory_order_relaxed))return;
  const auto now=nanos(),last=previousPresent.exchange(now,std::memory_order_relaxed);
  if(!last||now<=last)return;
  const auto ns=now-last;
  frames[std::min<uint64_t>((ns+249999)/250000,frames.size()-1)].fetch_add(1,std::memory_order_relaxed);
  frameNs.fetch_add(ns,std::memory_order_relaxed);
 }
 std::string report(){
  constexpr const char* names[]={"mapped_crc_calls","mapped_crc_bytes","mapped_crc_ns","mapped_unchanged","mapped_resource_unchanged","mapped_compare_range_bytes",
   "skin_cache_hit","skin_cache_miss","skin_unmatched","draw_cache_hit","draw_cache_miss","draw_binding_changed","draw_resource_changed","draw_overflow"};
  static_assert(std::size(names)==CountCount);
  constexpr const char* timing[]={"collect","ini","plan","lock_wait","lock_held","unity_scan","submit","mapped_compare"};
  static_assert(std::size(timing)==TimeCount);
  std::string line;
  std::array<uint64_t,CountCount> measured{};
  for(size_t i=0;i<counts.size();i++){
   measured[i]=counts[i].exchange(0,std::memory_order_relaxed);
   line+=std::string(names[i])+"="+std::to_string(measured[i])+" ";
  }
  const auto rate=[&](Count hit,Count miss){const auto n=measured[hit]+measured[miss];return n?measured[hit]*100/n:0;};
  line+="skin_cache_hit_pct="+std::to_string(rate(SkinHit,SkinMiss))+" draw_cache_hit_pct="+std::to_string(rate(DrawHit,DrawMiss))+" ";
  for(size_t i=0;i<times.size();i++){
   const auto n=samples[i].exchange(0,std::memory_order_relaxed),ns=times[i].exchange(0,std::memory_order_relaxed);
   line+=std::string(timing[i])+"_samples="+std::to_string(n)+" "+timing[i]+"_avg_us="+std::to_string(n?ns/n/1000:0)+" ";
  }
  std::array<uint64_t,513> histogram{};
  uint64_t total=0;
  for(size_t i=0;i<frames.size();i++){histogram[i]=frames[i].exchange(0,std::memory_order_relaxed);total+=histogram[i];}
  auto percentile=[&](unsigned p){
   if(!total)return uint64_t(0);
   const auto target=(total*p+99)/100;uint64_t accumulated=0;
   for(size_t i=0;i<histogram.size();i++){accumulated+=histogram[i];if(accumulated>=target)return uint64_t(i)*250;}
   return uint64_t(0);
  };
  const auto elapsed=frameNs.exchange(0,std::memory_order_relaxed);
  return line+"frames="+std::to_string(total)+" frame_avg_us="+std::to_string(total?elapsed/total/1000:0)+
         " frame_p95_us="+std::to_string(percentile(95))+" frame_p99_us="+std::to_string(percentile(99))+
         " frame_tail_128ms="+std::to_string(histogram.back());
 }
};
class Tracker : public Registration {
public:
 RenderPerf perf;
private:
 struct UploadHash {uint32_t value=0;uint8_t widths=0;}; // bit 0: raw 16-bit input, bit 1: raw 32-bit input
 struct Upload {uint64_t seq,offset,bytes;std::array<UploadHash,12> hashes{};size_t count=0;uint32_t dataHash=0;bool observable=true;};
 struct Probe {uint64_t uploads=0;size_t reported=0;std::vector<Draw> draws;};
 struct ResourceSpan {uint64_t offset,size;uint32_t hash;};
 struct Buffer {uint64_t size=0,memory=0,memoryOffset=0,generation=0,skinRevision=0,readVersion=0,writer=0,skinWriteEpoch=0;uint32_t usage=0,skinCrc=0;bool bound=false,captured=false;
  std::vector<Upload> matches;std::vector<ResourceSpan> signatures;bool shadowEligible=false,ordinary=false;};
 struct Mapping {const uint8_t* base=nullptr;uint64_t offset=0,size=0,version=0;};
 struct IndexBinding {uint64_t buffer,generation,offset;uint32_t width;};
 struct Tile {uint32_t start,length,crc;};
 struct ImageDigest {
  std::optional<uint32_t> full{},legacy{};
  std::vector<Tile> tiles{};
  void append(const std::vector<Tile>& fragment,uint32_t total,uint32_t prefix){
   if(full||tiles.size()+fragment.size()>8192){*this={};}
   if(fragment.size()>8192)return;
   const auto boundary=tiles.size();
   tiles.insert(tiles.end(),fragment.begin(),fragment.end());
   if(boundary&&tiles[boundary].start<tiles[boundary-1].start)
    std::inplace_merge(tiles.begin(),tiles.begin()+boundary,tiles.end(),[](auto a,auto b){return a.start<b.start;});
   uint32_t end=0;
   bool gap=false;
   for(const auto& tile:tiles){
    if(tile.start<end){*this={};return;} // overlapping updates need fresh proof
    gap|=tile.start>end;end=tile.start+tile.length;
   }
   if(gap||end!=total)return;
   uint32_t hash=0;
   for(const auto& tile:tiles){
    hash=joinImageCrc(hash,tile.crc,tile.length);
    if(tile.start+tile.length==prefix)legacy=hash;
   }
   full=hash;
   std::vector<Tile>().swap(tiles);
  }
 };
 struct Image {unsigned width,height,mips,layers,blockWidth,blockHeight,blockBytes,format;uint64_t generation;
  std::map<std::pair<unsigned,unsigned>,ImageDigest> hashes{};uint64_t readVersion=0;
  unsigned dimensions=2,depth=1,samples=0,usage=0,dxgi=0;
  std::optional<uint32_t> pcData{},pcLegacy{};
  std::array<uint32_t,4> candidates{};
  void cacheCandidates(const ImageDigest& digest){
   if(pcData==digest.full&&pcLegacy==digest.legacy)return;
   pcData=digest.full;pcLegacy=digest.legacy;
   for(unsigned usageId=0;usageId<2;usageId++){
    candidates[usageId]=pcTextureHash(*pcData,width,height,mips,dxgi,usageId);
    if(pcLegacy)candidates[usageId+2]=pcTextureHash(*pcLegacy,width,height,mips,dxgi,usageId);
   }
  }
 };
 struct View {uint64_t image,generation,id;unsigned mip,layer;bool texture2D=true;};
 struct Pipeline {uint64_t layout=0;std::map<unsigned,uint32_t> stages;uint64_t readVersion=0;};
 using DescriptorKey=std::pair<unsigned,unsigned>;
 struct DescriptorLayout {std::vector<DescriptorKey> dynamic;std::map<unsigned,unsigned> counts,storage;bool opaqueStorage=false;};
 struct DescriptorSet {uint64_t generation,pool;std::shared_ptr<const DescriptorLayout> layout{};std::map<DescriptorKey,ResourceBinding> slots{};uint64_t readVersion=0;};
 struct BoundSet {uint64_t handle=0,generation=0;std::map<DescriptorKey,uint32_t> offsets{};};
 struct Bindings {uint64_t pipeline=0,layout=0;std::array<BoundSet,8> sets{};};
 enum class DependencyKind { Buffer,Image,View,Descriptor,Pipeline };
 struct Dependency {DependencyKind kind;uint64_t handle,version;};
 struct Command {
  std::array<ResourceBinding,32> vertices{};Bindings graphics,compute;std::shared_ptr<const SkinFrameSelection> frames;
  uint64_t observedAt=0,checkedAt=0;
  std::vector<ResourceMatch> observed,vertexDescriptors,observerHits;
  uint64_t observerVersion=~0ull;
  std::vector<Dependency> dependencies;
 };
 static constexpr uint32_t noWrite=~0u;
 struct PendingWrite {
  uint64_t handle,generation,offset,size;unsigned mip=0,layer=0;bool image=false;std::optional<uint32_t> hash;
  uint32_t previous=noWrite;
  std::shared_ptr<const std::vector<uint8_t>> bytes{};
  std::optional<uint32_t> word{};
  uint64_t serial=0;
  std::optional<uint32_t> legacy{};
  std::shared_ptr<const std::vector<Tile>> tiles{};
  uint32_t total=0,prefix=0;
 };
 struct PendingWrites {
  std::vector<PendingWrite> ordered;
  std::unordered_map<uint64_t,uint32_t> buffers,images;
  size_t shadowBytes=0,tileCount=0;
  uint32_t last(bool image,uint64_t handle)const{
   const auto& index=image?images:buffers;
   const auto it=index.find(handle);return it==index.end()?noWrite:it->second;
  }
  void append(PendingWrite write){
   if(write.tiles){
    if(write.tiles->size()>32768-tileCount)write.tiles.reset(); // invalidate, never publish incomplete data
    else tileCount+=write.tiles->size();
   }
   if(write.bytes){
    if(write.bytes->size()<=maxShadowBytes-shadowBytes){shadowBytes+=write.bytes->size();}
    else{write.bytes.reset();}
   }
   auto& index=write.image?images:buffers;
   auto it=index.try_emplace(write.handle,noWrite).first;
   write.previous=it->second;
   ordered.push_back(std::move(write));
   it->second=uint32_t(ordered.size()-1);
  }
 };
 std::mutex m;std::unordered_map<uint64_t,Buffer> buffers;std::unordered_map<uint64_t,Mapping> maps;std::vector<Blob> out;Stats st;uint64_t seq=0;
 struct MemoryBindings {std::multimap<uint64_t,uint64_t> offsets;uint64_t widest=0;};
 std::unordered_map<uint64_t,MemoryBindings> bindingsByMemory;
 std::unordered_set<uint64_t> mappedMemory;
 std::unordered_map<uintptr_t,IndexBinding> drawBindings;
 std::unordered_map<uint64_t,Image> images;
 std::unordered_map<uint64_t,View> views;
 std::unordered_map<uint64_t,uint32_t> shaders;
 std::unordered_map<uint64_t,Pipeline> pipelines;
 std::unordered_map<uint64_t,std::shared_ptr<const DescriptorLayout>> descriptorLayouts;
 std::unordered_map<uint64_t,DescriptorSet> descriptors;
 std::unordered_map<uintptr_t,Command> commands;
 std::unordered_map<uintptr_t,PendingWrites> pending;
 std::unordered_map<uintptr_t,size_t> opaqueSkinWrites;
 uint64_t skinWriteEpoch=0;
 std::unordered_map<uint64_t,std::pair<uint64_t,uint64_t>> dedicatedBuffers;
 std::deque<std::pair<std::string,std::string>> textureEvents;
 std::unordered_set<uintptr_t> pendingOverflow;
 std::vector<ResourceSample> resourceSamples;
 std::array<uint64_t,2> resourcePasses{};
 std::array<std::set<std::tuple<bool,ResourceSlot,uint32_t>>,size_t(ResourceKind::Total)> sampled;
 std::deque<std::string> imageSamples;
 std::unordered_map<uint64_t,std::optional<uint32_t>> sampledImageViews;
 std::array<unsigned,size_t(ResourceKind::Total)> windowSamples{};
 uint32_t imageUploads=0,imageTiles=0,imageUnknown=0,imageCopies=0,imageGpuWrites=0;
 unsigned sampleLimit=48;
 void sampleImage(const ResourceSlot& slot,const View& view,const Image& image,const ImageDigest& digest){
  if(!inspectResources||!allForms)return;
  if(auto prev=sampledImageViews.find(view.id);prev!=sampledImageViews.end()&&prev->second==digest.full)return;
  if(sampledImageViews.size()>=1024)sampledImageViews.clear();
  sampledImageViews[view.id]=digest.full;
  if(imageSamples.size()>=16)imageSamples.pop_front();
  char crc[16]="unknown";
  if(digest.full)std::snprintf(crc,sizeof crc,"%08x",*digest.full);
  imageSamples.push_back(resourceSlotName(slot)+" image_gen="+std::to_string(image.generation)+" view_gen="+std::to_string(view.id)+
   " format="+std::to_string(image.format)+" size="+std::to_string(image.width)+"x"+std::to_string(image.height)+
   " mips="+std::to_string(image.mips)+" mip="+std::to_string(view.mip)+" layer="+std::to_string(view.layer)+" crc="+crc+" status="+
   (!view.texture2D?"unsupported_view":!image.blockBytes?"writable_or_unknown_format":!digest.full?"missing_or_partial_upload":
    !image.dxgi?"raw_only":"tracked"));
 }
 std::map<uint32_t,Probe> probes; // keys set once before the loader hooks are installed
 std::vector<SkinLayoutMiss> skinLayoutMisses;
 std::vector<ShaderDrawSample> shaderDrawSamples;
 size_t shaderDrawCount=0,shaderDrawBytes=0;
 std::shared_ptr<const EvidenceWindow> evidenceWindow;
 std::atomic<uint64_t> evidenceUntil{0};
 std::array<std::unordered_set<uint64_t>,2> evidencePipelines;
 std::set<std::shared_ptr<const std::vector<uint32_t>>,std::owner_less<std::shared_ptr<const std::vector<uint32_t>>>> evidenceModules;
 size_t evidenceBytes=0,evidenceWindows=0;
 std::unordered_set<uint64_t> pcIndexBytes16,pcIndexBytes32;
 uint64_t bufferGeneration=0,writeSerial=0;
 uint64_t graphicsEpoch=1,resourceVersion=0;
 struct MappedHash {
  uint64_t generation=0,mapping=0,revision=0,used=0;
  std::vector<uint8_t> data;
  uint32_t hash=0;
 };
 using MappedRange=std::tuple<uint64_t,uint64_t,uint64_t>; // buffer, offset, exact hashed byte count
 std::map<MappedRange,MappedHash> mappedHashes;
 size_t mappedHashBytes=0;
 uint64_t mappedHashClock=0;
 static constexpr size_t mappedHashBudget=16u<<20;
 static constexpr uint32_t indexUsage=0x40,transferSrc=0x1,resourceUsages=0xf0;
 // Transfer destinations readable through ordinary descriptors or geometry. Storage, device address, and
 // extension-specific writable uses require a separate proof of the most recent writer.
 static constexpr uint32_t transferDst=0x2,readOnlyBufferUses=0xd7;
 static constexpr size_t maxShadowBytes=64u<<10;
 bool canReadShadow(uint64_t handle,const Buffer& buffer)const{
  if(!buffer.bound||buffer.memoryOffset||!buffer.shadowEligible)return false;
  const auto allocation=dedicatedBuffers.find(buffer.memory);
  return allocation!=dedicatedBuffers.end()&&allocation->second==std::make_pair(handle,buffer.generation);
 }
 static constexpr size_t maxBlob=64u<<20,maxQueue=65536,maxResourceWrites=2048;
 static bool skinSize(uint64_t n){return n==335880||n==268704;}
 // Host address of [memory offset, +size) or null when that range is not mapped.
 const uint8_t* host(const Buffer& b,uint64_t at,uint64_t size,uint64_t* mapping=nullptr){auto x=maps.find(b.memory);if(!b.bound||x==maps.end()||!x->second.base||at>~0ull-b.memoryOffset)return nullptr;
  const auto from=b.memoryOffset+at;if(from<x->second.offset)return nullptr;
  const auto rel=from-x->second.offset;if(rel>x->second.size||size>x->second.size-rel)return nullptr;
  if(mapping)*mapping=x->second.version;
  return x->second.base+rel;}
 static bool overlaps(uint64_t a,uint64_t n,uint64_t b,uint64_t s){return a<b+s&&b<a+n;}
 uint64_t dependencyVersion(DependencyKind kind,uint64_t handle)const{
  switch(kind){
   case DependencyKind::Buffer:{auto at=buffers.find(handle);return at==buffers.end()?0:at->second.readVersion;}
   case DependencyKind::Image:{auto at=images.find(handle);return at==images.end()?0:at->second.readVersion;}
   case DependencyKind::View:{auto at=views.find(handle);return at==views.end()?0:at->second.id;}
   case DependencyKind::Descriptor:{auto at=descriptors.find(handle);return at==descriptors.end()?0:at->second.readVersion;}
   case DependencyKind::Pipeline:{auto at=pipelines.find(handle);return at==pipelines.end()?0:at->second.readVersion;}
  }
  return 0;
 }
 void invalidate(Command& state,RenderPerf::Count reason){
  if(state.observedAt){state.observedAt=0;perf.count(reason);}
 }
 uint32_t mappedCrc(const void* bytes,size_t size){
  if(!perf.enabled.load(std::memory_order_relaxed))return crc32c(0,bytes,size);
  const auto start=RenderPerf::nanos();
  const auto hash=crc32c(0,bytes,size);
  perf.count(RenderPerf::CrcCalls);perf.count(RenderPerf::CrcBytes,size);perf.count(RenderPerf::CrcNs,RenderPerf::nanos()-start);
  return hash;
 }
 std::optional<uint32_t> equalMappedHash(const MappedRange& key,const Buffer& buffer,uint64_t mapping,const uint8_t* address){
  const auto at=mappedHashes.find(key);
  if(at==mappedHashes.end())return {};
  auto& cached=at->second;
  if(cached.generation!=buffer.generation||cached.mapping!=mapping||cached.revision!=buffer.skinRevision)return {};
  RenderPerf::Scope measure(perf,RenderPerf::MappedCompare);
  perf.count(RenderPerf::MappedCompareBytes,cached.data.size());
  if(std::memcmp(cached.data.data(),address,cached.data.size()))return {};
  cached.used=++mappedHashClock;
  return cached.hash;
 }
 void rememberMappedHash(const MappedRange& key,MappedHash snapshot){
  if(snapshot.data.size()>mappedHashBudget)return;
  if(const auto previous=mappedHashes.find(key);previous!=mappedHashes.end()){
   mappedHashBytes-=previous->second.data.size();mappedHashes.erase(previous);
  }
  while(mappedHashBytes+snapshot.data.size()>mappedHashBudget||mappedHashes.size()>=128){
   const auto oldest=std::min_element(mappedHashes.begin(),mappedHashes.end(),[](const auto& a,const auto& b){
    return a.second.used<b.second.used;
   });
   mappedHashBytes-=oldest->second.data.size();mappedHashes.erase(oldest);
  }
  snapshot.used=++mappedHashClock;
  mappedHashBytes+=snapshot.data.size();
  mappedHashes.emplace(key,std::move(snapshot));
 }
 void remember(const PendingWrite& w){
  if(w.image){auto i=images.find(w.handle);if(i==images.end()||i->second.generation!=w.generation)return;
   const auto key=std::make_pair(w.mip,w.layer);
   if(w.tiles)i->second.hashes[key].append(*w.tiles,w.total,w.prefix);
   else if(w.hash)i->second.hashes[key]={w.hash,w.legacy};
   else i->second.hashes.erase(key);
   i->second.readVersion=++resourceVersion;return;}
  auto it=buffers.find(w.handle);if(it==buffers.end()||it->second.generation!=w.generation)return;
  if(it->second.skinWriteEpoch!=skinWriteEpoch){it->second.signatures.clear();}
  auto& a=it->second.signatures;a.erase(std::remove_if(a.begin(),a.end(),[&](const auto& r){return overlaps(w.offset,w.size,r.offset,r.size);}),a.end());
  if(w.hash){if(a.size()>=16)a.erase(a.begin());a.push_back({w.offset,w.size,*w.hash});}
  it->second.writer=w.serial;
  it->second.skinWriteEpoch=skinWriteEpoch;
  it->second.readVersion=++resourceVersion;
 }
 void saveWrite(uintptr_t command,PendingWrite w){
  if(!w.serial)w.serial=++writeSerial;
  if(!w.image){
   if(auto found=buffers.find(w.handle);found!=buffers.end()&&found->second.generation==w.generation){
    auto& buffer=found->second;
    ++buffer.skinRevision;
    // An old IB match must not drive persistent public state after a fill,
    // alias write or partial overwrite. A tracked re-upload installs a new match.
    if(buffer.usage&indexUsage)for(auto& upload:buffer.matches){
     if(overlaps(upload.offset,upload.bytes,w.offset,w.size)&&
        (w.offset!=upload.offset||w.size!=upload.bytes||w.hash!=upload.dataHash))upload.observable=false;
    }
   }
  }
  if(!command){remember(w);return;}
  if(auto at=commands.find(command);at!=commands.end()&&at->second.observedAt){
   const auto kind=w.image?DependencyKind::Image:DependencyKind::Buffer;
   if(std::any_of(at->second.dependencies.begin(),at->second.dependencies.end(),[&](const auto& dependency){
    return dependency.kind==kind&&dependency.handle==w.handle;
   })){invalidate(at->second,RenderPerf::DrawContent);}
  }
  auto& writes=pending[command];
  if(writes.ordered.size()<maxResourceWrites)writes.append(w);
  else{
   pendingOverflow.insert(command);
   if(auto at=commands.find(command);at!=commands.end()){invalidate(at->second,RenderPerf::DrawOverflow);}
  }
 }
 void unindexBinding(uint64_t handle,const Buffer& buffer){
  if(!buffer.bound)return;
  const auto memory=bindingsByMemory.find(buffer.memory);
  if(memory==bindingsByMemory.end())return;
  const auto [begin,end]=memory->second.offsets.equal_range(buffer.memoryOffset);
  for(auto it=begin;it!=end;++it)if(it->second==handle){memory->second.offsets.erase(it);break;}
  if(memory->second.offsets.empty()){bindingsByMemory.erase(memory);}
 }
 void saveBufferWrite(uintptr_t command,PendingWrite write,const Buffer& original){
  saveWrite(command,write);
  if(!original.bound||original.size>UINT64_MAX-original.memoryOffset)return;
  const auto memory=bindingsByMemory.find(original.memory);
  if(memory==bindingsByMemory.end()||memory->second.offsets.size()<2)return;
  const auto start=original.memoryOffset+write.offset,end=start+write.size;
  const auto earliest=start>=memory->second.widest?start-memory->second.widest+1:0;
  const auto& offsets=memory->second.offsets;
  for(auto it=offsets.lower_bound(earliest);it!=offsets.end()&&it->first<end;++it){
   if(it->second==write.handle)continue;
   const auto& alias=buffers.at(it->second);
   if(alias.size>UINT64_MAX-it->first)continue;
   const auto first=std::max(start,it->first),last=std::min(end,it->first+alias.size);
   if(last>first){saveWrite(command,{it->second,alias.generation,first-it->first,last-first,0,0,false,{}});}
  }
 }
 size_t pendingWriteCount(uintptr_t command)const{
  const auto journal=pending.find(command);return journal==pending.end()?0:journal->second.ordered.size();
 }
 template<class Predicate>
 const PendingWrite* latestWrite(uintptr_t command,bool image,uint64_t handle,Predicate match)const{
  const auto at=pending.find(command);if(at==pending.end())return nullptr;
  const auto& writes=at->second;
  for(auto i=writes.last(image,handle);i!=noWrite;i=writes.ordered[i].previous){
   const auto& write=writes.ordered[i];
   if(match(write))return &write;
  }
  return nullptr;
 }
 std::optional<uint32_t> bufferResource(uintptr_t command,const ResourceBinding& ref,bool staging=false,bool useMapped=true,uint64_t* span=nullptr){
  if(pendingOverflow.count(command))return {};
  auto lookup=buffers.find(ref.handle);if(lookup==buffers.end()||ref.offset>=lookup->second.size)return {};
  auto& b=lookup->second;
  if(ref.generation&&ref.generation!=b.generation)return {};
  const auto n=ref.size==~0ull?b.size-ref.offset:ref.size;
  if(!n||n>b.size-ref.offset)return {};
  const auto use=[&](uint64_t offset,uint64_t size){
   if(offset!=ref.offset||(ref.size!=~0ull&&size!=n))return false;
   if(span)*span=size;
   return true;
  };
  if(const auto* w=latestWrite(command,false,ref.handle,[&](const auto& write){
   return write.generation==b.generation&&overlaps(ref.offset,n,write.offset,write.size);
  }))return use(w->offset,w->size)?w->hash:std::nullopt;
  const auto limit=(ref.kind==ResourceKind::Constant||ref.kind==ResourceKind::Storage)&&!staging?65536:maxBlob;
  uint64_t mapping=0;
  if(useMapped&&n<=limit)if(const auto* p=host(b,ref.offset,n,&mapping)){
   if(n<4096||n>mappedHashBudget)return mappedCrc(p,size_t(n));
   const MappedRange key{ref.handle,ref.offset,n};
   if(const auto hash=equalMappedHash(key,b,mapping,p)){perf.count(RenderPerf::MappedResourceEqual);return hash;}
   MappedHash snapshot{b.generation,mapping,b.skinRevision,0,{p,p+n}};
   const auto hash=mappedCrc(snapshot.data.data(),size_t(n));
   snapshot.hash=hash;
   rememberMappedHash(key,std::move(snapshot));
   return hash;
  }
  for(auto it=b.signatures.rbegin();it!=b.signatures.rend();++it)if(use(it->offset,it->size))return it->hash;
  return {};
 }
 ImageDigest imageHash(uintptr_t command,uint64_t handle,const Image& image,unsigned mip,unsigned layer){
  if(pendingOverflow.count(command))return {};
  const auto match=[&](const auto& w){return w.generation==image.generation&&w.mip==mip&&w.layer==layer;};
  const auto* write=latestWrite(command,true,handle,match);
  if(write&&!write->tiles)return {write->hash,write->legacy};
  const auto at=image.hashes.find({mip,layer});
  if(!write)return at==image.hashes.end()?ImageDigest{}:ImageDigest{at->second.full,at->second.legacy};
  // Replay only a split subresource, in command order. Unsubmitted fragments
  // from other CBs must never complete this digest.
  const auto& journal=pending.at(command);
  std::vector<const PendingWrite*> parts;
  while(write&&write->tiles){
   parts.push_back(write);
   auto prev=write->previous;
   while(prev!=noWrite&&!match(journal.ordered[prev]))prev=journal.ordered[prev].previous;
   write=prev==noWrite?nullptr:&journal.ordered[prev];
  }
  ImageDigest d;
  if(!write&&at!=image.hashes.end())d=at->second;
  for(auto it=parts.rbegin();it!=parts.rend();++it)d.append(*(*it)->tiles,(*it)->total,(*it)->prefix);
  return d;
 }
 std::optional<uint32_t> textureResource(uintptr_t command,uint64_t handle,uint64_t generation){
  const auto view=views.find(handle);if(view==views.end()||view->second.id!=generation)return {};
  const auto& v=view->second;const auto image=images.find(v.image);
  if(image==images.end()||image->second.generation!=v.generation)return {};
  return v.texture2D&&image->second.blockBytes?imageHash(command,v.image,image->second,v.mip,v.layer).full:std::nullopt;
 }
 std::optional<ResourceBinding> descriptorResource(const Bindings& bound,const ResourceSlot& slot)const{
  auto p=pipelines.find(bound.pipeline);if(p==pipelines.end()||p->second.layout!=bound.layout)return {};
  if(slot.set>=bound.sets.size())return {};
  const auto& set=bound.sets[slot.set];auto d=descriptors.find(set.handle);
  if(d==descriptors.end()||d->second.generation!=set.generation)return {};
  const auto key=std::make_pair(slot.binding,slot.element);auto it=d->second.slots.find(key);
  if(it==d->second.slots.end()||it->second.kind!=slot.kind||!it->second.generation)return {};
  auto ref=it->second;
  if(auto off=set.offsets.find(key);off!=set.offsets.end()){
   if(off->second>~0ull-ref.offset)return {};
   ref.offset+=off->second;
  }
  return ref;
 }
 std::optional<uint32_t> resourceHash(uintptr_t command,bool compute,const ResourceSlot& slot,bool useMapped=true){
  if(pendingOverflow.count(command))return {};
  if(slot.kind==ResourceKind::Index){auto i=drawBindings.find(command);if(compute||i==drawBindings.end())return {};
   auto b=buffers.find(i->second.buffer);if(b==buffers.end()||b->second.generation!=i->second.generation)return {};
   return bufferResource(command,{slot.kind,i->second.buffer,i->second.offset},false,useMapped);}
  auto cmd=commands.find(command);if(cmd==commands.end())return {};
  const auto& record=cmd->second;
  if(slot.kind==ResourceKind::Vertex)return !compute&&slot.binding<record.vertices.size()&&record.vertices[slot.binding].generation?bufferResource(command,record.vertices[slot.binding],false,useMapped):std::nullopt;
  const auto& bound=compute?record.compute:record.graphics;
  auto p=pipelines.find(bound.pipeline);if(p==pipelines.end())return {};
  if(slot.kind==ResourceKind::Shader){const auto stage=p->second.stages.find(slot.binding);
   return stage!=p->second.stages.end()?std::optional<uint32_t>(stage->second):std::nullopt;}
  const auto ref=descriptorResource(bound,slot);if(!ref)return {};
  if(slot.kind==ResourceKind::Texture)return textureResource(command,ref->handle,ref->generation);
  return bufferResource(command,*ref,false,useMapped);
 }
 void sampleResources(uintptr_t command,bool compute,uint32_t first=0,uint32_t count=0){
  if(!inspectResources||(resourcePasses[compute]++&31u))return;
  auto sample=[&](const ResourceSlot& slot){
   auto& seen=sampled[size_t(slot.kind)];
   auto& countInWindow=windowSamples[size_t(slot.kind)];
   if(countInWindow>=sampleLimit)return;
   if(auto hash=resourceHash(command,compute,slot,sampleLimit==48);hash&&seen.emplace(compute,slot,*hash).second){
    ++countInWindow;
    resourceSamples.push_back({{slot,*hash},compute,resourcePasses[compute],first,count});
   }
  };
  auto cmd=commands.find(command);if(cmd==commands.end())return;
  if(!compute){sample({ResourceKind::Index});for(unsigned i=0;i<cmd->second.vertices.size();i++)
   if(cmd->second.vertices[i].handle)sample({ResourceKind::Vertex,0,i});}
  const auto& state=compute?cmd->second.compute:cmd->second.graphics;
  if(auto p=pipelines.find(state.pipeline);p!=pipelines.end())for(auto& s:p->second.stages)sample({ResourceKind::Shader,0,s.first});
  for(unsigned i=0;i<state.sets.size();i++){
   const auto& set=state.sets[i];auto d=descriptors.find(set.handle);if(d==descriptors.end()||d->second.generation!=set.generation)continue;
   for(const auto& slot:d->second.slots)sample({slot.second.kind,i,slot.first.first,slot.first.second});
  }
 }
 // Under the lock: an unmap waits until the bytes are read.
 void noteSkinIndexUpload(uint32_t hash){
  if(auto entry=renderIndexPrograms.find(hash);entry!=renderIndexPrograms.end()){
   renderIndexUploads.insert(entry->second.begin(),entry->second.end());
  }
  if(auto rules=iniSkinRules.find(hash);rules!=iniSkinRules.end()){
   for(const auto& rule:rules->second){skinIndexUploads.insert(rule.profile);}
  }
  if(auto route=skinRoutes.find(hash);route!=skinRoutes.end()){skinIndexUploads.insert(route->second.profile);}
  if(!skinIndexUploads.empty()||!renderIndexUploads.empty()){indexUploadPending.store(true,std::memory_order_release);}
 }
 std::atomic<bool> indexUploadPending{false};
 Profiles skinIndexUploads,renderIndexUploads;
 void add(const uint8_t* p,uint64_t n,uint64_t buffer,Buffer& dst,uint64_t offset,const char* via){st.uploads++;st.bytes+=n;
  if(!probing()&&out.size()>=maxQueue){st.dropped++;return;}
  Blob b;b.seq=++seq;b.buffer=buffer;b.offset=offset;b.bytes=uint32_t(n);b.via=via;
  if(allForms||hotReload)b.hashes=ibHashes(p,size_t(n));else hashFormat(p,size_t(n),0,b.hashes);
  if(probing()){
   Upload match{b.seq,offset,n};match.dataHash=b.hashes.front().value;
   const bool ready=routesReady.load(std::memory_order_acquire);
   bool matched=false;
   auto keep=[&](const Hash& h){auto probe=probes.find(h.value);if(probe==probes.end())return;
    const auto format=h.variant>>2;auto route=skinRoutes.find(h.value);
    if(format&&!iniSkinRules.count(h.value)&&!renderIndexPrograms.count(h.value)&&
       (route==skinRoutes.end()||!route->second.pcRule||n!=uint64_t(route->second.total)*(format==1?2u:4u)))return;
    const uint8_t widths=format?uint8_t(format==1?1:2):uint8_t(3);
    for(size_t i=0;i<match.count;i++)if(match.hashes[i].value==h.value){match.hashes[i].widths|=widths;return;}
    ++probe->second.uploads;match.hashes[match.count++]={h.value,widths};
    if(allSkins||renderTextures){noteSkinIndexUpload(h.value);}
   };
   for(const auto& h:b.hashes){
    if(hotReload){
     const auto width=h.variant>>2;
     const uint8_t widths=width?uint8_t(width==1?1:2):uint8_t(3);
     match.hashes[match.count++]={h.value,widths};
     if(ready){
      if(auto probe=probes.find(h.value);probe!=probes.end()){matched=true;++probe->second.uploads;noteSkinIndexUpload(h.value);}
     }
    }else if(ready){keep(h);}
    else if(h.variant<4){match.hashes[match.count++]={h.value,3};}
   }
   // GIMI can hash 32-bit PC indices when the same mesh uses 16-bit indices on Android (or vice versa).
   // Try only widths with a verified PC route for the uploaded byte size.
   if(ready&&!allForms&&!hotReload){
    std::vector<Hash> alternate;
    if(pcIndexBytes16.count(n))indexWidthHashes<uint16_t,uint32_t>(p,size_t(n),1,alternate);
    if(pcIndexBytes32.count(n))indexWidthHashes<uint32_t,uint16_t>(p,size_t(n),2,alternate);
    for(const auto& h:alternate)keep(h);
   }
   if(match.count){if(ready&&(!hotReload||matched))++st.drawProbeUploads;if(dst.matches.size()<16)dst.matches.push_back(match);}
  }
  if(probeOnly.load(std::memory_order_relaxed))return;
  if(out.size()>=maxQueue){st.dropped++;return;}
  for(size_t i=0;i<n/2;i++){uint16_t v;std::memcpy(&v,p+2*i,2);if(i<8)b.head16.push_back(v);if(v>b.max16)b.max16=v;}
  if(n%4==0)for(size_t i=0;i<n/4;i++){uint32_t v;std::memcpy(&v,p+4*i,4);if(v>b.max32)b.max32=v;}
  out.push_back(std::move(b));}
public:
 static constexpr size_t maxDrawsPerHash=64;
 static constexpr size_t maxShaderDrawSamples=64;
 std::atomic<bool> enabled{false};
 std::atomic<bool> routesReady{true};   // early hooks can record raw uploads while startup model data is loaded
 std::atomic<bool> openGimiGuide{false};
 std::atomic<bool> allForms{true};   // false (match / collect): the data as uploaded only, one pass over it
 std::atomic<bool> probeOnly{false};
 bool tintHooks=false; // startup only; hooks are never installed by a live setting change
 std::string paimonTextureMod; // optional startup preset, chosen before installing any wrappers
 bool skinnedModel=false; // this preset uses the captured Vulkan skinning pipeline instead of Unity mesh APIs
 bool allSkins=false;
 bool renderTextures=false;
 bool inspectShaders=false; // Full diagnostics, configured at game startup.
 bool hotReload=false;
 mutable std::shared_mutex registryMutex;
 std::shared_ptr<const Profiles> activeRenderMods=std::make_shared<const Profiles>();
 std::deque<std::atomic<uint64_t>> renderDraws;
 std::deque<std::atomic<unsigned>> renderedUi;
 std::deque<std::atomic<bool>> renderedOriginalIni;
 void noteTextureEvent(std::string key,std::string message){
  std::lock_guard<std::mutex> lock(m);
  if(textureEvents.size()<4096){textureEvents.emplace_back(std::move(key),std::move(message));}
 }
 std::deque<std::pair<std::string,std::string>> takeTextureEvents(){
  std::lock_guard<std::mutex> lock(m);
  std::deque<std::pair<std::string,std::string>> result;
  result.swap(textureEvents);return result;
 }
 std::atomic<int> renderLoadingFit{0};
 bool inspectResources=false; // existing hash collection mode, set before installing the loader hooks
 bool gpuEnabled()const{
  return hotReload||inspectResources||((renderTextures||allSkins)&&(!routesReady.load(std::memory_order_acquire)||
         (renderTextures&&renderResourceContexts)||(allSkins&&!resourceRules.empty())));
 }
 bool gpuBuffersEnabled()const{return gpuEnabled()||(allSkins&&logicResources);}
 std::pair<Profiles,Profiles> takeIndexUploads(){
  if(!indexUploadPending.load(std::memory_order_acquire))return {};
  std::lock_guard<std::mutex> lock(m);
  indexUploadPending.store(false,std::memory_order_relaxed);
  std::pair<Profiles,Profiles> result;
  result.first.swap(skinIndexUploads);result.second.swap(renderIndexUploads);return result;
 }
 std::optional<uint32_t> boundResource(uintptr_t command,const ResourceSlot& slot,bool useMapped=true){
  std::lock_guard<std::mutex> lock(m);return resourceHash(command,false,slot,useMapped);
 }
 std::array<std::optional<uint32_t>,6> observationShaders(uintptr_t command,bool compute,uint32_t mask){
  std::lock_guard<std::mutex> lock(m);
  std::array<std::optional<uint32_t>,6> hashes{};
  for(unsigned index=0;index<hashes.size();++index){
   const uint32_t stage=1u<<index;
   if(mask&stage){hashes[index]=resourceHash(command,compute,{ResourceKind::Shader,0,stage},false);}
  }
  return hashes;
 }
 bool observationMatches(uintptr_t command,bool compute,const std::vector<ResourceMatch>& terms){
  std::lock_guard<std::mutex> lock(m);
  return std::all_of(terms.begin(),terms.end(),[&](const auto& term){
   return resourceHash(command,compute,term.slot,false)==term.hash;
  });
 }
 std::optional<uint32_t> observedResource(uintptr_t command,bool compute,const ResourceSlot& slot){
  std::lock_guard<std::mutex> lock(m);return resourceHash(command,compute,slot,false);
 }
 std::optional<ResourceBinding> boundDrawDescriptor(uintptr_t command,const ResourceSlot& slot,bool compute=false){
  std::lock_guard<std::mutex> lock(m);
  const auto cmd=commands.find(command);if(cmd==commands.end())return {};
  auto ref=descriptorResource(compute?cmd->second.compute:cmd->second.graphics,slot);if(!ref)return {};
  if(slot.kind==ResourceKind::Texture){
   const auto view=views.find(ref->handle);if(view==views.end()||view->second.id!=ref->generation)return {};
  }else{
   const auto buffer=buffers.find(ref->handle);
   if(buffer==buffers.end()||buffer->second.generation!=ref->generation||ref->offset>=buffer->second.size)return {};
   const auto available=buffer->second.size-ref->offset;
   if(ref->size==~0ull){ref->size=available;}
   if(!ref->size||ref->size>available)return {};
  }
  return ref;
 }
 std::optional<SampledShape> sampledShape(uint64_t view){
  std::lock_guard<std::mutex> lock(m);
  const auto bound=views.find(view);
  if(bound==views.end())return {};
  const auto image=images.find(bound->second.image);
  if(image==images.end()||image->second.generation!=bound->second.generation)return {};
  const auto& source=image->second;
  return SampledShape{source.width,source.height,source.layers,source.mips,bound->second.id,
                      source.dimensions,source.depth,source.samples,source.format,source.usage,bound->second.texture2D};
 }
 std::optional<ResourceBinding> boundDrawVertex(uintptr_t command,unsigned slot){
  std::lock_guard<std::mutex> lock(m);
  const auto cmd=commands.find(command);if(cmd==commands.end()||slot>=cmd->second.vertices.size())return {};
  auto ref=cmd->second.vertices[slot];
  const auto buffer=buffers.find(ref.handle);
  if(buffer==buffers.end()||buffer->second.generation!=ref.generation||ref.offset>=buffer->second.size)return {};
  const auto available=buffer->second.size-ref.offset;
  if(ref.size==~0ull){ref.size=available;}
  if(!ref.size||ref.size>available)return {};
  return ref;
 }
 std::optional<ResourceBinding> boundDrawIndex(uintptr_t command){
  std::lock_guard<std::mutex> lock(m);
  const auto binding=drawBindings.find(command);
  if(binding==drawBindings.end())return {};
  const auto& index=binding->second;
  const auto buffer=buffers.find(index.buffer);
  if(buffer==buffers.end()||buffer->second.generation!=index.generation||index.offset>=buffer->second.size)return {};
  return ResourceBinding{ResourceKind::Index,index.buffer,index.offset,buffer->second.size-index.offset,index.generation};
 }
 std::optional<uint32_t> bufferUsage(const ResourceBinding& view,bool ordinary=false){
  std::lock_guard<std::mutex> lock(m);
  const auto buffer=buffers.find(view.handle);
  if(buffer==buffers.end()||buffer->second.generation!=view.generation||
     (ordinary&&(!buffer->second.bound||!buffer->second.ordinary))||
     view.offset>=buffer->second.size||!view.size||view.size>buffer->second.size-view.offset)return {};
  return buffer->second.usage;
 }
 std::optional<BufferShape> bufferShape(const ResourceBinding& view){
  std::lock_guard<std::mutex> lock(m);
  const auto buffer=buffers.find(view.handle);
  if(buffer==buffers.end()||buffer->second.generation!=view.generation||!buffer->second.ordinary||
     !buffer->second.bound||!view.size||view.offset>=buffer->second.size||view.size>buffer->second.size-view.offset)return {};
  return BufferShape{buffer->second.size,buffer->second.usage};
 }
 bool bufferInDraw(uintptr_t command,const ResourceBinding& view){
  std::lock_guard<std::mutex> lock(m);
  const auto found=commands.find(command);
  if(found==commands.end())return false;
  const auto& state=found->second;
  const auto matches=[&](const ResourceBinding& bound){
   if(bound.handle!=view.handle||bound.generation!=view.generation||bound.offset!=view.offset)return false;
   if(bound.size!=~0ull)return bound.size==view.size;
   const auto buffer=buffers.find(bound.handle);
   return buffer!=buffers.end()&&bound.offset<buffer->second.size&&view.size==buffer->second.size-bound.offset;
  };
  if(std::any_of(state.vertices.begin(),state.vertices.end(),matches))return true;
  for(unsigned i=0;i<state.graphics.sets.size();++i){
   const auto& current=state.graphics.sets[i];
   const auto set=descriptors.find(current.handle);
   if(set==descriptors.end()||current.generation!=set->second.generation)continue;
   for(const auto& [slot,buffer]:set->second.slots){
    if(buffer.kind!=ResourceKind::Constant||buffer.handle!=view.handle)continue;
    const auto bound=descriptorResource(state.graphics,{buffer.kind,i,slot.first,slot.second});
    if(bound&&matches(*bound))return true;
   }
  }
  return false;
 }
 void boundDrawResources(uintptr_t command,std::vector<ResourceMatch>& result){
  RenderPerf::Scope timing(perf,RenderPerf::Resources);
  std::lock_guard<std::mutex> lock(m);
  const auto* state=drawResourcesLocked(command);
  if(state)result=state->observed;else result.clear();
 }
 // The caller holds registryMutex. Cache misses as well as hits against this
 // registry, without putting pointers to library objects into command state.
 template<class Index>
 void boundObservationResources(uintptr_t command,const Index& index,std::vector<ResourceMatch>& hits){
  RenderPerf::Scope timing(perf,RenderPerf::Resources);
  std::lock_guard<std::mutex> lock(m);
  hits.clear();
  auto* state=drawResourcesLocked(command);
  if(!state)return;
  if(state->observerVersion!=registryVersion){
   state->observerHits.clear();
   for(const auto* resources:{&state->observed,&state->vertexDescriptors}){
    for(const auto& resource:*resources){
     if((resource.slot.kind==ResourceKind::Vertex||resource.slot.kind==ResourceKind::Texture)&&index.count(resource.hash))
      state->observerHits.push_back(resource);
    }
   }
   state->observerVersion=registryVersion;
  }
  hits=state->observerHits;
 }
private:
 Command* drawResourcesLocked(uintptr_t command){
  const auto at=commands.find(command);if(at==commands.end())return nullptr;
  auto& state=at->second;
  if(state.observedAt==graphicsEpoch){
   if(state.checkedAt==resourceVersion||std::all_of(state.dependencies.begin(),state.dependencies.end(),[&](const auto& dependency){
    return dependency.version==dependencyVersion(dependency.kind,dependency.handle);
   })){
    state.checkedAt=resourceVersion;
    perf.count(RenderPerf::DrawHit);return &state;
   }
   perf.count(RenderPerf::DrawContent);
  }else if(state.observedAt){perf.count(RenderPerf::DrawOverflow);}
  perf.count(RenderPerf::DrawMiss);
  auto& result=state.observed;
  result.clear();state.vertexDescriptors.clear();state.observerVersion=~0ull;
  state.checkedAt=resourceVersion;
  state.dependencies.clear();
  auto depend=[&](DependencyKind kind,uint64_t handle,uint64_t version){
   if(handle){state.dependencies.push_back({kind,handle,version});}
  };
  for(unsigned i=0;i<at->second.vertices.size();i++){
   const auto& vertex=at->second.vertices[i];
   if(vertex.generation){
    depend(DependencyKind::Buffer,vertex.handle,dependencyVersion(DependencyKind::Buffer,vertex.handle));
    uint64_t bytes=0;
    if(const auto hash=bufferResource(command,vertex,false,false,&bytes)){
     const ResourceSlot slot{ResourceKind::Vertex,0,i};
     result.push_back({slot,*hash});
     if(bytes&&bytes<=UINT32_MAX)state.vertexDescriptors.push_back({slot,pcVertexHash(*hash,uint32_t(bytes)),*hash});
    }
   }
  }
  const auto& graphics=at->second.graphics;
  const auto pipeline=pipelines.find(graphics.pipeline);
  depend(DependencyKind::Pipeline,graphics.pipeline,pipeline==pipelines.end()?0:pipeline->second.readVersion);
  if(pipeline!=pipelines.end()&&!pendingOverflow.count(command)){
   for(const auto& [stage,hash]:pipeline->second.stages){result.push_back({{ResourceKind::Shader,0,stage},hash});}
  }
  if(pipeline==pipelines.end()||pipeline->second.layout!=graphics.layout||pendingOverflow.count(command)){
   state.observedAt=graphicsEpoch;return &state;
  }
  const auto& sets=graphics.sets;
  for(unsigned i=0;i<sets.size();i++){
   const auto d=descriptors.find(sets[i].handle);
   depend(DependencyKind::Descriptor,sets[i].handle,d==descriptors.end()?0:d->second.readVersion);
   if(d==descriptors.end()||d->second.generation!=sets[i].generation)continue;
   for(const auto& [key,resource]:d->second.slots){
    if(!resource.generation||(key.second&&resource.kind!=ResourceKind::Texture))continue;
    std::optional<uint32_t> hash;
    if(resource.kind==ResourceKind::Texture){
     const auto view=views.find(resource.handle);
     depend(DependencyKind::View,resource.handle,view==views.end()?0:view->second.id);
     if(view!=views.end()){
      depend(DependencyKind::Image,view->second.image,dependencyVersion(DependencyKind::Image,view->second.image));
     }
     if(view==views.end()||view->second.id!=resource.generation)continue;
     const auto& v=view->second;
     const auto image=images.find(v.image);
     if(image==images.end()||image->second.generation!=v.generation)continue;
     auto& img=image->second;
     const ResourceSlot slot{ResourceKind::Texture,i,key.first,key.second};
     const auto digest=v.texture2D&&img.blockBytes?imageHash(command,v.image,img,v.mip,v.layer):ImageDigest{};
     if(inspectResources)sampleImage(slot,v,img,digest);
     hash=digest.full;
     if(!hash)continue;
     // Array descriptors are valid observation targets, but never expose
     // extra elements as slot zero to the existing replacement planner.
     if(key.second)state.vertexDescriptors.push_back({slot,*hash});
     if(img.dxgi&&!v.mip&&!v.layer&&img.layers==1&&img.dimensions==2&&img.depth==1&&img.samples<=1){
      img.cacheCandidates(digest);
      const unsigned n=digest.legacy&&digest.legacy!=hash?4:2;
      for(unsigned candidate=0;candidate<n;++candidate)
       state.vertexDescriptors.push_back({slot,img.candidates[candidate],*hash});
     }
     if(key.second)continue;
    }else if(resource.kind==ResourceKind::Constant){
     depend(DependencyKind::Buffer,resource.handle,dependencyVersion(DependencyKind::Buffer,resource.handle));
     auto buffer=resource;
     if(auto offset=sets[i].offsets.find(key);offset!=sets[i].offsets.end()){
      if(offset->second>~0ull-buffer.offset)continue;
      buffer.offset+=offset->second;
     }
     hash=bufferResource(command,buffer,false,false);
    }
    if(hash){result.push_back({{resource.kind,i,key.first},*hash});}
   }
  }
  state.observedAt=graphicsEpoch;return &state;
 }
 std::optional<uint32_t> recordedBufferWord(uintptr_t command,const ResourceBinding& ref,uint64_t relative){
  if(!ref.generation||pendingOverflow.count(command))return {};
  const auto found=buffers.find(ref.handle);
  if(found==buffers.end()||found->second.generation!=ref.generation||ref.offset>=found->second.size)return {};
  const auto range=found->second.size-ref.offset;
  if(!ref.size||ref.size>range)return {};
  if(relative>ref.size||sizeof(uint32_t)>ref.size-relative)return 0u;
  if(!canReadShadow(ref.handle,found->second))return {};
  const auto offset=ref.offset+relative;
  const auto* writer=latestWrite(command,false,ref.handle,[&](const auto& write){
   return write.generation==ref.generation&&overlaps(offset,sizeof(uint32_t),write.offset,write.size);
  });
  if(!writer||offset<writer->offset||offset-writer->offset>writer->size||sizeof(uint32_t)>writer->size-(offset-writer->offset))return {};
  const auto inWrite=offset-writer->offset;
  uint32_t value;
  if(writer->bytes){std::memcpy(&value,writer->bytes->data()+inWrite,sizeof(value));}
  else if(writer->word&&inWrite%sizeof(value)==0){std::memcpy(&value,&*writer->word,sizeof(value));}
  else{return {};}
  return value;
 }
public:
 std::optional<float> recordedBufferValue(uintptr_t command,const ResourceBinding& ref,uint64_t relative){
  std::lock_guard<std::mutex> lock(m);
  const auto word=recordedBufferWord(command,ref,relative);
  if(!word)return {};
  float value;std::memcpy(&value,&*word,sizeof(value));return value;
 }
 static uint64_t evidenceNow(){
  return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
 }
 bool startEvidence(std::string label){
  std::lock_guard<std::mutex> lock(m);
  if(!inspectShaders||label.empty()||label.size()>96||evidenceWindows>=24)return false;
  if(evidenceWindow&&label==evidenceWindow->label)return false;
  const auto now=evidenceNow();
  evidenceWindow=std::make_shared<const EvidenceWindow>(EvidenceWindow{std::move(label),now,now+4000000});
  evidenceUntil.store(evidenceWindow->endUs,std::memory_order_relaxed);
  for(auto& pipelines:evidencePipelines){pipelines.clear();}
  ++evidenceWindows;return true;
 }
 bool evidenceActive()const{
  const auto until=evidenceUntil.load(std::memory_order_relaxed);
  return until&&evidenceNow()<until;
 }
 bool captureEvidence(EvidenceCall& call,bool compute){
  std::lock_guard<std::mutex> lock(m);
  if(!evidenceWindow||!call.pipeline)return false;
  const auto now=evidenceNow();
  auto& seen=evidencePipelines[compute];
  if(now>=evidenceWindow->endUs||seen.size()>=(compute?24u:64u)||!seen.insert(call.pipeline).second)return false;
  call.window=evidenceWindow;call.atUs=now;
  call.bindings.clear();
  const auto found=commands.find(call.command);
  if(found==commands.end())return true;
  const auto& state=found->second;
  const auto add=[&](const ResourceSlot& slot,ResourceBinding binding){
   if(binding.kind==ResourceKind::Constant||binding.kind==ResourceKind::Storage||binding.kind==ResourceKind::Vertex){
    const auto buffer=buffers.find(binding.handle);
    if(buffer==buffers.end()||buffer->second.generation!=binding.generation||binding.offset>=buffer->second.size)return;
    const auto available=buffer->second.size-binding.offset;
    if(binding.size==~0ull){binding.size=available;}
    if(binding.size>available)return;
   }
   EvidenceBinding item{slot,binding,resourceHash(call.command,compute,slot,false),{}};
   if(binding.kind==ResourceKind::Constant||binding.kind==ResourceKind::Storage||binding.kind==ResourceKind::Vertex){
    const auto* newest=latestWrite(call.command,false,binding.handle,[&](const auto& write){
     return write.generation==binding.generation&&overlaps(binding.offset,binding.size,write.offset,write.size);
    });
    item.writer=newest?newest->serial:buffers.at(binding.handle).writer;
   }
   if(slot.kind==ResourceKind::Constant){
    const auto max=std::min<uint64_t>(binding.size/4,256);
    for(uint64_t i=0;i<max;++i){item.words.push_back(recordedBufferWord(call.command,binding,4*i));}
    if(std::none_of(item.words.begin(),item.words.end(),[](const auto& word){return word.has_value();})){item.words.clear();}
   }
   call.bindings.push_back(std::move(item));
  };
  if(!compute){
   if(auto index=drawBindings.find(call.command);index!=drawBindings.end()){
    const auto& ib=index->second;
    if(auto buffer=buffers.find(ib.buffer);buffer!=buffers.end()&&buffer->second.generation==ib.generation&&ib.offset<buffer->second.size){
     add({ResourceKind::Index},{ResourceKind::Index,ib.buffer,ib.offset,buffer->second.size-ib.offset,ib.generation});
    }
   }
   for(unsigned i=0;i<state.vertices.size();++i){if(state.vertices[i].generation){add({ResourceKind::Vertex,0,i},state.vertices[i]);}}
  }
  const auto& sets=compute?state.compute:state.graphics;
  if(const auto pipeline=pipelines.find(sets.pipeline);pipeline!=pipelines.end()){
   for(const auto& [stage,hash]:pipeline->second.stages){
    call.bindings.push_back({{ResourceKind::Shader,0,stage},{ResourceKind::Shader},hash,{}});
   }
  }
  for(unsigned i=0;i<sets.sets.size()&&call.bindings.size()<32;++i){
   const auto& bound=sets.sets[i];
   const auto descriptorsAt=descriptors.find(bound.handle);
   if(descriptorsAt==descriptors.end()||descriptorsAt->second.generation!=bound.generation)continue;
   for(const auto& [key,binding]:descriptorsAt->second.slots){
    const ResourceSlot slot{binding.kind,i,key.first,key.second};
    if(const auto resource=descriptorResource(sets,slot)){add(slot,*resource);}
    if(call.bindings.size()>=32)break;
   }
  }
  return true;
 }
 void noteEvidence(ShaderDrawSample sample){
  std::lock_guard<std::mutex> lock(m);
  constexpr size_t maxBytes=32u<<20;
  for(auto* module:{&sample.vertex,&sample.fragment,&sample.compute}){
   if(!*module||evidenceModules.count(*module))continue;
   const auto bytes=(*module)->size()*sizeof(uint32_t);
   if(bytes>maxBytes-evidenceBytes){module->reset();continue;}
   evidenceModules.insert(*module);evidenceBytes+=bytes;
  }
  shaderDrawSamples.push_back(std::move(sample));
 }
 bool renderMatches(uintptr_t command,const RenderDraw& draw,const std::vector<ResourceMatch>& terms,bool useMapped=true){
  std::lock_guard<std::mutex> lock(m);
  for(const auto& term:terms){
   if(term.slot.kind==ResourceKind::Index){
    if(!draw.indexed)return false;
    if(std::any_of(draw.indices.begin(),draw.indices.end(),[&](const auto& index){return index.hash==term.hash&&(useMapped||index.observable);}))continue;
   }
   if(resourceHash(command,false,term.slot,useMapped&&!draw.opaque())!=term.hash)return false;
  }
  return true;
 }
 bool computeMatches(uintptr_t command,const std::vector<ResourceMatch>& terms,
                     std::optional<uint32_t> position,std::optional<uint32_t> blend){
  std::lock_guard<std::mutex> lock(m);
  return std::all_of(terms.begin(),terms.end(),[&](const auto& term){
   const auto& slot=term.slot;
   if(slot.kind==ResourceKind::Storage&&slot.set==0&&!slot.element){
    if(slot.binding==0)return position==term.hash;
    if(slot.binding==1)return blend==term.hash;
   }
   return resourceHash(command,true,slot)==term.hash;
  });
 }
 std::optional<uint32_t> liveStorage(uintptr_t command,uint64_t handle,uint64_t bytes){
  std::lock_guard<std::mutex> lock(m);return bufferResource(command,{ResourceKind::Storage,handle,0,bytes});
 }
 SkinInputIdentity skinInput(uintptr_t command,uint64_t handle,uint64_t bytes,bool validate,uint64_t offset=0){
  SkinInputIdentity identity;
  MappedHash snapshot{};
  {
   std::lock_guard<std::mutex> lock(m);
   const auto found=buffers.find(handle);
   if(found==buffers.end()||!bytes||pendingOverflow.count(command)||opaqueSkinWrites.count(command)||!found->second.bound||
      offset>found->second.size||bytes>found->second.size-offset)return {};
   const auto& input=found->second;
   if(input.skinWriteEpoch!=skinWriteEpoch&&!latestWrite(command,false,handle,[&](const auto& write){
    return write.generation==input.generation&&write.offset==offset&&write.size==bytes&&write.hash.has_value();
   }))return {};
   identity={input.generation,input.skinRevision,bytes,{},offset};
   if(!validate)return identity;
   const auto* address=host(input,offset,bytes,&snapshot.mapping);
   if(!address||latestWrite(command,false,handle,[&](const auto& write){
    return write.generation==input.generation&&overlaps(offset,bytes,write.offset,write.size);
   })){
    identity.hash=bufferResource(command,{ResourceKind::Vertex,handle,offset,bytes},true,false);
    return identity;
   }
   snapshot.generation=input.generation;snapshot.revision=input.skinRevision;
   if(const auto hash=equalMappedHash({handle,offset,bytes},input,snapshot.mapping,address)){
    identity.hash=hash;perf.count(RenderPerf::MappedEqual);return identity;
   }
   // Copy while vkUnmapMemory/vkFreeMemory cannot retire the address. CRC only traverses the owned copy.
   snapshot.data.assign(address,address+bytes);
  }
  snapshot.hash=mappedCrc(snapshot.data.data(),snapshot.data.size());
  std::lock_guard<std::mutex> lock(m);
  const auto current=buffers.find(handle);
  if(current==buffers.end()||current->second.generation!=identity.generation||
     current->second.skinRevision!=identity.revision||current->second.skinWriteEpoch!=skinWriteEpoch||
     pendingOverflow.count(command)||opaqueSkinWrites.count(command))return {};
  const auto mapping=maps.find(current->second.memory);
  if(mapping==maps.end()||mapping->second.version!=snapshot.mapping)return {};
  identity.hash=snapshot.hash;
  rememberMappedHash({handle,offset,bytes},std::move(snapshot));
  return identity;
 }
 bool equalMappedBuffer(uintptr_t command,uint64_t handle,const void* bytes,size_t length,uint64_t offset=0){
  std::lock_guard<std::mutex> lock(m);
  const auto found=buffers.find(handle);
  if(found==buffers.end()||offset>found->second.size||length>found->second.size-offset||
     found->second.skinWriteEpoch!=skinWriteEpoch||pendingOverflow.count(command)||opaqueSkinWrites.count(command))return false;
  if(latestWrite(command,false,handle,[&](const auto& write){
   return write.generation==found->second.generation&&overlaps(offset,length,write.offset,write.size);
  }))return false;
  const auto* address=host(found->second,offset,length);
  return address&&!std::memcmp(address,bytes,length);
 }
 // Inspect descriptor bounds and any provable count without synchronously reading device memory.
 std::optional<ResourceBinding> skinBufferView(uint64_t buffer,uint64_t offset,uint64_t size,uint32_t usage){
  std::lock_guard<std::mutex> lock(m);
  const auto found=buffers.find(buffer);
  if(found==buffers.end()||!found->second.generation||!found->second.ordinary||!found->second.bound||
     (found->second.usage&usage)!=usage||offset>=found->second.size)return {};
  const auto available=found->second.size-offset;
  if(size==~0ull)size=available;
  if(!size||size>available)return {};
  return ResourceBinding{ResourceKind::Storage,buffer,offset,size,found->second.generation};
 }
 bool skinRangesAlias(const ResourceBinding& first,const ResourceBinding& second){
  std::lock_guard<std::mutex> lock(m);
  const auto a=buffers.find(first.handle),b=buffers.find(second.handle);
  if(a==buffers.end()||b==buffers.end()||a->second.generation!=first.generation||b->second.generation!=second.generation)return true;
  if(a->second.memory!=b->second.memory)return false;
  if(a->second.size>UINT64_MAX-a->second.memoryOffset||b->second.size>UINT64_MAX-b->second.memoryOffset)return true;
  return overlaps(a->second.memoryOffset+first.offset,first.size,b->second.memoryOffset+second.offset,second.size);
 }
 std::optional<uint32_t> skinCount(uintptr_t command,const ResourceBinding& ref){
  std::lock_guard<std::mutex> lock(m);
  if(pendingOverflow.count(command)||opaqueSkinWrites.count(command))return {};
  const auto found=buffers.find(ref.handle);
  if(found==buffers.end()||found->second.generation!=ref.generation||ref.size!=sizeof(uint32_t))return {};
  if(latestWrite(command,false,ref.handle,[&](const auto& write){
   return write.generation==ref.generation&&overlaps(ref.offset,ref.size,write.offset,write.size);
  }))return recordedBufferWord(command,ref,0);
  if(found->second.skinWriteEpoch!=skinWriteEpoch)return {};
  const auto* bytes=host(found->second,ref.offset,ref.size);
  if(!bytes)return {};
  uint32_t count;std::memcpy(&count,bytes,sizeof(count));return count;
 }
 SkinInputIdentity skinProducer(uintptr_t command,uint64_t handle,uint64_t offset,uint64_t bytes,bool recordedOnly=false){
  std::lock_guard<std::mutex> lock(m);
  const auto buffer=buffers.find(handle);
  if(pendingOverflow.count(command)||buffer==buffers.end()||!buffer->second.bound||
     !bytes||offset>=buffer->second.size||bytes>buffer->second.size-offset)return {};
  const auto& state=buffer->second;
  const auto* last=latestWrite(command,false,handle,[&](const auto& write){
   return write.generation==state.generation&&overlaps(offset,bytes,write.offset,write.size);
  });
  if(recordedOnly&&!last)return {};
  if(const auto opaque=opaqueSkinWrites.find(command);opaque!=opaqueSkinWrites.end()&&
     (!last||size_t(last-pending.at(command).ordered.data())<opaque->second))return {};
  return {state.generation,last?last->serial:state.skinWriteEpoch==skinWriteEpoch?state.writer:0,bytes,{},offset};
 }
 // nullopt means the recording leaves this range alone. An empty identity means its last write is unproven.
 std::optional<SkinInputIdentity> skinRecordedWrite(uintptr_t command,const ResourceBinding& range){
  std::lock_guard<std::mutex> lock(m);
  const auto found=buffers.find(range.handle);
  if(pendingOverflow.count(command)||found==buffers.end()||!found->second.bound||
     found->second.generation!=range.generation||!range.size||range.offset>=found->second.size||
     range.size>found->second.size-range.offset)return SkinInputIdentity{};
  const auto* last=latestWrite(command,false,range.handle,[&](const auto& write){
   return write.generation==range.generation&&overlaps(range.offset,range.size,write.offset,write.size);
  });
  if(const auto opaque=opaqueSkinWrites.find(command);opaque!=opaqueSkinWrites.end()&&
     (!last||size_t(last-pending.at(command).ordered.data())<opaque->second))return SkinInputIdentity{};
  if(!last)return {};
  return SkinInputIdentity{range.generation,last->serial,range.size,{},range.offset};
 }
 bool skinHostMapped(const ResourceBinding& range){
  std::lock_guard<std::mutex> lock(m);
  const auto at=buffers.find(range.handle);
  return at==buffers.end()||mappedMemory.count(at->second.memory);
 }
 uint64_t skinCommittedWrite(const ResourceBinding& range,uint64_t recordedWriter,bool allowMapped=false){
  std::lock_guard<std::mutex> lock(m);
  const auto at=buffers.find(range.handle);
  if(at==buffers.end()||!at->second.bound||at->second.generation!=range.generation||
     !range.size||range.offset>=at->second.size||range.size>at->second.size-range.offset||
     (!allowMapped&&mappedMemory.count(at->second.memory))||
     at->second.skinWriteEpoch!=skinWriteEpoch||!recordedWriter||at->second.writer!=recordedWriter)return 0;
  // remember() increments this even when the same recorded command is executed a second time.
  return at->second.readVersion;
 }
 void opaqueComputeWrite(uintptr_t command){
  std::lock_guard<std::mutex> lock(m);
  opaqueSkinWrites[command]=pendingWriteCount(command);
 }
 void computeStorageWrites(uintptr_t command){
  std::lock_guard<std::mutex> lock(m);
  const auto current=commands.find(command);
  if(current==commands.end()){opaqueSkinWrites[command]=pendingWriteCount(command);return;}
  for(const auto& bound:current->second.compute.sets){
   if(!bound.handle)continue;
   const auto object=descriptors.find(bound.handle);
   if(object==descriptors.end()||object->second.generation!=bound.generation||!object->second.layout||object->second.layout->opaqueStorage){
    opaqueSkinWrites[command]=pendingWriteCount(command);return;
   }
   for(const auto& [binding,count]:object->second.layout->storage)for(unsigned element=0;element<count;++element){
    const auto key=std::make_pair(binding,element);
    const auto slot=object->second.slots.find(key);
    if(slot==object->second.slots.end()||slot->second.kind!=ResourceKind::Storage){
     opaqueSkinWrites[command]=pendingWriteCount(command);return;
    }
    const auto view=slot->second;
    const auto buffer=buffers.find(view.handle);
    const auto dynamic=bound.offsets.find(key);
    const uint64_t extra=dynamic==bound.offsets.end()?0:dynamic->second;
    if(buffer==buffers.end()||buffer->second.generation!=view.generation||view.offset>UINT64_MAX-extra){
     opaqueSkinWrites[command]=pendingWriteCount(command);return;
    }
    const auto offset=view.offset+extra;
    if(offset>=buffer->second.size){opaqueSkinWrites[command]=pendingWriteCount(command);return;}
    const auto size=view.size==UINT64_MAX?buffer->second.size-offset:view.size;
    if(!size||size>buffer->second.size-offset){opaqueSkinWrites[command]=pendingWriteCount(command);return;}
    saveBufferWrite(command,{view.handle,view.generation,offset,size,0,0,false,{}},buffer->second);
   }
  }
 }
 void queueSkinKeys(std::vector<SkinKey> keys){
  std::lock_guard<std::mutex> lock(m);
  for(auto& key:keys){if(skinKeys.size()<256){skinKeys.push_back(std::move(key));}}
 }
 std::vector<SkinKey> takeSkinKeys(){
  std::lock_guard<std::mutex> lock(m);std::vector<SkinKey> out;out.swap(skinKeys);return out;
 }
 void publishLogicStatus(std::map<std::string,ModelLogicStatus> values){
  std::lock_guard<std::mutex> lock(m);modelLogicStatus=std::move(values);
 }
 std::map<std::string,ModelLogicStatus> logicStatus(){
  std::lock_guard<std::mutex> lock(m);return modelLogicStatus;
 }
 void effectiveSkinVariables(const std::string& mod,std::map<std::string,int>& variables){
  std::lock_guard<std::mutex> lock(m);
  if(auto status=modelLogicStatus.find(mod);status!=modelLogicStatus.end()){
   for(const auto& [name,value]:status->second.variables){variables.insert_or_assign(name,value);}
  }
 }
 std::optional<std::map<std::string,float>> savedLogic(const std::string& file,const std::string& main,bool pendingOnly=false){
  const auto value=logicState(file,main,pendingOnly);
  return value?std::optional(value->values):std::nullopt;
 }
 std::shared_ptr<const LogicPersist> logicState(const std::string& file,const std::string& main,bool pendingOnly=false){
  std::lock_guard<std::mutex> lock(m);
  const auto& values=pendingOnly?pendingLogicValues:savedLogicValues;
  const auto at=values.find(file);
  return at!=values.end()&&at->second->main==main?at->second:nullptr;
 }
 void rememberLogic(const std::string& file,LogicPersist value,bool dirty){
  if(file.empty())return;
  std::lock_guard<std::mutex> lock(m);
  auto snapshot=std::make_shared<const LogicPersist>(std::move(value));
  if(dirty){savedLogicValues.insert_or_assign(file,snapshot);pendingLogicValues.insert_or_assign(file,std::move(snapshot));}
  else{savedLogicValues.try_emplace(file,std::move(snapshot));}
 }
 std::map<std::string,std::shared_ptr<const LogicPersist>> logicSaves(const std::string& dir){
  std::lock_guard<std::mutex> lock(m);
  std::map<std::string,std::shared_ptr<const LogicPersist>> out;
  for(auto it=pendingLogicValues.lower_bound(dir);it!=pendingLogicValues.end()&&it->first.rfind(dir,0)==0;++it){
   out.insert(*it);
  }
  return out;
 }
 void logicWritten(const std::string& file,const std::shared_ptr<const LogicPersist>& value){
  std::lock_guard<std::mutex> lock(m);
  auto at=pendingLogicValues.find(file);
  if(at!=pendingLogicValues.end()&&at->second==value){pendingLogicValues.erase(at);}
 }
private:
 std::vector<SkinKey> skinKeys;
 std::map<std::string,ModelLogicStatus> modelLogicStatus;
 std::map<std::string,std::shared_ptr<const LogicPersist>> savedLogicValues,pendingLogicValues;
public:
 std::shared_ptr<const SkinChoiceSnapshot> skinChoices;
 std::shared_ptr<const Profiles> activeSkins=std::make_shared<const Profiles>();
 std::shared_ptr<const SkinFrameSelection> skinFrames;
 std::atomic<uint64_t> skinMatches{0},sharedDraws{0},sharedMisses{0},originalSkinJobs{0};
 std::atomic<uint64_t> lightMapDraws{0},normalMapDraws{0};
 std::deque<std::atomic<uint64_t>> profileDraws;
 std::deque<std::array<std::atomic<uint64_t>,unsigned(SkinPhase::Total)>> skinTimes;
 void noteSkinTime(unsigned profile,SkinPhase phase){
  if(profile>=skinTimes.size())return;
  auto& slot=skinTimes[profile][unsigned(phase)];if(slot.load(std::memory_order_relaxed))return;
  const auto now=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  uint64_t absent=0;slot.compare_exchange_strong(absent,uint64_t(now),std::memory_order_relaxed);
 }
 std::array<std::atomic<uint64_t>,unsigned(SkinMiss::Total)> skinMisses{};
 std::array<std::atomic<uint64_t>,unsigned(SkinOrder::Total)> skinOrderFailures{};
 std::array<std::atomic<uint64_t>,unsigned(SkinBranch::Total)> skinBranchFailures{};
 std::deque<std::atomic<uint32_t>> skinBoneErrors; // required in high bits, live palette in low bits
 std::atomic<bool> tintOn{false};
 std::atomic<int> textureUpload{0}; // 0 waiting, 1 queued on the only graphics queue, -1 failed
 std::atomic<bool> indexedDrawSeen{false};
 std::atomic<uint64_t> deviceCreates{0},queueSubmits{0};
 std::atomic<uint64_t> gpuTextureBytes{0},gpuGeometryBytes{0},gpuEvictions{0},gpuDescriptorSets{0};
 std::atomic<uint64_t> temporaryAllocations{0},temporaryPeakBytes{0},temporaryBudgetFallbacks{0};
 std::atomic<uint64_t> computeDispatches{0},skinKernelDispatches{0},skinOutputCaptures{0};
 std::atomic<uint64_t> earlySkinMatches{0},nativeSkinReused{0},sharedPoseDraws{0};
 std::array<std::atomic<uint64_t>,2> tintDraws{},tintMisses{};
 std::atomic<uint64_t> skinDispatches{0};
 std::atomic<uint64_t> skinCrossDraws{0};
 std::atomic<uint64_t> skinHostEpoch{1};
 std::atomic<uint64_t> skinOriginalVertices{0},skinModVertices{0},skinPackedVertices{0};
 std::atomic<uint64_t> skinTrimmedDispatches{0},skinSavedVertices{0};
 std::atomic<uint64_t> skinUsageSets{0},skinUsedVertices{0},skinUsageOmitted{0};
private:
 void replaceDrawHashes(const std::vector<uint32_t>& hashes){
  auto previous=std::move(probes);probes.clear();pcIndexBytes16.clear();pcIndexBytes32.clear();
  skinIndexUploads.clear();renderIndexUploads.clear();
  indexUploadPending.store(false,std::memory_order_relaxed);
  for(uint32_t hash:hashes){
   if(auto found=previous.find(hash);found!=previous.end()){
    probes.try_emplace(hash,std::move(found->second));previous.erase(found);
   }else{probes.try_emplace(hash);}
   auto route=skinRoutes.find(hash);if(route!=skinRoutes.end()&&route->second.pcRule){pcIndexBytes16.insert(2ull*route->second.total);pcIndexBytes32.insert(4ull*route->second.total);}
   if(auto texture=renderIndexLengths.find(hash);texture!=renderIndexLengths.end()){
    pcIndexBytes16.insert(2ull*texture->second);pcIndexBytes32.insert(4ull*texture->second);
   }}
  if(hotReload){
   for(const auto& buffer:buffers)for(const auto& upload:buffer.second.matches){
    for(size_t i=0;i<upload.count;i++){
     if(auto probe=probes.find(upload.hashes[i].value);probe!=probes.end()){
      if(!probe->second.uploads){probe->second.uploads=1;}
      noteSkinIndexUpload(probe->first);
     }
    }
   }
   routesReady.store(true,std::memory_order_release);
  }else if(!routesReady.load(std::memory_order_relaxed)){
   for(auto& b:buffers){auto& uploads=b.second.matches;
    for(auto& u:uploads){
     size_t count=0;
     for(size_t i=0;i<u.count;i++)if(auto p=probes.find(u.hashes[i].value);p!=probes.end()){
      if(std::none_of(u.hashes.begin(),u.hashes.begin()+count,[&](const auto& h){return h.value==p->first;})){
       ++p->second.uploads;u.hashes[count++]=u.hashes[i];
       if(allSkins||renderTextures){noteSkinIndexUpload(p->first);}
      }
     }
     u.count=count;if(count)++st.drawProbeUploads;
    }
    uploads.erase(std::remove_if(uploads.begin(),uploads.end(),[](const auto& u){return !u.count;}),uploads.end());
   }
   if(!inspectResources&&!renderTextures&&resourceRules.empty()){
    images.clear();views.clear();shaders.clear();pipelines.clear();descriptorLayouts.clear();descriptors.clear();
    if(!logicResources){
     for(auto& resource:buffers){resource.second.signatures.clear();}
     commands.clear();pending.clear();pendingOverflow.clear();
    }
   }
   routesReady.store(true,std::memory_order_release);
  }
 }
public:
 void setDrawHashes(const std::vector<uint32_t>& hashes){
  std::lock_guard<std::mutex> l(m);replaceDrawHashes(hashes);
 }
 void publishRegistration(Registration next,const std::vector<uint32_t>& hashes){
  std::lock_guard<std::mutex> l(m);
  static_cast<Registration&>(*this)=std::move(next);
  renderDraws.clear();renderedUi.clear();renderedOriginalIni.clear();profileDraws.clear();skinTimes.clear();skinBoneErrors.clear();skinLayoutMisses.clear();
  resizeProfileStats();
  replaceDrawHashes(hashes);
 }
 void resizeProfileStats(){
  while(renderDraws.size()<renderMods.size()){
   renderDraws.emplace_back(0);renderedUi.emplace_back(0);renderedOriginalIni.emplace_back(false);
  }
  while(profileDraws.size()<skinMods.size()){
   profileDraws.emplace_back(0);skinBoneErrors.emplace_back(0);skinTimes.emplace_back();
   for(auto& time:skinTimes.back()){time.store(0,std::memory_order_relaxed);}
  }
 }
 uint64_t registryVersion=0,skinVersion=0; // guarded by registryMutex, including readers of the associated arrays
 bool probing()const{return hotReload||allSkins||renderTextures||inspectResources||!probes.empty();}
 uint64_t publicEpoch=0;
 bool publicEnabled=false; // published together with the active profiles under registryMutex
 void setRenderReplacement(bool master,const std::vector<std::string>& selected,const std::string& fit){
  if(!routesReady.load(std::memory_order_acquire))return;
  if(publicEnabled!=(master&&enabled))++publicEpoch;
  publicEnabled=master&&enabled;
  resizeProfileStats();
  auto profiles=std::make_shared<Profiles>();
  if(master&&enabled){
   for(size_t i=0;i<renderMods.size();i++){
    if(std::find(selected.begin(),selected.end(),renderMods[i])!=selected.end()){profiles->insert(unsigned(i));}
   }
  }
  std::atomic_store(&activeRenderMods,std::shared_ptr<const Profiles>(std::move(profiles)));
  renderLoadingFit.store(fit=="cover"?1:fit=="stretch"?2:0,std::memory_order_relaxed);
 }
 bool ownsRenderMod(const std::string& name)const{
  std::shared_lock<std::shared_mutex> lock(registryMutex);
  return enabled&&routesReady.load(std::memory_order_acquire)&&std::find(renderMods.begin(),renderMods.end(),name)!=renderMods.end();
 }
 void setPaimonReplacement(bool master,bool tint,const std::string& textureMod){
  if(tintHooks)tintOn.store(master&&(paimonTextureMod.empty()?tint:paimonTextureMod==textureMod),std::memory_order_relaxed);
 }
 void setSkinReplacement(bool master,bool request,const std::vector<std::string>& selected){
  resizeProfileStats();
  auto profiles=std::make_shared<Profiles>();
  if(master&&request)for(size_t i=0;i<skinMods.size();i++){
   if(std::find(selected.begin(),selected.end(),skinMods[i])!=selected.end()){profiles->insert(unsigned(i));}
  }
  if(*std::atomic_load(&activeSkins)!=*profiles){std::atomic_store(&activeSkins,std::shared_ptr<const Profiles>(std::move(profiles)));}
 }
 bool skinActive(unsigned profile)const{return std::atomic_load(&activeSkins)->count(profile)!=0;}
 unsigned skinFrame(unsigned profile)const{
  const auto frames=std::atomic_load(&skinFrames);
  return frames?frames->resolve(profile):profile;
 }
 std::shared_ptr<const SkinFrameSelection> recordingSkinFrames(uintptr_t command){
  const auto current=std::atomic_load(&skinFrames);
  if(!current)return {};
  std::lock_guard<std::mutex> lock(m);
  return pinSkinFrames(command,current);
 }
private:
 std::shared_ptr<const SkinFrameSelection> pinSkinFrames(uintptr_t command,const std::shared_ptr<const SkinFrameSelection>& current){
  if(!current)return {};
  auto& pinned=commands[command].frames;
  if(!pinned||pinned->version!=current->version){pinned=current;}
  return pinned;
 }
public:
 void noteSkinMiss(SkinMiss why){skinMisses[unsigned(why)].fetch_add(1,std::memory_order_relaxed);}
 void noteSkinOrder(SkinOrder why){
  noteSkinMiss(SkinMiss::PoseOrder);
  skinOrderFailures[unsigned(why)].fetch_add(1,std::memory_order_relaxed);
 }
 void noteSkinBranch(unsigned effects){
  noteSkinOrder(SkinOrder::BranchEffects);
  for(unsigned i=0;i<unsigned(SkinBranch::Total);++i){
   if(effects&(1u<<i)){skinBranchFailures[i].fetch_add(1,std::memory_order_relaxed);}
  }
 }
 void noteSkinLayout(unsigned profile,uintptr_t pipeline,const char* details){
  std::lock_guard<std::mutex> lock(m);
  if(skinLayoutMisses.size()<48)skinLayoutMisses.push_back({profile,pipeline,details});
 }
 std::vector<SkinLayoutMiss> takeSkinLayouts(){
  std::lock_guard<std::mutex> lock(m);
  std::vector<SkinLayoutMiss> out;out.swap(skinLayoutMisses);return out;
 }
 void noteShaderDraw(ShaderDrawSample sample){
  constexpr size_t maxBytes=8u<<20;
  std::lock_guard<std::mutex> lock(m);
  const auto words=(sample.fragment?sample.fragment->size():0)+(sample.vertex?sample.vertex->size():0);
  const auto bytes=words*sizeof(uint32_t);
  if(shaderDrawCount>=maxShaderDrawSamples||bytes>maxBytes-shaderDrawBytes)return;
  shaderDrawSamples.push_back(std::move(sample));
  ++shaderDrawCount;shaderDrawBytes+=bytes;
 }
 std::vector<ShaderDrawSample> takeShaderDraws(){
  std::lock_guard<std::mutex> lock(m);
  std::vector<ShaderDrawSample> out;out.swap(shaderDrawSamples);return out;
 }
 void setSkinChoices(const SkinChoices& choices,const SkinChoiceEdits& edits={}){
  std::atomic_store(&skinChoices,std::make_shared<const SkinChoiceSnapshot>(SkinChoiceSnapshot{choices,edits}));
 }
 bool skinBackendReady()const{return enabled&&allSkins&&textureUpload.load(std::memory_order_relaxed)==1&&indexedDrawSeen.load(std::memory_order_relaxed);}
 bool hasSkin(const std::string& name)const{
  std::shared_lock<std::shared_mutex> lock(registryMutex);
  return std::find(skinMods.begin(),skinMods.end(),name)!=skinMods.end();
 }
 void created(uint64_t buffer,uint64_t size,uint32_t usage,bool simple=true){if(!(usage&(indexUsage|transferSrc))&&!(gpuBuffersEnabled()&&(usage&(resourceUsages|transferDst)))&&!(skinnedModel&&(usage&0x20)&&skinSize(size)))return;std::lock_guard<std::mutex> l(m);Buffer b;b.size=size;b.usage=usage;b.readVersion=++resourceVersion;if(probing())b.generation=++bufferGeneration;
  if(auto old=buffers.find(buffer);old!=buffers.end()){unindexBinding(buffer,old->second);}
  b.ordinary=simple;b.shadowEligible=simple&&(usage&transferDst)&&!(usage&~readOnlyBufferUses);buffers[buffer]=std::move(b);}
 void allocatedDedicatedBuffer(uint64_t memory,uint64_t handle){
  std::lock_guard<std::mutex> lock(m);
  const auto buffer=buffers.find(handle);
  if(buffer!=buffers.end()&&buffer->second.shadowEligible){
   dedicatedBuffers.insert_or_assign(memory,std::make_pair(handle,buffer->second.generation));
  }
 }
 void freedMemory(uint64_t memory){
  std::lock_guard<std::mutex> lock(m);
  maps.erase(memory);
  mappedMemory.erase(memory);
  dedicatedBuffers.erase(memory);
  if(auto aliases=bindingsByMemory.find(memory);aliases!=bindingsByMemory.end()){
   for(const auto& [offset,handle]:aliases->second.offsets){
    (void)offset;auto& buffer=buffers.at(handle);buffer.bound=false;buffer.writer=0;buffer.matches.clear();buffer.captured=false;
    buffer.signatures.clear();++buffer.skinRevision;buffer.readVersion=++resourceVersion;
   }
   bindingsByMemory.erase(aliases);
  }
 }
 void destroyed(uint64_t buffer){std::lock_guard<std::mutex> l(m);if(auto old=buffers.find(buffer);old!=buffers.end()){
   unindexBinding(buffer,old->second);buffers.erase(old);++resourceVersion;}
  for(auto it=mappedHashes.lower_bound({buffer,0,0});it!=mappedHashes.end()&&std::get<0>(it->first)==buffer;){
   mappedHashBytes-=it->second.data.size();it=mappedHashes.erase(it);
  }}
 void bound(uint64_t buffer,uint64_t memory,uint64_t offset){
  std::lock_guard<std::mutex> l(m);auto b=buffers.find(buffer);if(b==buffers.end())return;
  unindexBinding(buffer,b->second);
  if(b->second.bound){b->second.matches.clear();b->second.captured=false;}
  b->second.memory=memory;b->second.memoryOffset=offset;b->second.bound=true;b->second.skinCrc=0;b->second.writer=0;
  ++b->second.skinRevision;b->second.signatures.clear();b->second.readVersion=++resourceVersion;b->second.skinWriteEpoch=skinWriteEpoch;
  auto& aliases=bindingsByMemory[memory];aliases.offsets.emplace(offset,buffer);aliases.widest=std::max(aliases.widest,b->second.size);
 }
 void mapped(uint64_t memory,uint64_t offset,uint64_t size,const void* p){std::lock_guard<std::mutex> l(m);
  skinHostEpoch.fetch_add(1,std::memory_order_release);
  mappedMemory.insert(memory);maps[memory]={static_cast<const uint8_t*>(p),offset,size,++resourceVersion};
 }
 void unmapped(uint64_t memory){std::lock_guard<std::mutex> l(m);maps.erase(memory);skinHostEpoch.fetch_add(1,std::memory_order_release);}
 // A copy into an index buffer: each region's source bytes, as written into the staging memory before the copy.
 void copied(uint64_t src,uint64_t dst,const Copy* regions,uint32_t count,uintptr_t command=0){
  std::lock_guard<std::mutex> l(m);auto d=buffers.find(dst);if(d==buffers.end())return;auto s=buffers.find(src);
  if(gpuBuffersEnabled()&&(d->second.usage&(resourceUsages|transferDst)))for(uint32_t i=0;i<count;i++){
   const auto& r=regions[i];if(!r.size||r.dstOffset>d->second.size||r.size>d->second.size-r.dstOffset)continue;
   std::optional<uint32_t> hash;
   if(r.size<=maxBlob)hash=bufferResource(command,{ResourceKind::Vertex,src,r.srcOffset,r.size},true);
   saveBufferWrite(command,{dst,d->second.generation,r.dstOffset,r.size,0,0,false,hash},d->second);
  }
  if(skinnedModel&&(d->second.usage&0x20)&&skinSize(d->second.size)){
   for(uint32_t i=0;i<count;i++){const auto& r=regions[i];d->second.skinCrc=0;if(r.dstOffset||r.size!=d->second.size||s==buffers.end()||!s->second.bound||r.srcOffset>s->second.size||r.size>s->second.size-r.srcOffset)continue;
    if(const auto* p=host(s->second,r.srcOffset,r.size))d->second.skinCrc=crc32c(0,p,size_t(r.size));}
  }
  if(!(d->second.usage&indexUsage))return;
  d->second.captured=true;
   for(uint32_t i=0;i<count;i++){const Copy& r=regions[i];st.copies++;
    auto& matches=d->second.matches;
    if(r.dstOffset>d->second.size||r.size>d->second.size-r.dstOffset){st.outOfRange++;continue;}
    if(!matches.empty())matches.erase(std::remove_if(matches.begin(),matches.end(),[&](const Upload& u){return r.dstOffset<u.offset+u.bytes&&u.offset<r.dstOffset+r.size;}),matches.end());
    if(s==buffers.end()||!s->second.bound){st.notMapped++;continue;}if(r.size>maxBlob){st.tooLarge++;continue;}
    if(r.srcOffset>s->second.size||r.size>s->second.size-r.srcOffset){st.outOfRange++;continue;}
    const uint8_t* p=host(s->second,r.srcOffset,r.size);if(!p){st.notMapped++;continue;}add(p,r.size,dst,d->second,r.dstOffset,"staging copy");}}
 // An index buffer bound for drawing that no copy filled: read from its mapped memory once, offset to its end.
 void indexBound(uint64_t buffer,uint64_t offset,uintptr_t command=0,int32_t indexType=-1){
  std::lock_guard<std::mutex> l(m);auto b=buffers.find(buffer);
  if(command&&probing())drawBindings.erase(command);
  if(b==buffers.end()||!b->second.bound||!(b->second.usage&indexUsage)||offset>=b->second.size)return;
  auto& dst=b->second;
  if(!dst.captured){
   dst.captured=true;uint64_t n=dst.size-offset;
   if(n>maxBlob)st.tooLarge++;
   else if(const uint8_t* p=host(dst,offset,n)){st.mappedBinds++;add(p,n,buffer,dst,offset,"mapped memory at its first bind (offset to the buffer's end)");}
   else st.notMapped++;
  }
  if(command&&(!dst.matches.empty()||gpuEnabled())&&(indexType==0||indexType==1)&&drawBindings.size()<512)
   drawBindings.emplace(command,IndexBinding{buffer,dst.generation,offset,indexType==0?2u:4u});
 }
 std::optional<ObservationIdentity> observationIdentity(uintptr_t command,const ResourceMatch& match){
  std::lock_guard<std::mutex> lock(m);
  ObservationIdentity result{match};
  const auto slot=match.slot;
  if(slot.kind==ResourceKind::Index){
   const auto at=drawBindings.find(command);if(at==drawBindings.end())return {};
   result.handle=at->second.buffer;result.generation=at->second.generation;result.offset=at->second.offset;
  }else{
   const auto cmd=commands.find(command);if(cmd==commands.end())return {};
   if(slot.kind==ResourceKind::Vertex){
    const auto& vb=cmd->second.vertices.at(slot.binding);
    result.handle=vb.handle;result.generation=vb.generation;result.offset=vb.offset;
   }else if(slot.kind==ResourceKind::Texture){
    const auto& graphics=cmd->second.graphics;
    const auto ref=descriptorResource(graphics,slot);if(!ref)return {};
    const auto& set=graphics.sets.at(slot.set);
    result.set=set.handle;result.setGeneration=set.generation;
    const auto at=views.find(ref->handle);if(at==views.end()||at->second.id!=ref->generation)return {};
    result.view=ref->handle;result.viewGeneration=ref->generation;
    const auto& v=at->second;
    result.handle=v.image;result.generation=v.generation;result.mip=v.mip;result.layer=v.layer;
   }else return {};
  }
  return result;
 }
 bool observationCurrent(const ObservationIdentity& id){
  std::lock_guard<std::mutex> lock(m);
  const auto& hit=id.resource;
  if(hit.slot.kind==ResourceKind::Texture){
   const auto set=descriptors.find(id.set);if(set==descriptors.end()||set->second.generation!=id.setGeneration)return false;
   const auto item=set->second.slots.find({hit.slot.binding,hit.slot.element});
   return item!=set->second.slots.end()&&item->second.kind==ResourceKind::Texture&&item->second.handle==id.view&&
    item->second.generation==id.viewGeneration&&textureResource(0,id.view,id.viewGeneration)==hit.raw.value_or(hit.hash);
  }
  const auto b=buffers.find(id.handle);
  if(b==buffers.end()||b->second.generation!=id.generation)return false;
  if(hit.slot.kind==ResourceKind::Vertex)
   return bufferResource(0,{ResourceKind::Vertex,id.handle,id.offset},false,false)==hit.raw.value_or(hit.hash);
  for(const auto& upload:b->second.matches)if(upload.observable&&(!id.upload||id.upload==upload.seq)){
   for(size_t i=0;i<upload.count;i++)if(upload.hashes[i].value==hit.hash)return true;
  }
  return false;
 }
 void beginCommands(uintptr_t command){std::lock_guard<std::mutex> l(m);drawBindings.erase(command);commands.erase(command);pending.erase(command);pendingOverflow.erase(command);opaqueSkinWrites.erase(command);}
 void executeCommands(uintptr_t primary,uintptr_t secondary){
  std::lock_guard<std::mutex> l(m);auto p=pending.find(secondary);
  if(pendingOverflow.count(secondary)){
   pendingOverflow.insert(primary);
   if(auto at=commands.find(primary);at!=commands.end()){invalidate(at->second,RenderPerf::DrawOverflow);}
  }
  if(primary==secondary)return;
  if(auto cmd=commands.find(primary);cmd!=commands.end()){cmd->second.compute={};}
  if(const auto opaque=opaqueSkinWrites.find(secondary);opaque!=opaqueSkinWrites.end()){
   opaqueSkinWrites[primary]=pendingWriteCount(primary)+opaque->second;
  }
  if(p!=pending.end())for(const auto& w:p->second.ordered)saveWrite(primary,w);
 }
 void submitted(uintptr_t command){std::lock_guard<std::mutex> l(m);
 if(pendingOverflow.count(command)){
  ++graphicsEpoch;
  for(auto& b:buffers){b.second.signatures.clear();b.second.writer=0;++b.second.skinRevision;}
  for(auto& i:images){i.second.hashes.clear();}
  return;
 }
  const auto opaque=opaqueSkinWrites.find(command);
  if(opaque!=opaqueSkinWrites.end()){++skinWriteEpoch;}
  auto p=pending.find(command);if(p==pending.end())return;
  for(size_t i=0;i<p->second.ordered.size();++i){
   const auto& write=p->second.ordered[i];
   if(write.image||opaque==opaqueSkinWrites.end()||i>=opaque->second){remember(write);}
  }
 }
 void updated(uintptr_t command,uint64_t dst,uint64_t offset,uint64_t size,const void* data,
              std::optional<uint32_t> fill={}){
  if(!gpuBuffersEnabled())return;
  std::lock_guard<std::mutex> l(m);auto d=buffers.find(dst);if(d==buffers.end()||offset>=d->second.size)return;
  if(size==~0ull&&!data)size=d->second.size-offset;
  if(fill){size-=size%sizeof(uint32_t);}
  if(!size||size>d->second.size-offset)return;
  std::optional<uint32_t> hash;if(data&&size<=65536)hash=crc32c(0,data,size_t(size));
  PendingWrite write{dst,d->second.generation,offset,size,0,0,false,hash};
  if(command&&(data||fill)&&canReadShadow(dst,d->second)){
   if(fill){write.word=fill;}
   else if(size==sizeof(uint32_t)){
    uint32_t word;std::memcpy(&word,data,sizeof(word));write.word=word;
   }else{
    auto& journal=pending[command];
    if(size<=maxShadowBytes-journal.shadowBytes&&journal.ordered.size()<maxResourceWrites){
     const auto* source=static_cast<const uint8_t*>(data);
     write.bytes=std::make_shared<const std::vector<uint8_t>>(source,source+size);
    }
   }
  }
  saveBufferWrite(command,write,d->second);
 }
 void imageCreated(uint64_t handle,unsigned width,unsigned height,unsigned mips,unsigned layers,unsigned bw,unsigned bh,unsigned bytes,
                   unsigned format=0,unsigned dimensions=2,unsigned depth=1,unsigned samples=0,unsigned usage=0,unsigned dxgi=0){
  std::lock_guard<std::mutex> l(m);
  images.insert_or_assign(handle,Image{width,height,mips,layers,bw,bh,bytes,format,++bufferGeneration,{},++resourceVersion,
                                      dimensions,depth,samples,usage,dxgi});
 }
 void imageDestroyed(uint64_t handle){std::lock_guard<std::mutex> l(m);if(images.erase(handle)){++resourceVersion;}}
 void imageView(uint64_t handle,uint64_t image,unsigned mip,unsigned layer,bool texture2D=true){std::lock_guard<std::mutex> l(m);views.erase(handle);
  ++resourceVersion;
  auto i=images.find(image);if(i!=images.end()&&mip<i->second.mips&&layer<i->second.layers)views.emplace(handle,View{image,i->second.generation,++bufferGeneration,mip,layer,texture2D});}
 void viewDestroyed(uint64_t handle){std::lock_guard<std::mutex> l(m);if(views.erase(handle)){++resourceVersion;}}
 void imageChanged(uintptr_t command,uint64_t dst,unsigned mip,unsigned levels,unsigned layer,unsigned layers){
  if(!gpuEnabled())return;
  std::lock_guard<std::mutex> l(m);auto target=images.find(dst);if(target==images.end())return;const auto& image=target->second;
  if(mip>=image.mips||layer>=image.layers)return;
  if(inspectResources)++imageGpuWrites;
  for(unsigned i=0;i<std::min(levels,image.mips-mip);i++)for(unsigned j=0;j<std::min(layers,image.layers-layer);j++)
   saveWrite(command,{dst,image.generation,0,0,mip+i,layer+j,true,{}});
 }
 void copiedTexture(uintptr_t command,uint64_t src,uint64_t dst,const ImageCopy& from,const ImageCopy& to){
  if(!gpuEnabled())return;
  std::lock_guard<std::mutex> lock(m);
  const auto target=images.find(dst);
  if(target==images.end()||to.mip>=target->second.mips||to.layer>=target->second.layers)return;
  const auto& image=target->second;
  const auto source=images.find(src);
  const auto full=[](const Image& img,const ImageCopy& r){
   return r.whole&&r.mip<img.mips&&r.layer<img.layers&&
          r.width==std::max(1u,img.width>>r.mip)&&r.height==std::max(1u,img.height>>r.mip);
  };
  ImageDigest hash;
  if(!pendingOverflow.count(command)&&source!=images.end()&&image.format&&source->second.format==image.format&&
     from.width==to.width&&from.height==to.height&&full(image,to)&&full(source->second,from)){
   hash=imageHash(command,src,source->second,from.mip,from.layer);
  }
  PendingWrite result{dst,image.generation,0,0,to.mip,to.layer,true,hash.full};
  if(inspectResources)++imageCopies;
  result.legacy=hash.legacy;saveWrite(command,result);
 }
 void copiedImage(uintptr_t command,uint64_t src,uint64_t dst,const ImageCopy& copy){
  if(!gpuEnabled())return;
  std::lock_guard<std::mutex> l(m);const auto target=images.find(dst);if(target==images.end())return;
  auto& image=target->second;if(copy.mip>=image.mips||copy.layer>=image.layers)return;
  PendingWrite result{dst,image.generation,0,0,copy.mip,copy.layer,true,{}};
  const unsigned w=std::max(1u,image.width>>copy.mip),h=std::max(1u,image.height>>copy.mip);
  const auto source=buffers.find(src);
  const auto bw=image.blockWidth,bh=image.blockHeight;
  if((copy.whole||copy.rectangle)&&copy.x<w&&copy.y<h&&copy.width&&copy.height&&
     copy.width<=w-copy.x&&copy.height<=h-copy.y&&source!=buffers.end()&&image.blockBytes&&bw&&bh&&
     copy.x%bw==0&&copy.y%bh==0&&(!(copy.width%bw)||copy.width==w-copy.x)&&(!(copy.height%bh)||copy.height==h-copy.y)){
   const auto cols=[&](unsigned n){return (uint64_t(n)+bw-1)/bw*image.blockBytes;};
   const auto bytes=cols(copy.width),pitch=cols(copy.rowLength?copy.rowLength:copy.width);
   const auto rows=(uint64_t(copy.height)+bh-1)/bh,layerRows=(uint64_t(copy.layerStrideRows?copy.layerStrideRows:copy.height)+bh-1)/bh;
   const auto rowBytes=cols(w),total=rowBytes*((uint64_t(h)+bh-1)/bh);
   const auto size=source->second.size;
   if(bytes<=pitch&&pitch<=maxBlob&&rows<=layerRows&&layerRows<=maxBlob&&total<=maxBlob&&copy.offset<=size&&
      copy.layerIndex<=(size-copy.offset)/(pitch*layerRows)){
    const auto offset=copy.offset+copy.layerIndex*pitch*layerRows;
    const auto n=(rows-1)*pitch+bytes;
    const bool complete=copy.width==w&&copy.height==h;
    result.total=uint32_t(total);result.prefix=uint32_t(std::min(total,uint64_t(w)*h));
    if(n<=maxBlob&&n<=size-offset&&!pendingOverflow.count(command)){
     const auto* prior=latestWrite(command,false,src,[&](const auto& write){
      return write.generation==source->second.generation&&overlaps(offset,n,write.offset,write.size);
     });
     const auto* data=prior?nullptr:host(source->second,offset,n);
     if(prior&&prior->bytes&&prior->offset==offset&&prior->bytes->size()>=n)data=prior->bytes->data();
     if(data&&(complete||rows<=4096)){
      uint32_t digest=0;
      std::shared_ptr<std::vector<Tile>> tiles;
      if(!complete)tiles=std::make_shared<std::vector<Tile>>();
      for(uint64_t row=0;row<rows;row++){
       const auto* ptr=data+row*pitch;
       uint32_t start=uint32_t((row+copy.y/bh)*rowBytes+(copy.x/bw)*image.blockBytes);
       const auto chunk=[&](uint32_t length){
        digest=crc32c(tiles?0:digest,ptr,length);
        if(tiles)tiles->push_back({start,length,digest});
        ptr+=length;start+=length;
       };
       uint32_t left=uint32_t(bytes);
       if(image.dxgi&&!copy.mip&&result.prefix<total&&start<result.prefix&&result.prefix<=start+left){
        left-=result.prefix-start;chunk(result.prefix-start);
        if(!tiles)result.legacy=digest;
       }
       if(left)chunk(left);
      }
      if(tiles)result.tiles=std::move(tiles);
      else result.hash=digest;
     }else if(complete&&pitch==bytes)result.hash=bufferResource(command,{ResourceKind::Storage,src,offset,n},true,false);
    }
   }
  }
  if(inspectResources){++imageUploads;if(result.tiles)++imageTiles;else if(!result.hash)++imageUnknown;}
  saveWrite(command,result);
 }
 void shaderCreated(uint64_t handle,const void* data,size_t size){std::lock_guard<std::mutex> l(m);shaders.erase(handle);
  if(data&&size&&size<=maxBlob)shaders.emplace(handle,crc32c(0,data,size));}
 void shaderDestroyed(uint64_t handle){std::lock_guard<std::mutex> l(m);shaders.erase(handle);}
 void pipelineCreated(uint64_t handle,uint64_t layout,const std::vector<std::pair<unsigned,uint64_t>>& stages){std::lock_guard<std::mutex> l(m);
  auto& pipeline=pipelines[handle];pipeline={layout,{},++resourceVersion};
  for(const auto& stage:stages)if(auto s=shaders.find(stage.second);s!=shaders.end())pipeline.stages[stage.first]=s->second;}
 void pipelineDestroyed(uint64_t handle){std::lock_guard<std::mutex> l(m);if(pipelines.erase(handle)){++resourceVersion;}}
 void bindPipeline(uintptr_t command,bool compute,uint64_t handle){std::lock_guard<std::mutex> l(m);auto& c=commands[command];
  auto& target=compute?c.compute:c.graphics;
  if(!compute&&target.pipeline!=handle){invalidate(c,RenderPerf::DrawBinding);}
  target.pipeline=handle;}
 void bindVertex(uintptr_t command,unsigned slot,uint64_t handle,uint64_t offset,uint64_t size=~0ull){
  if(slot>=32)return;
  std::lock_guard<std::mutex> l(m);auto b=buffers.find(handle);
  auto& state=commands[command];
  const auto generation=b==buffers.end()?0:b->second.generation;
  const auto& old=state.vertices[slot];
  if(std::tie(old.handle,old.offset,old.size,old.generation)!=std::tie(handle,offset,size,generation)){invalidate(state,RenderPerf::DrawBinding);}
  state.vertices[slot]={ResourceKind::Vertex,handle,offset,size,generation};
 }
 void descriptorLayout(uint64_t layout,std::vector<DescriptorKey> entries,std::map<unsigned,unsigned> counts,
                       std::map<unsigned,unsigned> storage={},bool opaqueStorage=false){std::sort(entries.begin(),entries.end());
  auto definition=std::make_shared<const DescriptorLayout>(DescriptorLayout{std::move(entries),std::move(counts),std::move(storage),opaqueStorage});
  std::lock_guard<std::mutex> l(m);descriptorLayouts[layout]=std::move(definition);}
 void descriptorLayoutDestroyed(uint64_t layout){std::lock_guard<std::mutex> l(m);descriptorLayouts.erase(layout);}
 void descriptorAllocated(uint64_t handle,uint64_t pool,uint64_t layout){std::lock_guard<std::mutex> l(m);DescriptorSet set{++bufferGeneration,pool};
  if(auto i=descriptorLayouts.find(layout);i!=descriptorLayouts.end())set.layout=i->second;
  set.readVersion=++resourceVersion;
  descriptors.insert_or_assign(handle,std::move(set));}
 void descriptorReleased(uint64_t handle){std::lock_guard<std::mutex> l(m);if(descriptors.erase(handle)){++resourceVersion;}}
 void descriptorPoolReset(uint64_t pool){std::lock_guard<std::mutex> l(m);for(auto d=descriptors.begin();d!=descriptors.end();)if(d->second.pool==pool){d=descriptors.erase(d);++resourceVersion;}else ++d;}
 void descriptorWrite(uint64_t handle,unsigned binding,unsigned element,ResourceBinding resource){std::lock_guard<std::mutex> l(m);
  auto d=descriptors.find(handle);if(d==descriptors.end())return;const auto key=std::make_pair(binding,element);
  d->second.readVersion=++resourceVersion;
  if(!d->second.layout)return;
  const auto& counts=d->second.layout->counts;auto n=counts.find(binding);
  if(n==counts.end()||element>=n->second){d->second.slots.clear();return;}
  if(resource.kind==ResourceKind::Texture){auto v=views.find(resource.handle);if(v!=views.end())resource.generation=v->second.id;}
  else{auto b=buffers.find(resource.handle);if(b!=buffers.end())resource.generation=b->second.generation;}
  if(resource.generation&&(d->second.slots.size()<256||d->second.slots.count(key)))d->second.slots[key]=resource;else d->second.slots.erase(key);}
 void descriptorUnknown(uint64_t handle){std::lock_guard<std::mutex> l(m);auto d=descriptors.find(handle);if(d!=descriptors.end()){d->second.slots.clear();d->second.readVersion=++resourceVersion;}}
 void descriptorCopy(uint64_t source,unsigned srcBinding,unsigned srcElement,
                     uint64_t destination,unsigned dstBinding,unsigned dstElement,unsigned count){
  std::lock_guard<std::mutex> l(m);
  auto dst=descriptors.find(destination);
  if(dst==descriptors.end())return;
  dst->second.readVersion=++resourceVersion;
  auto fits=[&](const DescriptorSet& set,unsigned binding,unsigned start){
   if(!set.layout)return false;
   const auto found=set.layout->counts.find(binding);
   return found!=set.layout->counts.end()&&start<=found->second&&count<=found->second-start;
  };
  if(!count||count>256||!fits(dst->second,dstBinding,dstElement)){
   dst->second.slots.clear();return; // a copy across consecutive bindings is not represented by one slot range
  }
  const auto src=descriptors.find(source);
  const bool known=src!=descriptors.end()&&fits(src->second,srcBinding,srcElement);
  std::vector<std::optional<ResourceBinding>> values(count);
  if(known)for(unsigned j=0;j<count;j++){
   const auto v=src->second.slots.find({srcBinding,srcElement+j});
   if(v!=src->second.slots.end()){values[j]=v->second;}
  }
  for(unsigned j=0;j<count;j++){
   const auto key=std::make_pair(dstBinding,dstElement+j);
   if(values[j]){dst->second.slots.insert_or_assign(key,*values[j]);}
   else{dst->second.slots.erase(key);}
  }
 }
 void bindDescriptors(uintptr_t command,bool compute,uint64_t layout,unsigned first,const uint64_t* sets,unsigned count,const uint32_t* offsets,unsigned offsetCount){
  std::lock_guard<std::mutex> l(m);auto& c=commands[command];auto& b=compute?c.compute:c.graphics;
  const auto changed=[&]{if(!compute){invalidate(c,RenderPerf::DrawBinding);}};
  if(b.layout!=layout){b.sets={};b.layout=layout;changed();}
  const auto resetTrailing=[&](unsigned first){
   for(unsigned j=first;j<b.sets.size();j++){if(b.sets[j].handle){changed();b.sets[j]={};}}
  };
  unsigned consumed=0;
  for(unsigned i=0;i<count&&first+i<b.sets.size();i++){
   auto& to=b.sets[first+i];auto set=descriptors.find(sets[i]);
   if(set==descriptors.end()||!set->second.layout){resetTrailing(first+i);return;}
   const auto& dynamic=set->second.layout->dynamic;
   if(dynamic.size()>offsetCount-consumed||(!offsets&&!dynamic.empty())){resetTrailing(first+i);return;}
   bool same=to.handle==sets[i]&&to.generation==set->second.generation&&to.offsets.size()==dynamic.size();
   for(size_t j=0;same&&j<dynamic.size();j++){
    const auto old=to.offsets.find(dynamic[j]);
    same=old!=to.offsets.end()&&old->second==offsets[consumed+j];
   }
   if(same){consumed+=unsigned(dynamic.size());continue;}
   changed();to={};
   to.handle=sets[i];to.generation=set->second.generation;
   for(const auto& key:dynamic)to.offsets.emplace(key,offsets[consumed++]);
  }
 }
 void observeResources(uintptr_t command,bool compute){std::lock_guard<std::mutex> l(m);sampleResources(command,compute);}
 std::vector<ResourceSample> takeResourceSamples(){
  std::lock_guard<std::mutex> l(m);
  std::vector<ResourceSample> result;result.swap(resourceSamples);
  // Deduplication is per reporting window, not per game session.
  for(auto& seen:sampled)if(seen.size()>=192)seen.clear();
  windowSamples.fill(0);sampleLimit=6;
  return result;
 }
 std::deque<std::string> takeImageSamples(){
  std::lock_guard<std::mutex> l(m);std::deque<std::string> out;out.swap(imageSamples);
  if(imageUploads||imageCopies||imageGpuWrites){
   out.push_front("uploads="+std::to_string(imageUploads)+" split="+std::to_string(imageTiles)+
    " unreadable="+std::to_string(imageUnknown)+" copies="+std::to_string(imageCopies)+" other_writes="+std::to_string(imageGpuWrites));
   imageUploads=imageTiles=imageUnknown=imageCopies=imageGpuWrites=0;
  }
  return out;
 }
 bool skinSource(uint64_t buffer,uint64_t n,uint32_t expected){
  std::lock_guard<std::mutex> l(m);auto it=buffers.find(buffer);if(it==buffers.end()||it->second.size!=n||!it->second.bound||!(it->second.usage&0x20))return false;
  auto& b=it->second;if(!b.skinCrc){if(const auto* p=host(b,0,n)){auto crc=crc32c(0,p,size_t(n));if(crc==expected)b.skinCrc=crc;}}
  return b.skinCrc==expected;
 }
 int drawIndexed(uintptr_t command,uint32_t count,uint32_t instances,uint32_t first,int32_t baseVertex,uint32_t firstInstance,SkinHit* skin=nullptr,std::vector<IndexIdentity>* identities=nullptr){
  if(!count||!instances)return -1;
  std::lock_guard<std::mutex> l(m);
  if(!st.indexedDraws)indexedDrawSeen.store(true,std::memory_order_relaxed);
  st.indexedDraws++;
  if(!routesReady.load(std::memory_order_acquire))return -1;
  sampleResources(command,false,first,count);
  auto binding=drawBindings.find(command);if(binding==drawBindings.end())return -1;
  const auto& state=binding->second;
  auto buffer=buffers.find(state.buffer);if(buffer==buffers.end()||buffer->second.generation!=state.generation)return -1;
  uint64_t begin=uint64_t(first)*state.width,bytes=uint64_t(count)*state.width;
  if(begin+bytes>buffer->second.size-state.offset)return -1;
  begin+=state.offset;
  int part=-1;
  bool conflict=false,compatConflict=false,iniChecked=false;
  SkinHit compatibility;
  std::shared_ptr<const SkinFrameSelection> pinned;
  bool frameRead=false;
  auto accept=[&](SkinHit& hit,unsigned profile,unsigned slot,uint32_t relative,bool& ambiguous,std::optional<uint32_t> hash={}){
   if(!frameRead){pinned=pinSkinFrames(command,std::atomic_load(&skinFrames));frameRead=true;}
   if(pinned){profile=pinned->resolve(profile);}
   if(hit&&(hit.profile!=profile||hit.slot!=slot)){
    const bool previous=skinActive(hit.profile),next=skinActive(profile);
    if(previous&&!next)return;
    if(hotReload&&previous&&next&&skinMods[hit.profile]!=skinMods[profile]){
     if(hit.profile<profile)return;
     ambiguous=false;
     hit={profile,slot,relative,count,hash};return;
    }
    ambiguous=previous==next;
   }
   hit={profile,slot,relative,count,hash};
  };
  if(skin&&allSkins&&!baseVertex&&count%3==0)for(const auto& rule:resourceRules){
   const auto& d=rule.draw;
   if(!skinActive(d.profile)||(d.first>=0&&first!=d.first)||(d.count>=0&&count!=d.count))continue;
   if(std::all_of(rule.all.begin(),rule.all.end(),[&](const auto& term){return resourceHash(command,false,term.slot)==term.hash;}))
    accept(*skin,d.profile,d.slot,first,conflict);
  }
  for(const auto& upload:buffer->second.matches){
   if(begin<upload.offset||begin+bytes>upload.offset+upload.bytes||(begin-upload.offset)%state.width)continue;
   for(size_t i=0;i<upload.count;i++){
    if(!(upload.hashes[i].widths&(state.width==2?1:2)))continue;
    const auto hash=upload.hashes[i].value;auto probe=probes.find(hash);if(probe==probes.end())continue;
    if(identities){identities->push_back({hash,uint32_t((begin-upload.offset)/state.width),uint32_t(upload.bytes/state.width),
                                         upload.observable&&!pendingOverflow.count(command)&&upload.bytes%state.width==0,upload.seq,upload.dataHash});}
    auto& draws=probe->second.draws;
    if(skin&&allSkins){
     const auto relative=uint32_t((begin-upload.offset)/state.width);
     const auto rules=iniSkinRules.find(hash);
     if(rules!=iniSkinRules.end()){
      iniChecked=true;
      for(const auto& rule:rules->second){
       if(baseVertex||count%3||upload.bytes%state.width)continue;
       if(rule.first>=0?relative!=rule.first:(relative||uint64_t(count)*state.width!=upload.bytes))continue;
       if(rule.count>=0&&count!=rule.count)continue;
       accept(*skin,rule.profile,rule.slot,relative,conflict,hash);
      }
     }
     auto route=skinRoutes.find(hash);
     if(!baseVertex&&instances==1&&route!=skinRoutes.end()&&upload.bytes==uint64_t(route->second.total)*state.width){
      const auto& r=route->second;const auto sub=std::find(r.ranges.begin(),r.ranges.end(),std::make_pair(relative,count));
      if(sub!=r.ranges.end())accept(compatibility,r.profile,unsigned(sub-r.ranges.begin()),relative,compatConflict);
     }
    }
    if(tintOn.load(std::memory_order_relaxed)){
     const int hit=paimonTintPart(hash,upload.bytes,uint32_t((begin-upload.offset)/state.width),count,state.width,instances,baseVertex,firstInstance);
     if(hit>=0)part=hit;
    }
    if(draws.size()==maxDrawsPerHash||std::any_of(draws.begin(),draws.end(),[&](const Draw& d){return d.upload==upload.seq&&d.bindOffset==state.offset&&d.indexBits==8*state.width&&d.first==first&&d.count==count&&d.instances==instances&&d.baseVertex==baseVertex&&d.firstInstance==firstInstance;}))continue;
    draws.push_back({upload.seq,state.buffer,upload.offset,state.offset,first,uint32_t((begin-upload.offset)/state.width),count,instances,firstInstance,baseVertex,8*state.width,hash});
   }
   break;
  }
  if(skin){
   if(conflict){*skin={};noteSkinMiss(SkinMiss::Ambiguous);}
   else if(!*skin){
    if(iniChecked)noteSkinMiss(SkinMiss::DrawRange);
    else if(compatConflict)noteSkinMiss(SkinMiss::Ambiguous);
    else *skin=compatibility;
   }
  }
  return part;
 }
 std::vector<Draw> takeDraws(){std::lock_guard<std::mutex> l(m);std::vector<Draw> draws;for(auto& kv:probes){auto& p=kv.second;draws.insert(draws.end(),p.draws.begin()+p.reported,p.draws.end());p.reported=p.draws.size();}return draws;}
 std::vector<DrawStats> drawStats(){std::lock_guard<std::mutex> l(m);std::vector<DrawStats> out;for(const auto& kv:probes)out.push_back({kv.first,kv.second.uploads,kv.second.draws.size()});return out;}
 void resolvedName(bool wrapped){std::lock_guard<std::mutex> l(m);st.resolved++;if(wrapped)st.wrapped++;}
 void installed(bool ok,const std::string& error){std::lock_guard<std::mutex> l(m);st.installed=ok;st.error=error;enabled=ok;}
 std::vector<Blob> take(){std::lock_guard<std::mutex> l(m);std::vector<Blob> r;r.swap(out);return r;}
 Stats stats(){std::lock_guard<std::mutex> l(m);return st;}
};
inline Tracker& tracker(){static Tracker t;return t;}
}
// vk_hook.cpp (Android only): hooks the Vulkan loader's lookups; detail says what was hooked or why not.
namespace ms::vkhook {
bool install(std::string& detail);
void preparePaimonTextures(const std::string& modelDir,bool skin=false);
void configureVulkanProbes(std::vector<uint32_t> probes);
std::string missingPublicLibraries(const std::string& shared,const std::string& converted);
void stageVulkanRegistry(const std::string& shared,const std::vector<std::string>& selected,const std::vector<std::string>& compatibility);
std::vector<std::string> publishVulkanRegistry(bool enabled,const std::vector<std::string>& selected,
                                             const std::vector<std::string>& compatibility,const std::string& fit);
}
