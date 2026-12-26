#pragma once
#include "vk_public_audit.hpp"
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
// Match resolves the active IB rules in Vulkan. Only collect/full export upload
// records for Unity mesh correlation. Hot reload keeps all PC width variants
// even with diagnostics off so a newly enabled rule can match resident buffers.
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
inline std::vector<Hash> ibHashes(const uint8_t* p,size_t n){std::vector<Hash> out;out.reserve(12);hashFormat(p,n,0,out);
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
// Diagnostic evidence for the original indexed call, independent of replacement rules.
// Ranges are only candidate filters. They never identify a character or drive replacement.
using LodRange=std::tuple<uint32_t,uint32_t,uint32_t>; // total indices, relative first, count
struct LodDraw {
 Draw draw;
 uint64_t generation;
 uint32_t total,raw;
 std::optional<uint32_t> ruleHash;
};
struct DrawStats {uint32_t hash=0;uint64_t uploads=0;size_t draws=0;};
struct SkinHit {
 unsigned profile=~0u,slot=0;uint32_t first=0,count=0;
 std::optional<uint32_t> iniHash{};
 bool skipRemainder=false;
 bool emptySegmentOnly=false;
 explicit operator bool()const{return profile!=~0u;}
};
struct SkinRoute {uint32_t hash=0,total=0;unsigned profile=0;std::vector<std::pair<uint32_t,uint32_t>> ranges;bool pcRule=false;};
struct IniSkinRule {
 unsigned profile=0,slot=0;int64_t first=-1,count=-1;
 // A verified hash-wide skip owns only ranges without an authored segment.
 std::shared_ptr<const std::set<uint32_t>> excludedFirst{};
 // Explicit segments without packed geometry must still run their live IB check.
 std::shared_ptr<const std::set<uint32_t>> unpackedFirst{};
};
enum class ResourceKind : uint8_t {Index,Vertex,Texture,Shader,Constant,Storage,Total};
struct ResourceSlot {
 ResourceKind kind;uint32_t set=0,binding=0,element=0;
 bool operator==(const ResourceSlot& other)const{return std::tie(kind,set,binding,element)==std::tie(other.kind,other.set,other.binding,other.element);}
 bool operator<(const ResourceSlot& other)const{return std::tie(kind,set,binding,element)<std::tie(other.kind,other.set,other.binding,other.element);}
};
struct ResourceMatch {ResourceSlot slot;uint32_t hash;std::optional<uint32_t> raw{};};
struct TextureAlias {uint32_t pc,format,width,height,mips;};
using TextureAliases=std::unordered_map<uint32_t,TextureAlias>;
struct ObservationIdentity {
 ResourceMatch resource;
 uint64_t handle=0,generation=0,offset=0,view=0,viewGeneration=0,set=0,setGeneration=0,upload=0;
 unsigned mip=0,layer=0;
 uint64_t size=~0ull;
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
 std::vector<uint8_t> excluded{};
 uint64_t choiceRevision=0;
 bool allows(unsigned profile)const{return profile>=excluded.size()||!excluded[profile];}
 unsigned resolve(unsigned profile)const{return profile<profiles.size()?profiles[profile]:profile;}
};
struct TextureLodSegment {std::string ib;uint32_t first,count;};
struct Registration {
 // Only explicit index-buffer segments of registered texture programs.
 std::map<std::string,std::vector<TextureLodSegment>> textureLodSegments;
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
// Identity of the input streams, never the hash of a changing skinned output.
struct VertexOrigin {
 uint64_t offset=0,size=0,queue=0,epoch=0,session=0;
 std::array<std::optional<uint32_t>,2> raw{};
};
struct VertexObservation {
 uint64_t version=0;
 RenderDraw draw;
 ResourceBinding vertex{},index{},auxiliary{};
 bool usesPosition=true;unsigned auxiliaryStride=0;
 std::vector<ObservationIdentity> direct;
 uint64_t selection=0;
 std::optional<VertexOrigin> origin;
};
// An atlas is not a texture alias. Its PC identity is valid only for a
// verified shader pair and the triangles consumed by this particular draw.
struct AtlasRegion {
 TextureAlias shape{};
 std::vector<std::array<uint32_t,4>> rects;
};
struct AtlasLayout {uint32_t binding,offset,stride;};
struct AtlasDraw {
 AtlasLayout layout;
 ResourceBinding vertices,indices;
 uint32_t width,count,first;
 int32_t base;
};
// Frozen descriptor identity, including dynamic offset and the writer observed
// at the draw. An allocation handle on its own cannot identify a UI field.
struct ObservedUniform {
 ResourceSlot slot{};
 ResourceBinding descriptor{},bound{},hostSource{};
 uint64_t set=0,setGeneration=0,relative=0,writer=0,mapping=0;
 std::optional<uint32_t> word{};
 bool transferable=false;
 explicit operator bool()const{return bound.generation!=0;}
};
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
struct EvidenceUniform {
 ObservedUniform id;
 std::vector<uint32_t> words;
 const char* source="unsubmitted";
};
struct EvidenceBinding {
 ResourceSlot slot;ResourceBinding resource;
 std::optional<uint32_t> hash;
 std::vector<std::optional<uint32_t>> words;
 uint64_t writer=0;
 uint32_t width=0,height=0,mips=0,layers=0,format=0,mip=0,layer=0;
 uint64_t set=0,setGeneration=0;
 uint32_t dynamic=0;
 std::shared_ptr<EvidenceUniform> uniform{};
};
struct EvidenceReceipt {
 uint64_t id=0,queue=0,submittedOrder=0; // published by submitUs, immutable after first submit
 std::atomic<uint64_t> submitUs{0};
 std::atomic<uint64_t> submittedCount{0};
 std::vector<std::weak_ptr<EvidenceUniform>> uniforms;
 unsigned fillUniforms=0,probeUniforms=0;
};
struct EvidenceWindow {std::string label;uint64_t startUs,endUs;};
struct EvidenceField {ResourceSlot slot;uint32_t byte;};
struct EvidenceCall {
 enum Kind {Draw,DrawIndexed,DrawIndirect,DrawIndexedIndirect,Dispatch,DispatchIndirect,DrawMulti,DrawMultiIndexed} kind;
 uint64_t command=0,pipeline=0,atUs=0;
 std::array<uint64_t,6> arguments{};
 uint32_t indirectEntry=0;
 std::shared_ptr<const EvidenceWindow> window;
 std::vector<EvidenceBinding> bindings;
 std::shared_ptr<EvidenceReceipt> recording{};
 std::optional<EvidenceField> waterMode{};
 std::optional<ResourceMatch> textureProbe{};
 uint64_t windowCall=0; // ordinal includes draws skipped by the sampler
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
 struct ProbeContext {
  bool geometryEnabled=false;
  enum Depth { Unknown, Empty, Bound } depth=Unknown;
  uint32_t format=0,usage=0,samples=0,width=0,height=0,layout=0;
 };
 std::optional<ProbeContext> probe{};
};
enum class SkinMiss : unsigned {DrawRange,Ambiguous,Graphics,SkinOutput,Bones,Resources,Pose,VertexBindings,Material,ComputeDescriptors,Logic,PoseOrder,InputEvidence,PaletteLayout,OutputBudget,OutputAllocation,SkinSet,Total};
enum class SkinHostReject : unsigned {Untracked,Wait,Mapping,Sync,Fence,Query,Total};
enum class SkinSync : unsigned {Idle,Event,Query,Fence,HostWait,Semaphore,UnknownRange,Total};
enum class SkinOrder : unsigned {Ready,Recording,Previous,SubmitContext,HostAccess,MissingWriter,Overwritten,Identity,BranchEffects,Coverage,Total};
enum class SkinBranch : unsigned {IniParams,ImageCopy,BufferCopy,Clear,Output,Compute,TexFx,Total};
inline constexpr const char* skinBranchNames[]={"customshader_iniparams","image_copy","buffer_copy","clear","attachment_binding","customshader_compute","texfx_layers"};
static_assert(std::size(skinBranchNames)==unsigned(SkinBranch::Total));
constexpr unsigned skinBranchBit(SkinBranch effect){return 1u<<unsigned(effect);}
enum class SkinPhase : unsigned {Index,Textures,Association,Pose,FirstDraw,Recorded,Total};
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
struct SkinKey {std::string mod,section;size_t file=0;int select=-1,hold=0;bool back=false;uint64_t seq=0,expires=0;bool debug=false;};
struct LogicKeyState {std::string name;int current=-1;bool active=false,matches=false;size_t file=0;int available=-1,choices=-1;};
struct ModelLogicStatus {std::vector<LogicKeyState> keys;std::map<std::string,int> variables;uint64_t seq=0;std::string result{};};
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
// Two bits per PS binding, in binding order. This is a material routing key,
// never a PC shader identity or a filter for unrelated INI expressions.
// D/L/N/ramp retain their original indices. The two GIMI effect inputs are
// independent of the shadow ramp and never participate in standard permutations.
struct MaterialTextureSlots:std::array<std::optional<ResourceSlot>,6>{
 const auto& named(size_t role)const{return (*this)[role<3?role:role+1];}
 bool inferredNormal=false;
 void invalidateRoute(){
  if(inferredNormal)(*this)[2].reset();
  inferredNormal=false;order=0;(*this)[4].reset();(*this)[5].reset();
 }
 uint32_t order=0;
 uint32_t requiredImages()const{
  uint32_t mask=0;
  for(uint32_t bits=order,i=0;bits;bits>>=2,++i)if(bits&3)mask|=1u<<i;
  return mask;
 }
};
// The packaged normal family takes XZ from the base UV, then XYZ at the
// same UV and two complementary offsets. Only consider an unnamed sampler
// with this complete data flow. A high binding or four reads alone say nothing.
struct PackedNormalReads {
 uint32_t base=0,offset=0;
 unsigned reads=0,pattern=0;
 void load(const uint32_t* op,size_t left){
  constexpr auto instruction=[](unsigned words,unsigned opcode){return (words<<16)|opcode;};
  const auto step=reads++;
  if(step>=4||left<(step?28u:27u)||op[0]!=instruction(4,61))return;
  const auto* coord=op+4;
  const auto* uv=coord+4;
  const auto* sample=uv+7;
  const auto* value=sample+5;
  if(coord[0]!=instruction(4,61)||uv[0]!=instruction(7,79)||uv[3]!=coord[2]||uv[4]!=coord[2]||
     sample[0]!=instruction(5,87)||sample[3]!=op[2]||sample[4]!=uv[2]||
     value[0]!=instruction(step?8:7,79)||value[3]!=sample[2]||value[4]!=sample[2]||
     value[5]!=0||value[6]!=(step?1u:2u)||(step&&value[7]!=2))return;
  if(step<2){
   if(!step)base=coord[3];
   if(!base||base!=coord[3]||uv[5]!=0||uv[6]!=1)return;
  }else if(step==2){
   offset=coord[3];
   if(uv[5]==2&&uv[6]==0)pattern=1;
   else if(uv[5]==0&&uv[6]==2)pattern=2;
   else return;
  }else if(!offset||offset!=coord[3]||uv[5]!=(pattern==1?1u:3u)||uv[6]!=(pattern==1?3u:1u))return;
  valid++;
 }
 unsigned valid=0;
};
inline MaterialTextureSlots materialTextureSlots(const uint32_t* code,size_t words){
 MaterialTextureSlots out{};
 if(!code||words<5||words>(1u<<18)||code[0]!=0x07230203u)return out;
 struct Field{
  uint32_t id=0,set=~0u,binding=~0u;
  bool ambiguous=false,sampled=false;
  std::optional<ResourceSlot> slot()const{
   if(!id||ambiguous||set>=8||binding==~0u)return {};
   return ResourceSlot{ResourceKind::Texture,set,binding};
  }
 };
 // SPIR-V orders names before annotations and types before their users.
 // Collect all material roles together, once per module.
 std::array<Field,8> fields{};
 struct Candidate {Field field;PackedNormalReads taps;};
 std::array<Candidate,16> candidates{};
 size_t count=0,namesEnd=5;
 uint32_t entry=0;
 bool inEntry=false,probe=false,overflow=false;
 bool fragment=false,unsupported=false,bump=false;
 std::array<uint32_t,8> images{},combined{},pointers{};
 auto insert=[&](auto& ids,uint32_t id){
  auto free=std::find(ids.begin(),ids.end(),0u);
  if(free==ids.end()||!id)unsupported=true;else *free=id;
 };
 auto contains=[](const auto& ids,uint32_t id){return id&&std::find(ids.begin(),ids.end(),id)!=ids.end();};
 for(size_t i=5;i<words;){
  const auto* op=code+i;
  const size_t n=op[0]>>16;
  if(!n||n>words-i)return {};
  switch(op[0]&0xffff){
   case 15: // OpEntryPoint
    if(fragment||n<5||op[1]!=4||std::memcmp(op+3,"main",5))unsupported=true;
    else{fragment=true;entry=op[2];}
    break;
   case 5:if(n>=3){
    namesEnd=i+n;
    const char* text=reinterpret_cast<const char*>(op+2);
    const auto end=static_cast<const char*>(std::memchr(text,0,(n-2)*4));
    if(!end)return {};
    const std::string_view name(text,size_t(end-text));
    unsigned role=0;
    if(name=="_MainTex")role=0;
    else if(name=="_LightMapTex"||name=="_LightMap"||name=="_LightmapTex"||name=="_Lightmap")role=1;
    else if(name=="_BumpMap"||name=="_NormalMap"||name=="_BaseNormalMap"||name=="_NormalPackageMap"){role=2;bump=name=="_BumpMap";}
    else if(name=="_ShadowRamp"||name=="_ShadowRampTex"||name=="_RampTex")role=3;
    else if(name=="_NormalTex")role=4;
    else if(name=="_NyxStateOutlineNoise")role=5;
    else if(name=="_NyxStateOutlineColorRamp")role=6;
    else if(name=="_TempNyxStatePaintMaskTex")role=7;
    else break;
    auto& f=fields[role];
    if(!op[1]||(f.id&&f.id!=op[1]))f.ambiguous=true;
    f.id=op[1];
   }break;
   case 71:if(n==4&&(op[2]==33||op[2]==34)){
    probe=fragment&&!unsupported&&fields[0].id&&fields[1].id&&!fields[2].id&&!fields[4].id;
    if(probe){
     size_t j=0;
     while(j<count&&candidates[j].field.id!=op[1])++j;
     if(j==candidates.size())overflow=true;
     else{
      if(j==count)++count;
      auto& f=candidates[j].field;f.id=op[1];
      auto& dst=op[2]==33?f.binding:f.set;
      if(dst!=~0u&&dst!=op[3])f.ambiguous=true;
      dst=op[3];
     }
    }
    for(auto& f:fields)if(f.id&&op[1]==f.id){
     auto& value=op[2]==33?f.binding:f.set;
     if(value!=~0u&&value!=op[3])f.ambiguous=true;
     value=op[3];
    }
   }break;
   case 74:case 75:unsupported=true;break; // grouped decorations
   case 25:if(n>=9&&op[3]==1&&!op[5]&&!op[6]&&op[7]==1)insert(images,op[1]);break;
   case 27:if(n==3&&contains(images,op[2]))insert(combined,op[1]);break;
   case 32:if(n==4&&!op[2]&&contains(combined,op[3]))insert(pointers,op[1]);break;
   case 59:if(n>=4&&!op[3]&&contains(pointers,op[1])){
    for(auto& f:fields)if(f.id==op[2])f.sampled=true;
    for(size_t j=0;j<count;++j)if(candidates[j].field.id==op[2])candidates[j].field.sampled=true;
   }break;
   case 54:inEntry=probe&&!overflow&&n==5&&entry&&op[2]==entry;break;
   case 56:inEntry=false;break;
   case 61:if(inEntry&&n>=4&&contains(combined,op[1])){
    for(size_t j=0;j<count;++j)if(candidates[j].field.id==op[3])candidates[j].taps.load(op,words-i);
   }break;
  }
  i+=n;
 }
 for(unsigned i=0;i<4;++i)out[i]=fields[i].slot();
 // _NormalTex can be an additional effect texture alongside _BumpMap.
 // Accept both only with a proven primary triple and a separate auxiliary slot.
 const auto auxiliary=fields[4].slot();
 if(!fields[2].id){out[2]=auxiliary;fields[2]=fields[4];}
 const bool dual=auxiliary&&out[2]&&auxiliary->binding!=out[2]->binding;
 const auto unverified=[&](){
  if(fields[4].id&&fields[2].id!=fields[4].id)out[2].reset();
  return out;
 };
 if(!fragment||unsupported||(!out[0]&&!out[2]))return unverified();
 for(unsigned i=0;i<3;++i)if(fields[i].id&&!out[i])return unverified();
 if(fields[4].id&&fields[2].id!=fields[4].id&&
    (!dual||!bump||!out[0]||!out[1]||out[2]->binding>=3||!fields[4].sampled||
     auxiliary->set||auxiliary->binding<3))return unverified();
 uint32_t order=0;
 for(unsigned i=0;i<3;i++){
  if(!out[i])continue;
  const auto& slot=*out[i];
  if(!fields[i].sampled||slot.set||slot.binding>=16||(order&(3u<<(slot.binding*2))))return unverified();
  order|=(i+1u)<<(slot.binding*2);
 }
 if(out[3]&&!out[3]->set&&out[3]->binding<16&&(order&(3u<<(2*out[3]->binding))))return unverified();
 // Keep the named LD pair as anchors. Reject aliases, competing candidates,
 // other named resources and specialized pipelines. No per-draw shader scan.
 if(probe&&!overflow&&order==6){
  const Field* unique=nullptr;
  for(size_t j=0;j<count;++j){
   const auto& c=candidates[j];
   if(!c.field.sampled||!c.field.slot()||c.field.set||c.field.binding<3||c.field.binding>=16||
      c.taps.reads!=4||c.taps.valid!=4)continue;
   if(unique){unique=nullptr;break;}
   unique=&c.field;
  }
  if(unique){
   bool unnamed=true;
   for(size_t i=5;i<namesEnd;i+=code[i]>>16){
    if((code[i]&65535)==5&&(code[i]>>16)>=3&&code[i+1]==unique->id&&code[i+2]){unnamed=false;break;}
   }
   for(size_t j=0;j<count;++j){
    const auto& f=candidates[j].field;
    if(f.id!=unique->id&&!f.set&&f.binding==unique->binding)unnamed=false;
   }
   if(unnamed){
    out[2]=unique->slot();out.inferredNormal=true;
    order|=3u<<(unique->binding*2);
   }
  }
 }
 out.order=order;
 // The outline pass reads the colour ramp. On a shaded surface only
 // the paint mask is the tattoo input. Leave its native ramp untouched.
 auto effects=out.requiredImages();
 if(out[3]&&!out[3]->set&&out[3]->binding<16)effects|=1u<<out[3]->binding;
 const auto extra=[&](unsigned i){
  auto slot=fields[i].slot();
  if(!slot||!fields[i].sampled||slot->set||slot->binding>=16||(effects&(1u<<slot->binding)))return false;
  effects|=1u<<slot->binding;
  return true;
 };
 if(extra(5)&&extra(6)&&out[0]){
  if(!out[1]&&!out[2]&&!fields[7].id)out[4]=fields[6].slot();
  else if(out[1]&&extra(7))out[5]=fields[7].slot();
 }
 return out;
}

// The buffers, memory bindings and host mappings needed to find index data in CPU memory: a staging buffer copied
// into an index buffer (read when the copy is recorded), or an index buffer in mapped memory (read at its first bind).
struct RenderPerf {
 using Clock=std::chrono::steady_clock;
 enum Time { Resources,Ini,Plan,LockWait,LockHeld,Unity,Submit,MappedCompare,DrawMatch,BufferTrack,SkinDispatch,SkinInput,Descriptor,Upload,GpuSkin,GpuDraw,TimeCount };
 enum Count { CrcCalls,CrcBytes,CrcNs,MappedEqual,MappedResourceEqual,MappedCompareBytes,SkinHit,SkinMiss,SkinUnmatched,
              DrawHit,DrawMiss,DrawBinding,DrawContent,DrawOverflow,Uploads,UploadBytes,SkinJobs,SkinVertices,DrawCalls,DrawIndices,PositionSkipped,
              VertexRangeReuse,SkinInputReuse,MissingBinding,MissingUpload,MissingGeometry,MissingAttributes,MissingImage,CountCount };
 std::atomic<bool> enabled{false};
 std::array<std::atomic<uint64_t>,CountCount> counts{};
 std::array<std::atomic<uint64_t>,TimeCount> samples{},times{};
 std::array<std::atomic<uint64_t>,513> frames{};
 std::atomic<uint64_t> previousPresent{0},frameNs{0},session{0};
 bool replacing=false; // configuration and reporting run on the control thread
 void configure(bool on,bool active){
  if(enabled.load(std::memory_order_relaxed)==on&&replacing==active)return;
  enabled.store(false,std::memory_order_relaxed);
  session.fetch_add(1,std::memory_order_relaxed);
  previousPresent=0;frameNs=0;
  for(auto& value:counts)value=0;
  for(auto& value:samples)value=0;
  for(auto& value:times)value=0;
  for(auto& value:frames)value=0;
  replacing=active;
  enabled.store(on,std::memory_order_relaxed);
 }
 static uint64_t nanos(){return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();}
 void count(Count id,uint64_t value=1){
  if(enabled.load(std::memory_order_relaxed)){counts[id].fetch_add(value,std::memory_order_relaxed);}
 }
 static constexpr unsigned interval(Time id){
  return id==Unity||id==Upload||id==SkinInput||id==Descriptor||id==MappedCompare||id==Ini?1:64;
 }
 bool sample(Time id)const{
  static thread_local std::array<unsigned,TimeCount> sequence{};
  return enabled.load(std::memory_order_relaxed)&&(interval(id)==1||!(sequence[id]++&63u));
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
   "skin_cache_hit","skin_cache_miss","skin_unmatched","draw_cache_hit","draw_cache_miss","draw_binding_changed","draw_resource_changed","draw_overflow","upload_images","upload_bytes","skin_jobs","skin_vertices","packed_draws","packed_indices","skin_position_skipped",
   "vertex_range_reuse","skin_input_reuse","skin_missing_binding","skin_missing_upload","skin_missing_geometry","skin_missing_attributes","skin_missing_image"};
  static_assert(std::size(names)==CountCount);
  constexpr const char* timing[]={"collect","ini","plan","lock_wait","lock_held","unity_scan","submit","mapped_compare",
                                  "draw_match","buffer_track","skin_dispatch","skin_input","descriptor_clone","upload","gpu_skin","gpu_draw"};
  static_assert(std::size(timing)==TimeCount);
  std::string line;
  std::array<uint64_t,CountCount> measured{};
  for(size_t i=0;i<counts.size();i++){
   measured[i]=counts[i].exchange(0,std::memory_order_relaxed);
   line+=std::string(names[i])+"="+std::to_string(measured[i])+" ";
  }
  const auto rate=[&](Count hit,Count miss){const auto n=measured[hit]+measured[miss];return n?measured[hit]*100/n:0;};
  line+="skin_cache_hit_pct="+std::to_string(rate(SkinHit,SkinMiss))+" draw_cache_hit_pct="+std::to_string(rate(DrawHit,DrawMiss))+" ";
  std::array<uint64_t,513> histogram{};
  uint64_t total=0;
  for(size_t i=0;i<frames.size();i++){histogram[i]=frames[i].exchange(0,std::memory_order_relaxed);total+=histogram[i];}
  line+="replacement="+std::to_string(replacing)+" ";
  for(size_t i=0;i<times.size();i++){
   const auto n=samples[i].exchange(0,std::memory_order_relaxed),ns=times[i].exchange(0,std::memory_order_relaxed);
   line+=std::string(timing[i])+"_samples="+std::to_string(n)+" "+timing[i]+"_avg_us="+std::to_string(n?ns/n/1000:0)+" ";
   // CPU scopes may overlap. Extrapolate only periodic CPU samples, never GPU timestamps.
   if(i<GpuSkin&&total){
    const auto step=interval(Time(i));
    line+=std::string(timing[i])+(step==1?"_us_per_frame=":"_est_us_per_frame=")+std::to_string(ns*step/total/1000)+" ";
   }
  }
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
 struct Upload {uint64_t seq,offset,bytes;std::array<UploadHash,12> hashes{};size_t count=0;uint32_t dataHash=0;bool observable=true;
  // Indices into hashes, never pointers into a registry that can be replaced.
  // Rebuild under the tracker lock when publishing rules for resident uploads.
  uint16_t candidates=0;
 };
 struct Probe {uint64_t uploads=0;size_t reported=0;std::vector<Draw> draws;};
 struct ResourceSpan {uint64_t offset,size;uint32_t hash;};
 struct Buffer {uint64_t size=0,memory=0,memoryOffset=0,generation=0,skinRevision=0,readVersion=0,writer=0,skinWriteEpoch=0;uint32_t usage=0,skinCrc=0;bool bound=false,captured=false;
  std::vector<Upload> matches;std::vector<ResourceSpan> signatures;std::vector<VertexOrigin> origins{};bool shadowEligible=false,ordinary=false;};
 struct Mapping {const uint8_t* base=nullptr;uint64_t offset=0,size=0,version=0;};
 struct IndexBinding {uint64_t buffer,generation,offset;uint32_t width;};
 struct Tile {uint32_t start,length,crc;};
 enum UploadMiss : uint8_t {
  Unsupported,NoSource,InvalidRange,JournalFull,PriorWrite,NoHost,TileLimit,
  GpuWrite,CopyUnknown,Partial,NoUpload,InOtherCommand,MissCount
 };
 struct ImageDigest {
  std::optional<uint32_t> full{},legacy{};
  std::vector<Tile> tiles{};
  UploadMiss cause=NoUpload;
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
  uintptr_t lastRecorder=0; // diagnostic hint only, never evidence of submission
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
  unsigned vertexLimit=0;
  bool constantsCurrent=false;
  std::vector<ResourceMatch> observed,vertexDescriptors,observerHits;
  uint64_t observerVersion=~0ull;
  std::optional<uint32_t> fragmentHash;
  std::vector<Dependency> dependencies;
 };
 static constexpr uint32_t noWrite=~0u;
 struct StreamSource {
  // A copy has only first. A native skin has both Position and Blend.
  ResourceBinding first{},second{};
  uint64_t session=0;
 };
 struct PendingWrite {
  uint64_t handle,generation,offset,size;unsigned mip=0,layer=0;bool image=false;std::optional<uint32_t> hash;
  uint32_t previous=noWrite;
  std::shared_ptr<const std::vector<uint8_t>> bytes{};
  std::optional<uint32_t> word{};
  uint64_t serial=0;
  std::optional<uint32_t> legacy{};
  std::shared_ptr<const std::vector<Tile>> tiles{};
  uint32_t total=0,prefix=0;
  UploadMiss cause=GpuWrite;
  std::shared_ptr<const ResourceBinding> uniformSource{};
  std::shared_ptr<const StreamSource> streams{};
 };
 // Image copies carry their source digest at recording time. Independent
 // destinations therefore need only their final subresource writes, not
 // positions in the ordered buffer/skin journal.
 struct ImageOp {
  // A 32-bit Vulkan extent has at most 32 mip levels. Keep the diagnostic
  // code alongside the level without reducing the image journal capacity.
  uint16_t mip;
  UploadMiss cause;
  unsigned layer;
  std::optional<uint32_t> hash,legacy;
  std::shared_ptr<const std::vector<Tile>> tiles;
  uint32_t total,prefix;
  void apply(ImageDigest& d)const{
   if(tiles){d.append(*tiles,total,prefix);d.cause=Partial;}
   else d={hash,legacy,{},cause};
  }
 };
 struct ImageJournal {
  uint64_t generation=0;
  bool lost=false;
  std::vector<ImageOp> ops;
 };
 struct PendingWrites {
  std::vector<PendingWrite> ordered;
  std::vector<std::pair<size_t,VertexObservation>> checks;
  std::unordered_map<uint64_t,uint32_t> buffers;
  std::unordered_map<uint64_t,ImageJournal> images;
  size_t shadowBytes=0,tileCount=0,imageOps=0;
  static constexpr size_t maxImageOps=(1u<<20)/sizeof(ImageOp);
  // Bound retained operations, not the number of copies recorded. Keep a
  // tombstone per affected image so overflow cannot revive a stale digest.
  bool appendImage(uint64_t handle,uint64_t generation,const ImageOp* op){
   auto& dst=images[handle];
   const auto release=[&](const ImageOp& old){
    if(old.tiles)tileCount-=old.tiles->size();
    --imageOps;
   };
   const auto clear=[&]{
    for(const auto& old:dst.ops)release(old);
    dst={};dst.generation=generation;
   };
   if(dst.generation!=generation)clear();
   if(dst.lost)return false;
   if(op&&!op->tiles){
    // A complete replacement or an invalidation supersedes all older
    // fragments for this mip/layer. Other layers remain independent.
    dst.ops.erase(std::remove_if(dst.ops.begin(),dst.ops.end(),[&](const ImageOp& old){
     if(old.mip!=op->mip||old.layer!=op->layer)return false;
     release(old);return true;
    }),dst.ops.end());
   }
   if(!op||imageOps>=maxImageOps||(op->tiles&&op->tiles->size()>32768-tileCount)){
    clear();dst.lost=true;return true;
   }
   dst.ops.push_back(*op);
   ++imageOps;if(op->tiles)tileCount+=op->tiles->size();
   return false;
  }
  uint32_t last(uint64_t handle)const{
   const auto it=buffers.find(handle);return it==buffers.end()?noWrite:it->second;
  }
  void append(PendingWrite write){
   if(write.bytes){
    if(write.bytes->size()<=maxShadowBytes-shadowBytes){shadowBytes+=write.bytes->size();}
    else{write.bytes.reset();}
   }
   auto it=buffers.try_emplace(write.handle,noWrite).first;
   write.previous=it->second;
   ordered.push_back(std::move(write));
   it->second=uint32_t(ordered.size()-1);
  }
 };
 std::mutex m;std::unordered_map<uint64_t,Buffer> buffers;std::unordered_map<uint64_t,Mapping> maps;std::vector<Blob> out;Stats st;uint64_t seq=0;
 struct MemoryBindings {std::multimap<uint64_t,uint64_t> offsets;uint64_t widest=0;};
 std::unordered_map<uint64_t,MemoryBindings> bindingsByMemory;
 // Keep a conservative envelope until free, including mappings that have
 // since been removed. Unrelated suballocations outside it cannot alias a host write.
 struct HostSpan {uint64_t first=UINT64_MAX,end=0,changed=0;};
 // A staging ring and a pose can occupy disjoint slices of one allocation.
 // Keep recent handoffs by byte range. On overflow merge conservatively, never
 // forget an older exposure that may still invalidate a submitted producer.
 struct HostHistory {
  std::vector<HostSpan> spans;
  void record(uint64_t first,uint64_t bytes,uint64_t stamp){
   const auto end=bytes>UINT64_MAX-first?UINT64_MAX:first+bytes;
   for(auto& span:spans){
    if(span.first==first&&span.end==end){span.changed=stamp;return;}
   }
   if(spans.size()>=32){
    for(const auto& span:spans){
     spans.front().first=std::min(spans.front().first,span.first);
     spans.front().end=std::max(spans.front().end,span.end);
     spans.front().changed=std::max(spans.front().changed,span.changed);
    }
    spans.resize(1);
   }
   spans.push_back({first,end,stamp});
  }
  uint64_t last(uint64_t first,uint64_t bytes)const{
   uint64_t stamp=0;
   for(const auto& span:spans){
    if(first<span.end&&span.first<first+bytes)stamp=std::max(stamp,span.changed);
   }
   return stamp;
  }
 };
 std::unordered_map<uint64_t,HostHistory> mappedMemory;
 bool hostExposed(const Buffer& buffer,const ResourceBinding& range)const{
  if(!buffer.bound||buffer.generation!=range.generation||!range.size||range.offset>=buffer.size||
     range.size>buffer.size-range.offset||buffer.size>UINT64_MAX-buffer.memoryOffset)return true;
  const auto at=mappedMemory.find(buffer.memory);
  if(at==mappedMemory.end())return false;
  const auto first=buffer.memoryOffset+range.offset;
  return at->second.last(first,range.size)!=0;
 }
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
 std::unordered_set<uint64_t> coherentAllocations,explicitFlushAllocations;
 std::deque<std::pair<std::string,std::string>> textureEvents;
 std::unordered_set<uintptr_t> pendingOverflow;
 bool lodWatching=false;
 std::set<LodRange> lodRanges;
 std::unordered_map<uintptr_t,std::vector<LodDraw>> lodRecorded;
 std::vector<LodDraw> lodSubmitted;
 static void addLodDraw(std::vector<LodDraw>& rows,const LodDraw& sample){
  if(rows.size()>=128)return;
  const auto& d=sample.draw;
  for(const auto& prior:rows){
   const auto& p=prior.draw;
   if(p.upload==d.upload&&p.bindOffset==d.bindOffset&&p.indexBits==d.indexBits&&p.first==d.first&&
      p.count==d.count&&p.baseVertex==d.baseVertex&&p.instances==d.instances&&p.firstInstance==d.firstInstance)return;
  }
  rows.push_back(sample);
 }
 void submitLodDraws(uintptr_t command){
  auto it=lodRecorded.find(command);if(it==lodRecorded.end()||pendingOverflow.count(command))return;
  for(const auto& sample:it->second){
   auto b=buffers.find(sample.draw.buffer);
   if(b==buffers.end()||b->second.generation!=sample.generation||!b->second.bound)continue;
   for(const auto& u:b->second.matches)if(u.seq==sample.draw.upload&&u.observable&&u.dataHash==sample.raw){
    addLodDraw(lodSubmitted,sample);break;
   }
  }
 }
 std::vector<ResourceSample> resourceSamples;
 std::array<uint64_t,2> resourcePasses{};
 std::array<std::set<std::tuple<bool,ResourceSlot,uint32_t>>,size_t(ResourceKind::Total)> sampled;
 std::deque<std::string> imageSamples;
 std::unordered_map<uint64_t,std::pair<std::optional<uint32_t>,UploadMiss>> sampledImageViews;
 uint32_t staleViews=0,staleImages=0;
 std::array<unsigned,size_t(ResourceKind::Total)> windowSamples{};
 uint32_t imageUploads=0,imageTiles=0,imageUnknown=0,imageCopies=0,imageGpuWrites=0;
 uint32_t imageSamplesDropped=0,imageJournalLost=0;
 std::array<uint32_t,MissCount> imageMisses{};
 unsigned sampleLimit=48;
 void sampleImage(uintptr_t command,const ResourceSlot& slot,const View& view,const Image& image,const ImageDigest& digest){
  if(!inspectResources||!allForms)return;
  static constexpr const char* causes[]={"unsupported","no_source","invalid_range","journal_full","prior_write",
   "no_host","tile_limit","gpu_write","unknown_image_copy","incomplete_tiles","no_tracked_upload","recorded_other_cb"};
  static_assert(std::size(causes)==MissCount);
  auto cause=digest.cause;
  if(!digest.full&&cause==NoUpload&&image.lastRecorder&&image.lastRecorder!=command){
   // Verify the recording still exists. Do not read an unsubmitted CRC.
   const auto last=pending.find(image.lastRecorder);
   if(last!=pending.end()){
    const auto at=last->second.images.find(view.image);
    if(at!=last->second.images.end()&&at->second.generation==image.generation&&
       std::any_of(at->second.ops.begin(),at->second.ops.end(),[&](const auto& op){
        return op.mip==view.mip&&op.layer==view.layer;
       }))cause=InOtherCommand;
   }
  }
  const auto stamp=std::make_pair(digest.full,digest.full?NoUpload:cause);
  if(auto prev=sampledImageViews.find(view.id);prev!=sampledImageViews.end()&&prev->second==stamp)return;
  if(sampledImageViews.size()>=1024)sampledImageViews.clear();
  sampledImageViews[view.id]=stamp;
  // Retain both the beginning and end of a busy interval (e.g. scene loads).
  if(imageSamples.size()>=16){imageSamples.erase(imageSamples.begin()+8);++imageSamplesDropped;}
  char crc[16]="unknown";
  if(digest.full)std::snprintf(crc,sizeof crc,"%08x",*digest.full);
  imageSamples.push_back(resourceSlotName(slot)+" image_gen="+std::to_string(image.generation)+" view_gen="+std::to_string(view.id)+
   " format="+std::to_string(image.format)+" usage="+std::to_string(image.usage)+" size="+std::to_string(image.width)+"x"+std::to_string(image.height)+
   " mips="+std::to_string(image.mips)+" mip="+std::to_string(view.mip)+" layer="+std::to_string(view.layer)+" crc="+crc+" status="+
   (!view.texture2D?"unsupported_view":image.dimensions!=2||image.depth!=1||image.samples>1?"unsupported_shape":
    (image.usage&0x38u)?"writable_usage":!image.blockBytes?"unknown_format":!digest.full?causes[cause]:
    !image.dxgi?"raw_only":"tracked"));
 }
 std::map<uint32_t,Probe> probes; // replaced under m together with the upload masks
 std::vector<SkinLayoutMiss> skinLayoutMisses;
 std::vector<ShaderDrawSample> shaderDrawSamples;
 size_t shaderDrawCount=0,shaderDrawBytes=0;
 std::shared_ptr<const EvidenceWindow> evidenceWindow;
 std::atomic<uint64_t> evidenceUntil{0};
 std::array<std::unordered_set<uint64_t>,2> evidencePipelines;
 std::set<std::shared_ptr<const std::vector<uint32_t>>,std::owner_less<std::shared_ptr<const std::vector<uint32_t>>>> evidenceModules;
 size_t evidenceBytes=0,evidenceWindows=0;
 uint64_t evidenceSerial=0;
 std::map<uintptr_t,std::vector<std::shared_ptr<EvidenceReceipt>>> evidenceCommands;
 std::map<uintptr_t,std::shared_ptr<EvidenceReceipt>> evidenceOwn;
 static constexpr unsigned windowLimit(bool compute){return compute?8u:48u;}
 uint64_t evidenceSubmissions=0,windowCall=0;
 size_t evidenceUniformBytes=0,fillUniformBytes=0;
 unsigned fillSamples=0;
 static constexpr size_t probeLimit=8;
 std::set<std::pair<uint64_t,uint32_t>> sampledTextures;
 std::unordered_set<uint64_t> sampledFields;
 std::array<std::unordered_set<uint64_t>,2> deferredPipelines;
 std::array<std::unordered_map<uint64_t,unsigned>,2> evidenceUses;
 std::set<std::tuple<uint64_t,uint64_t,uint64_t>> evidenceSamples;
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
 void recordImage(uintptr_t command,uint64_t handle,uint64_t generation,const ImageOp* op){
  auto dest=images.find(handle);
  if(dest==images.end()||dest->second.generation!=generation||!dest->second.blockBytes)return;
  if(!command){
   auto& img=dest->second;
   if(op)applyImage(img,*op);else img.hashes.clear();
   img.readVersion=++resourceVersion;return;
  }
  if(auto at=commands.find(command);at!=commands.end()&&at->second.observedAt){
   if(std::any_of(at->second.dependencies.begin(),at->second.dependencies.end(),[&](const auto& dependency){
    return dependency.kind==DependencyKind::Image&&dependency.handle==handle;
   }))invalidate(at->second,RenderPerf::DrawContent);
  }
  if(inspectResources)dest->second.lastRecorder=command;
  if(pending[command].appendImage(handle,generation,op)&&inspectResources)++imageJournalLost;
 }
 void applyImage(Image& image,const ImageOp& op){
  const auto key=std::make_pair(op.mip,op.layer);
  if(!op.tiles&&!op.hash&&!inspectResources)image.hashes.erase(key);
  else op.apply(image.hashes[key]);
 }
 bool currentStream(const ResourceBinding& ref)const{
  const auto at=buffers.find(ref.handle);
  return at!=buffers.end()&&at->second.generation==ref.generation&&at->second.bound&&
         ref.offset<at->second.size&&(ref.size==~0ull||ref.size<=at->second.size-ref.offset);
 }
 void remember(const PendingWrite& w,uint64_t queue=0){
  auto it=buffers.find(w.handle);if(it==buffers.end()||it->second.generation!=w.generation)return;
  auto& origins=it->second.origins;
  if(!origins.empty())origins.erase(std::remove_if(origins.begin(),origins.end(),[&](const auto& v){
   return v.epoch!=skinWriteEpoch||overlaps(v.offset,v.size,w.offset,w.size);
  }),origins.end());
  if(queue&&w.streams&&w.streams->session==streamSession.load(std::memory_order_relaxed)&&currentStream(w.streams->first)){
   const auto& from=w.streams->first;
   const auto& blend=w.streams->second;
   if(blend.generation&&currentStream(blend)&&origins.size()<64){
    VertexOrigin identity{w.offset,w.size,queue,skinWriteEpoch,w.streams->session};
    unsigned i=0;
    for(auto ref:{from,blend}){
     if(buffers.at(ref.handle).skinWriteEpoch==skinWriteEpoch)
      identity.raw[i]=bufferResource(0,ref,true,false);
     ++i;
    }
    origins.push_back(identity);
   }else if(!blend.generation){
    // Transfer only completely copied sources. No inference from a slice.
    const auto& source=buffers.at(from.handle).origins;
    const auto count=source.size();
    for(size_t i=0;i<count&&origins.size()<64;i++){
     auto v=source[i];
     if(v.epoch!=skinWriteEpoch||v.session!=w.streams->session||v.queue!=queue||v.offset<from.offset||v.size>w.size||
        v.offset-from.offset>w.size-v.size)continue;
     v.offset=w.offset+(v.offset-from.offset);origins.push_back(v);
    }
   }
  }
  if(it->second.skinWriteEpoch!=skinWriteEpoch){it->second.signatures.clear();}
  auto& a=it->second.signatures;a.erase(std::remove_if(a.begin(),a.end(),[&](const auto& r){return overlaps(w.offset,w.size,r.offset,r.size);}),a.end());
  if(w.hash){if(a.size()>=16)a.erase(a.begin());a.push_back({w.offset,w.size,*w.hash});}
  it->second.writer=w.serial;
  it->second.skinWriteEpoch=skinWriteEpoch;
  it->second.readVersion=++resourceVersion;
 }
 void saveWrite(uintptr_t command,PendingWrite w){
  if(w.image){
   const ImageOp op{uint16_t(w.mip),w.cause,w.layer,w.hash,w.legacy,w.tiles,w.total,w.prefix};
   recordImage(command,w.handle,w.generation,&op);return;
  }
  if(!w.serial)w.serial=++writeSerial;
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
  if(!command){remember(w);return;}
  if(auto at=commands.find(command);at!=commands.end()&&at->second.observedAt){
   if(std::any_of(at->second.dependencies.begin(),at->second.dependencies.end(),[&](const auto& dependency){
    return dependency.kind==DependencyKind::Buffer&&dependency.handle==w.handle;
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
 const PendingWrite* latestBufferWrite(uintptr_t command,uint64_t handle,Predicate match)const{
  const auto at=pending.find(command);if(at==pending.end())return nullptr;
  const auto& writes=at->second;
  for(auto i=writes.last(handle);i!=noWrite;i=writes.ordered[i].previous){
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
  if(const auto* w=latestBufferWrite(command,ref.handle,[&](const auto& write){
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
  const auto at=image.hashes.find({mip,layer});
  ImageDigest digest;
  bool changed=false;
  if(auto cb=pending.find(command);cb!=pending.end()){
   auto found=cb->second.images.find(handle);
   if(found!=cb->second.images.end()&&found->second.generation==image.generation){
    if(found->second.lost)return {{},{},{},JournalFull};
    for(const auto& op:found->second.ops)if(op.mip==mip&&op.layer==layer){
     if(!changed&&op.tiles&&at!=image.hashes.end())digest=at->second;
     op.apply(digest);changed=true;
    }
   }
  }
  if(!changed&&at!=image.hashes.end())return {at->second.full,at->second.legacy,{},at->second.cause};
  return digest;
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
 std::optional<uint32_t> resourceHash(uintptr_t command,bool compute,const ResourceSlot& slot,bool useMapped=true,uint64_t* vertexBytes=nullptr){
  if(pendingOverflow.count(command))return {};
  if(slot.kind==ResourceKind::Index){auto i=drawBindings.find(command);if(compute||i==drawBindings.end())return {};
   auto b=buffers.find(i->second.buffer);if(b==buffers.end()||b->second.generation!=i->second.generation)return {};
   return bufferResource(command,{slot.kind,i->second.buffer,i->second.offset},false,useMapped);}
  auto cmd=commands.find(command);if(cmd==commands.end())return {};
  const auto& record=cmd->second;
  if(slot.kind==ResourceKind::Vertex)return !compute&&slot.binding<record.vertices.size()&&record.vertices[slot.binding].generation?bufferResource(command,record.vertices[slot.binding],false,useMapped,vertexBytes):std::nullopt;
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
      if(auto probe=probes.find(h.value);probe!=probes.end()){match.candidates|=1u<<(match.count-1);++probe->second.uploads;noteSkinIndexUpload(h.value);}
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
   if(match.count){
    if(!hotReload)match.candidates=(1u<<match.count)-1;
    if(ready&&match.candidates)++st.drawProbeUploads;
    if(dst.matches.size()<16)dst.matches.push_back(match);
   }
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
 std::atomic<bool> allForms{true};   // full diagnostics, independent of width aliases for hot reload
 std::atomic<bool> probeOnly{false};
 bool recordDrawHashes=true;
 // Called before installing the hooks. Turning off diagnostics must not
 // disable hashes required for replacement or explicitly requested probes.
 void configureHashMode(Mode mode,bool explicitProbes){
  allForms=mode==Mode::Full;
  inspectResources=mode>=Mode::Collect;
  probeOnly=!inspectResources;
  recordDrawHashes=mode!=Mode::Off||explicitProbes;
 }
 bool tintHooks=false; // startup only; hooks are never installed by a live setting change
 std::string paimonTextureMod; // optional startup preset, chosen before installing any wrappers
 Profiles controlProfiles;
 std::atomic<bool> observeVertexInputs{false};
 uint64_t renderSelection=0;
 std::atomic<uint64_t> streamSession{0};
 bool skinnedModel=false; // this preset uses the captured Vulkan skinning pipeline instead of Unity mesh APIs
 bool allSkins=false;
 bool renderTextures=false;
 std::atomic<bool> observeUniforms{false};
 std::atomic<bool> observeAtlases{false};
 PublicAudit publicAudit;
 bool inspectShaders=false; // Full diagnostics, configured at game startup.
 bool hotReload=false;
 mutable std::shared_mutex registryMutex;
 std::shared_ptr<const Profiles> activeRenderMods=std::make_shared<const Profiles>();
 std::deque<std::atomic<uint64_t>> renderDraws;
 std::deque<std::atomic<unsigned>> renderedUi;
 std::deque<std::atomic<bool>> renderedOriginalIni;
 void noteTextureEvent(std::string key,std::string message){
  std::lock_guard<std::mutex> lock(m);
  if(publicAudit.enabled&&(key=="vulkan-public-observation"||key=="vulkan-public-hit"||
     key=="vulkan-public-store"||key=="vulkan-offset"||key=="vulkan-control-error"||
     key=="vulkan-present-unsupported"||key=="vulkan-shader-regex-capture-error")){
   publicAudit.once(key,message);
  }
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
 // Inspect the INI vertex bindings under one tracker lock per draw.
 // Mapped bytes still need validation on every read, even within one frame.
 template<size_t N>
 std::array<std::optional<uint32_t>,N> skinVertexHashes(uintptr_t command,bool skinned,uint64_t& attributeBytes){
  std::array<std::optional<uint32_t>,N> result{};
  attributeBytes=0;
  std::lock_guard<std::mutex> lock(m);
  const auto cmd=commands.find(command);
  if(cmd==commands.end()||pendingOverflow.count(command))return result;
  const auto& vertices=cmd->second.vertices;
  const auto limit=std::min<size_t>(N,cmd->second.vertexLimit);
  uint64_t firstBytes=0;
  for(size_t i=0;i<limit;++i){
   // Skinning overwrites VB0 and VB2, invalidating their upload hashes.
   const auto& v=vertices[i];
   if(!v.generation||(skinned&&(i==0||i==2)))continue;
   // Only share a read within this draw. Even an unchanged binding can
   // contain new host writes by the next draw, without a Vulkan call.
   size_t j=0;
   for(;j<i;++j){
    const auto& prior=vertices[j];
    if(result[j]&&prior.handle==v.handle&&prior.generation==v.generation&&
       prior.offset==v.offset&&prior.size==v.size)break;
   }
   if(j<i){
    perf.count(RenderPerf::VertexRangeReuse);
    result[i]=result[j];
    if(i==1)attributeBytes=firstBytes;
   }else result[i]=bufferResource(command,v,false,true,i==1?&attributeBytes:i==0?&firstBytes:nullptr);
  }
  return result;
 }
 std::optional<uint32_t> boundResource(uintptr_t command,const ResourceSlot& slot,bool useMapped=true,uint64_t* vertexBytes=nullptr){
  std::lock_guard<std::mutex> lock(m);return resourceHash(command,false,slot,useMapped,vertexBytes);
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
 // Snapshot the native per-draw set in Vulkan dynamic descriptor order. A
 // material clone only replaces set 0, not the uniforms in subsequent sets.
 struct DrawUniforms {
  uint64_t handle=0,generation=0,version=0;
  std::array<uint32_t,16> offsets{};
  unsigned count=0;
 };
 std::optional<DrawUniforms> drawUniforms(uintptr_t command,uint64_t layout,uint64_t material){
  std::lock_guard<std::mutex> lock(m);
  const auto cmd=commands.find(command);if(cmd==commands.end())return {};
  const auto& graphics=cmd->second.graphics;
  if(graphics.layout!=layout||graphics.sets[0].handle!=material||!graphics.sets[0].offsets.empty())return {};
  const auto& bound=graphics.sets[1];
  const auto it=descriptors.find(bound.handle);
  if(it==descriptors.end()||it->second.generation!=bound.generation||!it->second.layout)return {};
  DrawUniforms result{bound.handle,bound.generation,it->second.readVersion};
  const auto& dynamic=it->second.layout->dynamic;
  if(dynamic.size()>result.offsets.size()||bound.offsets.size()!=dynamic.size())return {};
  for(const auto& key:dynamic){
   const auto offset=bound.offsets.find(key);
   if(offset==bound.offsets.end())return {};
   result.offsets[result.count++]=offset->second;
  }
  return result;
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
  const auto* state=drawResourcesLocked(command,true);
  if(state)result=state->observed;else result.clear();
 }
 // Resolve only requested element-zero slots. Ambiguous PC identities stay
 // unknown rather than changing the result according to candidate order.
 template<class Index>
 std::array<std::optional<uint32_t>,3> skinSamples(uintptr_t command,unsigned mask,const Index& rules,bool* matched=nullptr){
  std::array<std::optional<uint32_t>,3> raw{},selected{};
  if(matched)*matched=false;
  std::lock_guard<std::mutex> lock(m);
  const auto* state=drawResourcesLocked(command);if(!state)return raw;
  unsigned ambiguous=0;
  for(const auto* list:{&state->observed,&state->vertexDescriptors})for(const auto& hit:*list){
   const auto& slot=hit.slot;const unsigned i=slot.binding;
   if(slot.kind!=ResourceKind::Texture||slot.set||slot.element||i>=raw.size()||!(mask&(1u<<i)))continue;
   if(!hit.raw)raw[i]=hit.hash;
   if(!rules.count(hit.hash))continue;
   if(matched)*matched=true; // Conflicting matches also exclude a semantic fallback.
   if(selected[i]&&selected[i]!=hit.hash)ambiguous|=1u<<i;
   selected[i]=hit.hash;
  }
  for(unsigned i=0;i<raw.size();i++){
   if(ambiguous&(1u<<i))raw[i].reset();
   else if(raw[i]&&selected[i])raw[i]=selected[i];
  }
  return raw;
 }
 // Reuse the draw cache without mutating the separate public observer index.
 template<class Index>
 void boundVertexControls(uintptr_t command,const Index& index,std::vector<ResourceMatch>& hits){
  std::lock_guard<std::mutex> lock(m);
  const auto* state=drawResourcesLocked(command);if(!state)return;
  for(const auto* list:{&state->observed,&state->vertexDescriptors})for(const auto& hit:*list){
   if((hit.slot.kind==ResourceKind::Vertex||(hit.slot.kind==ResourceKind::Texture&&!hit.raw&&!hit.slot.element))&&
      index.count(hit.hash))hits.push_back(hit);
  }
 }
 // The caller holds registryMutex. Cache misses as well as hits against this
 // registry, without putting pointers to library objects into command state.
 template<class Index>
 void boundObservationResources(uintptr_t command,const Index& index,std::vector<ResourceMatch>& hits,
                                const TextureAliases* aliases=nullptr,std::optional<uint32_t>* fragment=nullptr){
  RenderPerf::Scope timing(perf,RenderPerf::Resources);
  std::lock_guard<std::mutex> lock(m);
  hits.clear();
  auto* state=drawResourcesLocked(command);
  if(!state)return;
  if(state->observerVersion!=registryVersion){
   state->observerHits.clear();state->fragmentHash.reset();
   for(const auto* resources:{&state->observed,&state->vertexDescriptors}){
    for(const auto& resource:*resources){
     if(resource.slot.kind==ResourceKind::Shader&&resource.slot.binding==0x10)state->fragmentHash=resource.hash;
     if((resource.slot.kind==ResourceKind::Vertex||resource.slot.kind==ResourceKind::Texture)&&index.count(resource.hash))
      state->observerHits.push_back(resource);
     // Only a real sampled base subresource can supply an alias. Keep the
     // original Android CRC for descriptor and content checks at submit.
     if(!aliases||aliases->empty()||resource.raw||resource.slot.kind!=ResourceKind::Texture)continue;
     const auto alias=aliases->find(resource.hash);
     if(alias==aliases->end())continue;
     const auto& shape=alias->second;
     const auto ref=descriptorResource(state->graphics,resource.slot);
     if(!ref)continue;
     const auto view=views.find(ref->handle);
     if(view==views.end()||view->second.id!=ref->generation)continue;
     const auto& v=view->second;
     if(v.mip||v.layer||!v.texture2D)continue;
     const auto image=images.find(v.image);
     if(image==images.end())continue;
     const auto& img=image->second;
     if(img.generation==v.generation&&img.dimensions==2&&img.depth==1&&img.layers==1&&img.samples==1&&
        img.format==shape.format&&img.width==shape.width&&img.height==shape.height&&img.mips==shape.mips&&
        index.count(shape.pc))state->observerHits.push_back({resource.slot,shape.pc,resource.hash});
    }
   }
   state->observerVersion=registryVersion;
  }
  hits=state->observerHits;
  if(fragment)*fragment=state->fragmentHash;
 }
private:
 Command* drawResourcesLocked(uintptr_t command,bool needConstants=false){
  const auto at=commands.find(command);if(at==commands.end())return nullptr;
  auto& state=at->second;
  // Public observers and vertex controls only inspect shaders, textures and
  // vertex inputs. Dynamic offsets can stale constants without changing those.
  if(needConstants&&!state.constantsCurrent)invalidate(state,RenderPerf::DrawBinding);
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
  // A texture program can request the full list right after observation.
  state.constantsCurrent=needConstants||!renderMods.empty();
  state.checkedAt=resourceVersion;
  state.dependencies.clear();
  auto depend=[&](DependencyKind kind,uint64_t handle,uint64_t version){
   if(handle){state.dependencies.push_back({kind,handle,version});}
  };
  for(unsigned i=0;i<state.vertexLimit;i++){
   const auto& vertex=state.vertices[i];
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
     if(view==views.end()||view->second.id!=resource.generation){if(inspectResources)++staleViews;continue;}
     const auto& v=view->second;
     const auto image=images.find(v.image);
     if(image==images.end()||image->second.generation!=v.generation){if(inspectResources)++staleImages;continue;}
     auto& img=image->second;
     const ResourceSlot slot{ResourceKind::Texture,i,key.first,key.second};
     const auto digest=v.texture2D&&img.blockBytes?imageHash(command,v.image,img,v.mip,v.layer):ImageDigest{};
     if(inspectResources)sampleImage(command,slot,v,img,digest);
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
    }else if(resource.kind==ResourceKind::Constant&&state.constantsCurrent){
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
 bool isolatedWord(const ResourceBinding& ref,uint64_t byte,uint64_t bytes=4)const{
  const auto it=buffers.find(ref.handle);
  if(it==buffers.end()||!ref.generation||ref.generation!=it->second.generation)return false;
  const auto& buffer=it->second;
  if(!buffer.bound||!buffer.ordinary||(buffer.usage&~readOnlyBufferUses)||byte>buffer.size||buffer.size-byte<bytes||
     buffer.memoryOffset>UINT64_MAX-buffer.size)return false;
  const auto alias=bindingsByMemory.find(buffer.memory);
  if(alias==bindingsByMemory.end())return false;
  const auto first=buffer.memoryOffset+byte;
  const auto& offsets=alias->second.offsets;
  const auto widest=alias->second.widest;
  for(auto at=offsets.lower_bound(first>widest?first-widest:0);at!=offsets.end()&&at->first<first+bytes;++at){
   if(at->second!=ref.handle&&overlaps(first,bytes,at->first,buffers.at(at->second).size))return false;
  }
  return true;
 }
 const PendingWrite* fieldWriter(uintptr_t command,const ObservedUniform& id)const{
  return latestBufferWrite(command,id.bound.handle,[&](const auto& write){
   return write.generation==id.bound.generation&&overlaps(id.bound.offset+id.relative,4,write.offset,write.size);
  });
 }
 bool uniformCurrentLocked(const ObservedUniform& id)const{
  if(!id||!isolatedWord(id.bound,id.bound.offset+id.relative))return false;
  const auto set=descriptors.find(id.set);
  if(set==descriptors.end()||set->second.generation!=id.setGeneration)return false;
  const auto item=set->second.slots.find({id.slot.binding,id.slot.element});
  if(item==set->second.slots.end())return false;
  const auto& ref=item->second;
  const auto& initial=id.descriptor;
  return ref.kind==ResourceKind::Constant&&ref.handle==initial.handle&&ref.generation==initial.generation&&
         ref.offset==initial.offset&&ref.size==initial.size;
 }
 std::optional<uint32_t> hostUniform(const ResourceBinding& source,uint64_t& version){
  if(!isolatedWord(source,source.offset))return {};
  const auto& buffer=buffers.at(source.handle);
  // A mapped transfer destination could still contain an old GPU value.
  if((buffer.usage&transferDst)||!coherentAllocations.count(buffer.memory))return {};
  const auto* ptr=host(buffer,source.offset,4,&version);
  if(!ptr)return {};
  uint32_t word;std::memcpy(&word,ptr,4);return word;
 }
 static std::optional<uint32_t> writtenWord(const PendingWrite& writer,uint64_t offset){
  if(offset<writer.offset||offset-writer.offset>writer.size||writer.size-(offset-writer.offset)<4)return {};
  const auto at=offset-writer.offset;
  if(writer.bytes&&at+4<=writer.bytes->size()){
   uint32_t word;std::memcpy(&word,writer.bytes->data()+at,4);return word;
  }
  if(writer.word&&at%4==0)return writer.word;
  return {};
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
  const auto* writer=latestBufferWrite(command,ref.handle,[&](const auto& write){
   return write.generation==ref.generation&&overlaps(offset,sizeof(uint32_t),write.offset,write.size);
  });
  return writer?writtenWord(*writer,offset):std::nullopt;
 }
 // Audit-only evidence. Retain descriptor identities rather than mapped
 // pointers. Never use a diagnostic snapshot as the value of an INI store.
 void readEvidenceUniform(EvidenceUniform& sample){
  const auto& id=sample.id;
  const auto& ref=id.bound;
  sample.source="binding-changed";
  const auto bytes=sample.words.size()*sizeof(uint32_t);
  if(id.relative>ref.size||bytes>ref.size-id.relative||!uniformCurrentLocked(id)||
     !isolatedWord(ref,ref.offset+id.relative,bytes))return;
  const auto& buffer=buffers.at(ref.handle);
  sample.source="gpu-writable";
  if(buffer.usage&transferDst||buffer.writer)return;
  sample.source="unverified-coherence";
  if(!coherentAllocations.count(buffer.memory))return;
  sample.source="unmapped";
  const auto* data=host(buffer,ref.offset+id.relative,bytes);
  if(!data)return;
  std::memcpy(sample.words.data(),data,bytes);
  sample.source="coherent-submit";
 }
public:
 std::optional<AtlasDraw> observeAtlas(uintptr_t cmd,const RenderDraw& draw,const AtlasLayout& layout){
  if(draw.opaque()||!draw.hasWork()||draw.count%3||draw.count>384||draw.first>UINT32_MAX-(draw.count-1)||layout.stride<8||
     layout.stride>4096||layout.offset>layout.stride-8)return {};
  std::lock_guard<std::mutex> lock(m);
  const auto it=commands.find(cmd);
  if(it==commands.end()||pendingOverflow.count(cmd)||layout.binding>=it->second.vertices.size())return {};
  AtlasDraw input{layout,it->second.vertices[layout.binding],{},0,draw.count,draw.first,0};
  if(!input.vertices.generation)return {};
  if(draw.indexed){
   const auto at=drawBindings.find(cmd);if(at==drawBindings.end())return {};
   const auto& ib=at->second;
   input.indices={ResourceKind::Index,ib.buffer,ib.offset,~0ull,ib.generation};
   input.width=ib.width;input.base=draw.baseVertex;
  }
  return input;
 }
 // Read the submitted range anew even for a reused command buffer. Do not
 // infer sprite identity from an old snapshot, a draw count or a UV centre.
 const char* atlasMismatch(uintptr_t cmd,const ObservationIdentity& id,const AtlasDraw& input,const AtlasRegion& region){
  std::lock_guard<std::mutex> lock(m);
  const auto at=images.find(id.handle);
  const auto& shape=region.shape;
  if(at==images.end()||at->second.generation!=id.generation||at->second.width!=shape.width||
     at->second.height!=shape.height||at->second.format!=shape.format||at->second.mips!=shape.mips)return "image";
  if(pendingOverflow.count(cmd))return "lost writes";
  const char* reason=nullptr;
  auto read=[&](const ResourceBinding& ref,uint64_t offset,uint64_t bytes,uint32_t usage)->const uint8_t*{
   reason="range or alias";
   if(offset>ref.size||bytes>ref.size-offset||ref.offset>UINT64_MAX-offset||!isolatedWord(ref,ref.offset+offset,bytes))return nullptr;
   const auto& b=buffers.at(ref.handle);
   if(!(b.usage&usage))return nullptr;
   reason="GPU writer";
   if(b.writer||latestBufferWrite(cmd,ref.handle,[](const auto&){return true;}))return nullptr;
   reason="unverified coherent memory";
   if(!coherentAllocations.count(b.memory))return nullptr;
   reason=usage==indexUsage?"unmapped IB":"unmapped VB";
   return host(b,ref.offset+offset,bytes);
  };
  const auto& layout=input.layout;
  const uint8_t* indices=nullptr;
  if(input.width){
   indices=read(input.indices,uint64_t(input.first)*input.width,uint64_t(input.count)*input.width,indexUsage);
   if(!indices)return reason;
  }
  float u[3],v[3];
  for(unsigned i=0;i<input.count;++i){
   uint32_t idx=0;
   if(indices)std::memcpy(&idx,indices+i*input.width,input.width);
   else idx=input.first+i;
   const int64_t vertex=int64_t(idx)+input.base;
   if(vertex<0||vertex>UINT32_MAX)return "vertex range";
   const auto* uv=read(input.vertices,uint64_t(vertex)*layout.stride+layout.offset,8,0x80);
   if(!uv)return reason;
   const unsigned k=i%3;
   std::memcpy(&u[k],uv,4);std::memcpy(&v[k],uv+4,4);
   u[k]*=shape.width;v[k]*=shape.height;
   if(k!=2)continue;
   if((u[1]-u[0])*(v[2]-v[0])==(u[2]-u[0])*(v[1]-v[0]))return "degenerate UV";
   if(std::none_of(region.rects.begin(),region.rects.end(),[&](const auto& r){
    for(unsigned j=0;j<3;++j)
     if(!(u[j]>=r[0]&&v[j]>=r[1]&&u[j]<=r[0]+r[2]&&v[j]<=r[1]+r[3]))return false;
    return true;
   }))return "other sprite";
  }
  return nullptr;
 }
 ObservedUniform observeUniform(uintptr_t command,const ResourceSlot& slot,uint32_t relative){
  std::lock_guard<std::mutex> lock(m);
  const auto at=commands.find(command);
  if(at==commands.end()||pendingOverflow.count(command)||slot.kind!=ResourceKind::Constant||relative%4)return {};
  const auto& state=at->second.graphics;
  auto ref=descriptorResource(state,slot);
  if(!ref)return {};
  const auto buffer=buffers.find(ref->handle);
  if(buffer==buffers.end()||!(buffer->second.usage&0x10)||ref->offset>=buffer->second.size)return {};
  const auto available=buffer->second.size-ref->offset;
  if(ref->size==~0ull)ref->size=available;
  if(ref->size>available||ref->size<4||relative>ref->size-4)return {};
  const auto offset=ref->offset+relative;
  if(!isolatedWord(*ref,offset))return {};
  const auto& set=state.sets.at(slot.set);
  ObservedUniform result{};
  result.slot=slot;result.set=set.handle;result.setGeneration=set.generation;
  result.descriptor=descriptors.at(set.handle).slots.at({slot.binding,slot.element});
  result.bound=*ref;result.relative=relative;
  result.transferable=(buffer->second.usage&transferSrc)&&offset%4==0;
  auto hostField=*ref;hostField.offset=offset;hostField.size=4;
  if(const auto* writer=fieldWriter(command,result)){
   result.writer=writer->serial;
   if((result.word=writtenWord(*writer,offset)))return result;
   if(!writer->uniformSource||offset<writer->offset||writer->size<4||offset-writer->offset>writer->size-4)return result;
   hostField=*writer->uniformSource;hostField.offset+=offset-writer->offset;hostField.size=4;
  }
  // Sample coherent staging memory at successful submission, never retain its pointer.
  const auto origin=buffers.find(hostField.handle);
  if(origin!=buffers.end()&&isolatedWord(hostField,hostField.offset)&&!(origin->second.usage&transferDst)&&
     coherentAllocations.count(origin->second.memory)&&host(origin->second,hostField.offset,4,&result.mapping)){
   result.hostSource=hostField;
  }
  return result;
 }
 bool canReadback(uintptr_t command,const ObservedUniform& id){
  std::lock_guard<std::mutex> lock(m);
  if(!id.transferable||id.word||id.hostSource.generation||pendingOverflow.count(command)||!uniformCurrentLocked(id))return false;
  const auto* last=fieldWriter(command,id);
  return id.writer==(last?last->serial:0);
 }
 bool uniformCurrent(const ObservedUniform& id){
  std::lock_guard<std::mutex> lock(m);return uniformCurrentLocked(id);
 }
 // Submit-time scope checks need several adjacent components from the same
 // mapped UBO. Never extend a scalar copy or an unverified mapping to a span.
 template<size_t N> bool uniformSpan(const ObservedUniform& id,uint32_t start,std::array<float,N>& out){
  std::lock_guard<std::mutex> lock(m);
  if(!id.hostSource.generation||id.writer||!uniformCurrentLocked(id)||start%4||
     start>id.bound.size||sizeof(out)>id.bound.size-start)return false;
  const auto& buffer=buffers.at(id.bound.handle);
  if(buffer.writer||(buffer.usage&transferDst)||!coherentAllocations.count(buffer.memory)||
     !isolatedWord(id.bound,id.bound.offset+start,sizeof(out)))return false;
  uint64_t version=0;
  const auto* bytes=host(buffer,id.bound.offset+start,sizeof(out),&version);
  if(!bytes||version!=id.mapping)return false;
  std::memcpy(out.data(),bytes,sizeof(out));return true;
 }
 std::optional<float> uniformValue(const ObservedUniform& id){
  std::lock_guard<std::mutex> lock(m);
  if(!uniformCurrentLocked(id))return {};
  auto word=id.word;
  if(id.hostSource.generation){
   uint64_t version=0;word=hostUniform(id.hostSource,version);
   if(version!=id.mapping)return {};
  }
  if(!word)return {};
  float result;std::memcpy(&result,&*word,sizeof(result));return result;
 }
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
 // Short rotating windows on the control thread, independent of Unity ticks.
 // The manual "full" capture retains its existing limits and file format.
 void publicWindow(uint64_t index){
  if(!publicAudit.enabled||!inspectShaders)return;
  std::lock_guard<std::mutex> lock(m);
  const auto now=evidenceNow();
  evidenceWindow=std::make_shared<const EvidenceWindow>(EvidenceWindow{"public-"+std::to_string(index),now,now+125000});
  // A busy scene may consume the entire cap before the HUD. Rotate past
  // previously sampled pipelines only after saturation. A descriptor may
  // keep its identity across new UBO values: deduplicate within one window.
  for(unsigned i=0;i<2;i++){
   auto& previous=deferredPipelines[i];
   if(index%8==0||evidencePipelines[i].size()<windowLimit(i))previous.clear();
   else for(const auto& entry:evidenceUses[i])previous.insert(entry.first);
   evidencePipelines[i].clear();evidenceUses[i].clear();
  }
  windowCall=0;
  evidenceUniformBytes=fillUniformBytes=0;
  fillSamples=0;
  evidenceSamples.clear();sampledTextures.clear();sampledFields.clear();
  evidenceUntil.store(evidenceWindow->endUs,std::memory_order_relaxed);
 }
 bool evidenceActive()const{
  const auto until=evidenceUntil.load(std::memory_order_relaxed);
  return until&&evidenceNow()<until;
 }
 bool captureEvidence(EvidenceCall& call,bool compute,const ResourceSlot* verifiedSample=nullptr,bool fillCandidate=false,
                      const EvidenceField* field=nullptr,const std::unordered_set<uint32_t>* probes=nullptr){
  std::lock_guard<std::mutex> lock(m);
  if(!evidenceWindow||!call.pipeline)return false;
  const auto now=evidenceNow();
  auto& seen=evidencePipelines[compute];
  const auto found=commands.find(call.command);
  if(now>=evidenceWindow->endUs)return false;
  const bool fill=publicAudit.enabled&&!compute&&!verifiedSample&&fillCandidate;
  call.waterMode.reset();call.textureProbe.reset();
  if(publicAudit.enabled){
   ++windowCall;
   if(found==commands.end())return false;
   const auto& sets=compute?found->second.compute:found->second.graphics;
   // Diagnostic lanes cannot activate an override. Keep late effects and HUD
   // controls even after the normal budgets expire. Only consult cached hashes.
   if(!compute&&!fill&&probes&&!probes->empty()&&sampledTextures.size()<probeLimit){
    const auto* resources=drawResourcesLocked(call.command);
    const auto probe=[&](const auto& list){
     for(const auto& resource:list){
      if(resource.slot.kind==ResourceKind::Texture&&!resource.raw&&probes->count(resource.hash)&&
         sampledTextures.emplace(call.pipeline,resource.hash).second){
       call.textureProbe=resource;break;
      }
     }
    };
    probe(resources->observed);
    if(!call.textureProbe)probe(resources->vertexDescriptors); // array elements, never derived hashes
   }
   if(!compute&&!fill&&field&&sampledFields.size()<probeLimit&&field->slot.kind==ResourceKind::Constant){
    const auto ref=descriptorResource(sets,field->slot);
    if(ref&&uint64_t(field->byte)+4<=ref->size&&sampledFields.insert(call.pipeline).second)
     call.waterMode=*field;
   }
   // HUD sprites can arrive after the ordinary scene budget is exhausted.
   // Reserve a bounded, separate sample per view on proven texture slots.
   // This records evidence only, never a match or a state transition.
   if(call.textureProbe||call.waterMode){
    // At most two additional groups of probeLimit samples per window.
   }else if(!compute&&verifiedSample&&verifiedSample->kind==ResourceKind::Texture){
    if(evidenceSamples.size()>=32)return false;
    const auto ref=descriptorResource(sets,*verifiedSample);
    if(!ref||!evidenceSamples.emplace(call.pipeline,ref->handle,ref->generation).second)return false;
   }else if(fill){
    // Ordered fills can share every descriptor and draw argument. Keep
    // duplicates within their existing 40-call budget.
    if(fillSamples>=40)return false;
    ++fillSamples;
   }else{
    if(seen.size()>=windowLimit(compute)||deferredPipelines[compute].count(call.pipeline))return false;
    // UI atlases and bars often use the same pipeline with different
    // descriptor contents. A pipeline-only key would keep just the first.
    uint64_t key=call.pipeline;
    auto mix=[&](uint64_t v){key^=v+0x9e3779b97f4a7c15ull+(key<<6)+(key>>2);};
    for(const auto& bound:sets.sets)if(bound.handle){
     mix(bound.handle);mix(bound.generation);
     const auto d=descriptors.find(bound.handle);
     if(d!=descriptors.end())mix(d->second.readVersion);
     for(const auto& it:bound.offsets)mix(it.second);
    }
    mix(call.arguments[0]);mix(call.arguments[2]);
    auto& visits=evidenceUses[compute];
    // A full set of ordered bars can include stamina, energy and bond.
    if(visits.size()>=128||visits[call.pipeline]>=16||!seen.insert(key).second)return false;
    ++visits[call.pipeline];
   }
   if(!attachEvidenceReceipt(call))return false;
   call.windowCall=windowCall;
  }else if(seen.size()>=(compute?24u:64u)||!seen.insert(call.pipeline).second)return false;
  call.window=evidenceWindow;call.atUs=now;
  evidenceBindingsLocked(call,compute,fill,false);
  return true;
 }
 bool attachEvidenceReceipt(EvidenceCall& call){
  if(evidenceOwn.size()>=256&&!evidenceOwn.count(call.command))return false;
  auto& ticket=evidenceOwn[call.command];
  if(!ticket){
   ticket=std::make_shared<EvidenceReceipt>();ticket->id=++evidenceSerial;
   evidenceCommands[call.command].push_back(ticket);
  }
  call.recording=ticket;
  return true;
 }
 void evidenceBindingsLocked(EvidenceCall& call,bool compute,bool fill,bool matched){
  call.bindings.clear();
  size_t matchedBytes=0;
  const auto found=commands.find(call.command);
  if(found==commands.end())return;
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
   if((matched||publicAudit.enabled)&&(slot.kind==ResourceKind::Texture||slot.kind==ResourceKind::Constant||slot.kind==ResourceKind::Storage)){
    const auto& set=(compute?state.compute:state.graphics).sets.at(slot.set);
    item.set=set.handle;item.setGeneration=set.generation;
    if(auto dyn=set.offsets.find({slot.binding,slot.element});dyn!=set.offsets.end())item.dynamic=dyn->second;
    if(slot.kind==ResourceKind::Texture){
     const auto view=views.find(binding.handle);
     if(view!=views.end()&&view->second.id==binding.generation){
      item.mip=view->second.mip;item.layer=view->second.layer;
      const auto texture=images.find(view->second.image);
      if(texture!=images.end()&&texture->second.generation==view->second.generation){
       const auto& im=texture->second;
       item.width=im.width;item.height=im.height;item.mips=im.mips;item.layers=im.layers;item.format=im.format;
      }
     }
    }
   }
   if(binding.kind==ResourceKind::Constant||binding.kind==ResourceKind::Storage||binding.kind==ResourceKind::Vertex){
    const auto* newest=latestBufferWrite(call.command,binding.handle,[&](const auto& write){
     return write.generation==binding.generation&&overlaps(binding.offset,binding.size,write.offset,write.size);
    });
    item.writer=newest?newest->serial:buffers.at(binding.handle).writer;
   }
   if(slot.kind==ResourceKind::Constant){
    // A material block can exceed 1 KiB. Bound the additional diagnostics
    // per matched sample, independently of the scene audit window.
    const auto max=std::min<uint64_t>(binding.size/4,matched?512:256);
    auto& uniformBytes=matched?matchedBytes:fill?fillUniformBytes:evidenceUniformBytes;
    const bool targeted=call.waterMode&&call.waterMode->slot==slot;
    const auto& receipt=call.recording;
    if(item.writer){
     for(uint64_t i=0;i<max;++i){item.words.push_back(recordedBufferWord(call.command,binding,4*i));}
     if(std::none_of(item.words.begin(),item.words.end(),[](const auto& word){return word.has_value();})){item.words.clear();}
    }else if((matched||publicAudit.enabled)&&!compute&&call.recording&&!pendingOverflow.count(call.command)&&
             max&&(targeted||binding.size==max*4)&&
             (targeted?receipt->probeUniforms<probeLimit:
              uniformBytes+binding.size<=(matched?4096u:16384u)&&(fill?receipt->fillUniforms<80:
               receipt->uniforms.size()-receipt->fillUniforms-receipt->probeUniforms<128))&&
             !call.recording->submitUs.load()){
     auto request=std::make_shared<EvidenceUniform>();
     auto& id=request->id;
     id.slot=slot;id.bound=binding;id.set=item.set;id.setGeneration=item.setGeneration;
     id.descriptor=descriptors.at(item.set).slots.at({slot.binding,slot.element});
     // Large scene blocks exceed the general snapshot limit. Keep only
     // the proven field in that case and preserve its original byte offset.
     if(targeted&&binding.size!=max*4){
      id.relative=call.waterMode->byte;request->words.resize(1);
     }else request->words.resize(max);
     if(targeted)++receipt->probeUniforms;else uniformBytes+=binding.size;
     call.recording->uniforms.emplace_back(request);
     if(fill)++call.recording->fillUniforms;
     item.uniform=std::move(request);
    }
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
  // A target binding may be beyond the ordinary 32-slot snapshot.
  const auto priority=[&](const ResourceSlot& slot){
   if(const auto ref=descriptorResource(sets,slot))add(slot,*ref);
  };
  if(call.waterMode)priority(call.waterMode->slot);
  if(call.textureProbe)priority(call.textureProbe->slot);
  for(unsigned i=0;i<sets.sets.size()&&call.bindings.size()<32;++i){
   const auto& bound=sets.sets[i];
   const auto descriptorsAt=descriptors.find(bound.handle);
   if(descriptorsAt==descriptors.end()||descriptorsAt->second.generation!=bound.generation)continue;
   for(const auto& [key,binding]:descriptorsAt->second.slots){
    const ResourceSlot slot{binding.kind,i,key.first,key.second};
    if((call.waterMode&&call.waterMode->slot==slot)||(call.textureProbe&&call.textureProbe->slot==slot))continue;
    if(const auto resource=descriptorResource(sets,slot)){add(slot,*resource);}
    if(call.bindings.size()>=32)break;
   }
  }
 }
 void noteEvidence(ShaderDrawSample sample){
  std::lock_guard<std::mutex> lock(m);
  constexpr size_t maxBytes=32u<<20;
  if(publicAudit.enabled&&shaderDrawSamples.size()>=128+2*probeLimit)return;
  for(auto* module:{&sample.vertex,&sample.fragment,&sample.compute}){
   if(!*module||evidenceModules.count(*module))continue;
   const auto bytes=(*module)->size()*sizeof(uint32_t);
   if(bytes>maxBytes-evidenceBytes||(publicAudit.enabled&&evidenceModules.size()>=4096)){
    if(publicAudit.enabled)publicAudit.once("capture-limit","SPIR-V module budget reached");
    module->reset();continue;
   }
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
   if(input.skinWriteEpoch!=skinWriteEpoch&&!latestBufferWrite(command,handle,[&](const auto& write){
    return write.generation==input.generation&&write.offset==offset&&write.size==bytes&&write.hash.has_value();
   }))return {};
   identity={input.generation,input.skinRevision,bytes,{},offset};
   if(!validate)return identity;
   const auto* address=host(input,offset,bytes,&snapshot.mapping);
   if(!address||latestBufferWrite(command,handle,[&](const auto& write){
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
  if(latestBufferWrite(command,handle,[&](const auto& write){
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
  if(latestBufferWrite(command,ref.handle,[&](const auto& write){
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
  const auto* last=latestBufferWrite(command,handle,[&](const auto& write){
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
  const auto* last=latestBufferWrite(command,range.handle,[&](const auto& write){
   return write.generation==range.generation&&overlaps(range.offset,range.size,write.offset,write.size);
  });
  if(const auto opaque=opaqueSkinWrites.find(command);opaque!=opaqueSkinWrites.end()&&
     (!last||size_t(last-pending.at(command).ordered.data())<opaque->second))return SkinInputIdentity{};
  if(!last)return {};
  return SkinInputIdentity{range.generation,last->serial,range.size,{},range.offset};
 }
 struct SkinMapping {bool exposed=true,live=true;uint64_t changed=0;bool explicitFlush=false;};
 SkinMapping skinMapping(const ResourceBinding& range){
  std::lock_guard<std::mutex> lock(m);
  const auto at=buffers.find(range.handle);
  if(at==buffers.end())return {};
  const auto& b=at->second;
  if(!b.bound||b.generation!=range.generation||!range.size||range.offset>=b.size||
     range.size>b.size-range.offset||b.size>UINT64_MAX-b.memoryOffset)return {};
  const auto history=mappedMemory.find(b.memory);
  if(history==mappedMemory.end())return {false,false,0};
  const auto active=maps.find(b.memory);
  const auto first=b.memoryOffset+range.offset;
  const bool live=active!=maps.end()&&active->second.offset<first+range.size&&
     (first<=active->second.offset||first-active->second.offset<active->second.size);
  const auto stamp=history->second.last(first,range.size);
  return {stamp!=0,live,stamp,explicitFlushAllocations.count(b.memory)!=0};
 }
 bool skinHostMapped(const ResourceBinding& range){
  return skinMapping(range).exposed;
 }
 uint64_t skinCommittedWrite(const ResourceBinding& range,uint64_t recordedWriter,bool allowMapped=false){
  std::lock_guard<std::mutex> lock(m);
  const auto at=buffers.find(range.handle);
  if(at==buffers.end()||!at->second.bound||at->second.generation!=range.generation||
     !range.size||range.offset>=at->second.size||range.size>at->second.size-range.offset||
     (!allowMapped&&hostExposed(at->second,range))||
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
 struct PartMisses {
  std::atomic<uint64_t> resources{0},pose{0},current{0},previous{0},host{0},budget{0},beforeFirst{0},historyReset{0};
 };
 std::deque<PartMisses> partMisses;
 void notePartMiss(unsigned profile,SkinMiss reason){
  if(profile>=partMisses.size())return;
  auto& part=partMisses[profile];
  if(reason==SkinMiss::Resources)part.resources.fetch_add(1,std::memory_order_relaxed);
  if(reason==SkinMiss::Pose)part.pose.fetch_add(1,std::memory_order_relaxed);
  if(reason==SkinMiss::OutputBudget)part.budget.fetch_add(1,std::memory_order_relaxed);
 }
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
 std::atomic<uint64_t> gpuBudgetBytes{0};
 std::atomic<bool> gpuBudgetFromDriver{false};
 std::atomic<uint64_t> gpuTextureBytes{0},gpuGeometryBytes{0},gpuEvictions{0},gpuDescriptorSets{0};
 std::atomic<uint64_t> temporaryAllocations{0},temporaryPeakBytes{0},temporaryBudgetFallbacks{0};
 std::atomic<uint64_t> computeDispatches{0},skinKernelDispatches{0},skinOutputCaptures{0};
 std::atomic<uint64_t> earlySkinMatches{0},nativeSkinReused{0},sharedPoseDraws{0};
 std::array<std::atomic<uint64_t>,2> tintDraws{},tintMisses{};
 std::atomic<uint64_t> skinDispatches{0};
 std::atomic<uint64_t> skinCrossDraws{0};
 // Host completion and mapping lifetimes are independent. Mapping an unrelated
 // staging allocation does not let the CPU modify a live skin output.
 std::atomic<uint64_t> skinHostEpoch{1},skinMapEpoch{1};
 std::array<std::atomic<uint64_t>,unsigned(SkinSync::Total)> skinSyncCalls{};
 uint64_t skinHostSync(SkinSync source){
  skinSyncCalls[unsigned(source)].fetch_add(1,std::memory_order_relaxed);
  return 1+skinHostEpoch.fetch_add(1,std::memory_order_acq_rel);
 }
 std::array<std::atomic<uint64_t>,unsigned(SkinHostReject::Total)> skinHostFailures{};
 std::atomic<uint64_t> skinOriginalVertices{0},skinModVertices{0},skinPackedVertices{0};
 std::atomic<uint64_t> skinLiveTrims{0},skinLiveSaved{0},skinCompactJobs{0};
 std::atomic<uint64_t> skinTrimmedDispatches{0},skinSavedVertices{0};
 std::atomic<uint64_t> skinSharedInputs{0},skinNativeRangeReuse{0};
 std::atomic<uint64_t> skinPairedDispatches{0},skinPairFallbacks{0};
 std::atomic<uint64_t> skinPairState{0},skinPairPipeline{0},skinPairPending{0},skinPairedSplits{0},skinPairMultiple{0},skinPairPublic{0};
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
   for(auto& buffer:buffers)for(auto& upload:buffer.second.matches){
    upload.candidates=0;
    for(size_t i=0;i<upload.count;i++){
     if(auto probe=probes.find(upload.hashes[i].value);probe!=probes.end()){
      upload.candidates|=1u<<i;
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
     u.count=count;u.candidates=(1u<<count)-1;if(count)++st.drawProbeUploads;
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
  renderDraws.clear();renderedUi.clear();renderedOriginalIni.clear();profileDraws.clear();partMisses.clear();skinTimes.clear();skinBoneErrors.clear();skinLayoutMisses.clear();
  resizeProfileStats();
  replaceDrawHashes(hashes);
 }
 void resizeProfileStats(){
  while(renderDraws.size()<renderMods.size()){
   renderDraws.emplace_back(0);renderedUi.emplace_back(0);renderedOriginalIni.emplace_back(false);
  }
  while(profileDraws.size()<skinMods.size()){
   profileDraws.emplace_back(0);partMisses.emplace_back();skinBoneErrors.emplace_back(0);skinTimes.emplace_back();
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
  if(*std::atomic_load(&activeRenderMods)!=*profiles)++renderSelection;
  const bool needed=std::any_of(profiles->begin(),profiles->end(),[&](unsigned i){return controlProfiles.count(i);});
  if(!needed&&observeVertexInputs.load(std::memory_order_relaxed))++streamSession;
  observeVertexInputs.store(needed,std::memory_order_release);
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
 void noteShaderDraw(ShaderDrawSample sample,EvidenceCall call={}){
  constexpr size_t maxBytes=8u<<20;
  std::lock_guard<std::mutex> lock(m);
  const auto words=(sample.fragment?sample.fragment->size():0)+(sample.vertex?sample.vertex->size():0);
  const auto bytes=words*sizeof(uint32_t);
  if(shaderDrawCount>=maxShaderDrawSamples||bytes>maxBytes-shaderDrawBytes)return;
  // The broad scene window may be over before the first matching skin.
  // Capture command-visible updates now. For mapped constants the same
  // validated submission receipt as public evidence owns the snapshot.
  if(inspectShaders&&!publicAudit.enabled&&call.command&&call.pipeline){
   const auto cmd=commands.find(call.command);
   if(cmd!=commands.end()&&cmd->second.graphics.pipeline==call.pipeline){
    call.atUs=evidenceNow();
    call.window=std::make_shared<EvidenceWindow>(EvidenceWindow{"matched-draw",call.atUs,call.atUs});
    attachEvidenceReceipt(call);
    evidenceBindingsLocked(call,false,false,true);
    sample.evidence=std::move(call);
   }
  }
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
 void allocatedExplicitFlush(uint64_t memory){
  std::lock_guard<std::mutex> lock(m);explicitFlushAllocations.insert(memory);
 }
 void allocatedCoherent(uint64_t memory){
  std::lock_guard<std::mutex> lock(m);coherentAllocations.insert(memory);
 }
 void freedMemory(uint64_t memory){
  std::lock_guard<std::mutex> lock(m);
  maps.erase(memory);
  mappedMemory.erase(memory);
  dedicatedBuffers.erase(memory);coherentAllocations.erase(memory);explicitFlushAllocations.erase(memory);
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
  RenderPerf::Scope measure(perf,RenderPerf::BufferTrack);
  std::lock_guard<std::mutex> l(m);auto b=buffers.find(buffer);if(b==buffers.end())return;
  unindexBinding(buffer,b->second);
  if(b->second.bound){b->second.matches.clear();b->second.origins.clear();b->second.captured=false;}
  b->second.memory=memory;b->second.memoryOffset=offset;b->second.bound=true;b->second.skinCrc=0;b->second.writer=0;
  ++b->second.skinRevision;b->second.signatures.clear();b->second.readVersion=++resourceVersion;b->second.skinWriteEpoch=skinWriteEpoch;
  auto& aliases=bindingsByMemory[memory];aliases.offsets.emplace(offset,buffer);aliases.widest=std::max(aliases.widest,b->second.size);
 }
 void mapped(uint64_t memory,uint64_t offset,uint64_t size,const void* p){
  RenderPerf::Scope measure(perf,RenderPerf::BufferTrack);std::lock_guard<std::mutex> l(m);
  mappedMemory[memory].record(offset,size,1+skinMapEpoch.fetch_add(1,std::memory_order_release));
  maps[memory]={static_cast<const uint8_t*>(p),offset,size,++resourceVersion};
 }
 void unmapped(uint64_t memory){
  RenderPerf::Scope measure(perf,RenderPerf::BufferTrack);
  std::lock_guard<std::mutex> l(m);
  const auto at=maps.find(memory);
  if(at==maps.end())return;
  mappedMemory[memory].record(at->second.offset,at->second.size,1+skinMapEpoch.fetch_add(1,std::memory_order_release));
  maps.erase(at);
 }
 void skinHostRange(uint64_t memory,uint64_t offset,uint64_t size){
  std::lock_guard<std::mutex> l(m);
  const auto at=maps.find(memory);
  if(at==maps.end()||!size){skinHostSync(SkinSync::UnknownRange);return;}
  mappedMemory[memory].record(offset,size,1+skinMapEpoch.fetch_add(1,std::memory_order_release));
 }
 // A copy into an index buffer: each region's source bytes, as written into the staging memory before the copy.
 void copied(uint64_t src,uint64_t dst,const Copy* regions,uint32_t count,uintptr_t command=0){
  RenderPerf::Scope measure(perf,RenderPerf::BufferTrack);
  std::lock_guard<std::mutex> l(m);auto d=buffers.find(dst);if(d==buffers.end())return;auto s=buffers.find(src);
  if(gpuBuffersEnabled()&&(d->second.usage&(resourceUsages|transferDst)))for(uint32_t i=0;i<count;i++){
   const auto& r=regions[i];if(!r.size||r.dstOffset>d->second.size||r.size>d->second.size-r.dstOffset)continue;
   std::optional<uint32_t> hash;
   if(r.size<=maxBlob)hash=bufferResource(command,{ResourceKind::Vertex,src,r.srcOffset,r.size},true);
   PendingWrite write{dst,d->second.generation,r.dstOffset,r.size,0,0,false,hash};
   if(command&&observeVertexInputs.load(std::memory_order_relaxed)&&s!=buffers.end()&&
      (s->second.usage&(0x20|0x80|transferDst))&&(d->second.usage&(0x80|0x1))){
    const ResourceBinding source{ResourceKind::Vertex,src,r.srcOffset,r.size,s->second.generation};
    write.streams=std::make_shared<const StreamSource>(StreamSource{source,{},streamSession.load(std::memory_order_relaxed)});
   }
   if(command&&(d->second.usage&0x10)&&observeUniforms.load(std::memory_order_relaxed)&&s!=buffers.end()&&
      r.srcOffset<s->second.size&&r.size<=s->second.size-r.srcOffset){
    write.uniformSource=std::make_shared<const ResourceBinding>(
       ResourceBinding{ResourceKind::Constant,src,r.srcOffset,r.size,s->second.generation});
   }
   saveBufferWrite(command,write,d->second);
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
 // A sampled descriptor may itself be an array element. Never treat an
 // arbitrary image layer, mip, atlas rectangle, or another binding as ps-tN.
 std::optional<ObservationIdentity> sampledObservation(uintptr_t command,const ResourceSlot& slot,const TextureAliases& aliases,
                                                        const std::vector<ResourceMatch>& hits){
  std::lock_guard<std::mutex> lock(m);
  const auto cmd=commands.find(command);
  if(cmd==commands.end()||pendingOverflow.count(command)||slot.kind!=ResourceKind::Texture)return {};
  const auto& graphics=cmd->second.graphics;
  const auto ref=descriptorResource(graphics,slot);
  if(!ref)return {};
  const auto at=views.find(ref->handle);
  if(at==views.end()||at->second.id!=ref->generation)return {};
  const auto& v=at->second;
  if(v.mip||v.layer||!v.texture2D)return {};
  const auto image=images.find(v.image);
  if(image==images.end())return {};
  const auto& img=image->second;
  if(img.generation!=v.generation||img.dimensions!=2||img.layers!=1||img.depth!=1||img.samples!=1)return {};
  const auto hash=textureResource(command,ref->handle,ref->generation);
  if(!hash)return {};
  std::optional<uint32_t> pc;
  // A full D3D resource descriptor hash and its raw CRC can both exist. A
  // collision between two distinct filter rules is not a slot mapping.
  for(const auto& hit:hits){
   if(!(hit.slot==slot)||hit.raw.value_or(hit.hash)!=*hash)continue;
   if(pc&&pc!=hit.hash)return {};
   pc=hit.hash;
  }
  if(const auto alias=aliases.find(*hash);alias!=aliases.end()){
   const auto& shape=alias->second;
   if(img.format!=shape.format||img.width!=shape.width||img.height!=shape.height||img.mips!=shape.mips)return {};
   if(pc&&pc!=shape.pc)return {};
   pc=shape.pc;
  }
  const auto& set=graphics.sets.at(slot.set);
  return ObservationIdentity{{slot,pc.value_or(*hash),*hash},v.image,v.generation,0,ref->handle,ref->generation,set.handle,set.generation};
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
    result.handle=vb.handle;result.generation=vb.generation;result.offset=vb.offset;result.size=vb.size;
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
   return bufferResource(0,{ResourceKind::Vertex,id.handle,id.offset,id.size,id.generation},false,false)==hit.raw.value_or(hit.hash);
  for(const auto& upload:b->second.matches)if(upload.observable&&(!id.upload||id.upload==upload.seq)){
   for(size_t i=0;i<upload.count;i++)if(upload.hashes[i].value==hit.hash)return true;
  }
  return false;
 }
 // Swap the observation window atomically with its filters. A command recorded
 // for an earlier character must not inherit the next character's mesh labels.
 std::vector<LodDraw> lodWindow(bool reset,bool enabled=false,std::set<LodRange> ranges={}){
  std::lock_guard<std::mutex> lock(m);
  if(reset){
   lodWatching=enabled&&inspectResources&&allForms;
   lodRanges=std::move(ranges);lodRecorded.clear();
  }
  std::vector<LodDraw> result;result.swap(lodSubmitted);return result;
 }
 void beginCommands(uintptr_t command){std::lock_guard<std::mutex> l(m);
  if(lodWatching)lodRecorded.erase(command);
  if(!evidenceCommands.empty()){evidenceCommands.erase(command);evidenceOwn.erase(command);}
  drawBindings.erase(command);commands.erase(command);pending.erase(command);pendingOverflow.erase(command);opaqueSkinWrites.erase(command);}
 void executeCommands(uintptr_t primary,uintptr_t secondary){
  std::lock_guard<std::mutex> l(m);auto p=pending.find(secondary);
  if(!evidenceCommands.empty()&&primary!=secondary&&evidenceCommands.size()<512){
   if(auto it=evidenceCommands.find(secondary);it!=evidenceCommands.end()){
    auto& tickets=evidenceCommands[primary];
    for(const auto& receipt:it->second)if(tickets.size()<64)tickets.push_back(receipt);
   }
  }
  if(pendingOverflow.count(secondary)){
   pendingOverflow.insert(primary);
   if(auto at=commands.find(primary);at!=commands.end()){invalidate(at->second,RenderPerf::DrawOverflow);}
  }
  if(primary==secondary)return;
  if(lodWatching&&lodRecorded.size()<512){
   if(auto found=lodRecorded.find(secondary);found!=lodRecorded.end()){
    const auto& rows=found->second;auto& dst=lodRecorded[primary];
    for(const auto& row:rows)addLodDraw(dst,row);
   }
  }
  if(auto cmd=commands.find(primary);cmd!=commands.end()){cmd->second.compute={};}
  if(const auto opaque=opaqueSkinWrites.find(secondary);opaque!=opaqueSkinWrites.end()){
   opaqueSkinWrites[primary]=pendingWriteCount(primary)+opaque->second;
  }
  if(p==pending.end())return;
  // Inserting the primary can rehash pending. References remain valid.
  const auto& child=p->second;
  if(!child.checks.empty()){
   auto& dst=pending[primary];
   const auto base=dst.ordered.size();
   for(const auto& check:child.checks){
    if(dst.checks.size()>=maxResourceWrites)break;
    dst.checks.emplace_back(base+check.first,check.second);
   }
  }
  for(const auto& w:child.ordered)saveWrite(primary,w);
  for(const auto& [handle,img]:child.images){
   if(img.lost)recordImage(primary,handle,img.generation,nullptr);
   else for(const auto& op:img.ops)recordImage(primary,handle,img.generation,&op);
  }
 }
 // Called solely after validation of the native kernel, count, strides,
 // matrix range and non-overlapping descriptors. No model replacement needed.
 void skinOutput(uintptr_t command,const ResourceBinding& position,const ResourceBinding& blend,const ResourceBinding& output){
  std::lock_guard<std::mutex> lock(m);
  if(!currentStream(output))return;
  PendingWrite write{output.handle,output.generation,output.offset,output.size,0,0,false,{}};
  if(currentStream(position)&&currentStream(blend)&&position.size==output.size&&
     position.size%40==0&&blend.size==position.size/40*32&&observeVertexInputs.load(std::memory_order_relaxed))
   write.streams=std::make_shared<const StreamSource>(StreamSource{position,blend,streamSession.load(std::memory_order_relaxed)});
  saveBufferWrite(command,write,buffers.at(output.handle));
 }
 // Draw recording snapshots bindings only. Producer selection must wait for
 // actual queue order, including primary/secondary command buffer composition.
 void recordVertexCheck(uintptr_t command,VertexObservation check,bool unknown=false){
  std::lock_guard<std::mutex> lock(m);
  auto found=commands.find(command);
  if(found==commands.end()||pendingOverflow.count(command))return;
  auto& vertices=found->second.vertices;
  if(check.usesPosition)check.vertex=vertices[0];
  if(check.auxiliaryStride)check.auxiliary=vertices[1];
  if(auto i=drawBindings.find(command);check.draw.indexed&&i!=drawBindings.end())
   check.index={ResourceKind::Index,i->second.buffer,i->second.offset,~0ull,i->second.generation};
  if(check.direct.empty()&&check.draw.indices.empty()){
   if(!unknown||!currentStream(check.vertex)||!(buffers.at(check.vertex.handle).usage&(0x20|transferDst)))return;
  }
  auto& journal=pending[command];
  if(journal.checks.size()<maxResourceWrites)journal.checks.emplace_back(journal.ordered.size(),std::move(check));
 }
 void submitted(uintptr_t command,uint64_t queue=0,std::vector<VertexObservation>* accepted=nullptr){std::lock_guard<std::mutex> l(m);
  if(lodWatching&&queue)submitLodDraws(command);
  if(publicAudit.enabled||!evidenceCommands.empty()){
   const auto order=++evidenceSubmissions;
   if(auto at=evidenceCommands.find(command);at!=evidenceCommands.end()){
    const auto now=evidenceNow();
    for(const auto& ticket:at->second){
     if(ticket->submittedCount.fetch_add(1,std::memory_order_relaxed))continue;
     ticket->queue=queue;ticket->submittedOrder=order;
     for(const auto& weak:ticket->uniforms)if(auto sample=weak.lock())readEvidenceUniform(*sample);
     ticket->uniforms.clear();
     ticket->submitUs.store(now,std::memory_order_release);
    }
   }
  }
  auto journal=pending.find(command);
  if(journal!=pending.end())for(const auto& [handle,updates]:journal->second.images){
   auto dest=images.find(handle);
   if(dest==images.end()||dest->second.generation!=updates.generation)continue;
   auto& image=dest->second;
   if(updates.lost)image.hashes.clear();
   else for(const auto& op:updates.ops)applyImage(image,op);
   image.readVersion=++resourceVersion;
  }
  if(pendingOverflow.count(command)){
   ++graphicsEpoch;
   for(auto& b:buffers){b.second.origins.clear();b.second.signatures.clear();b.second.writer=0;++b.second.skinRevision;}
   return;
  }
  const auto opaque=opaqueSkinWrites.find(command);
  if(opaque!=opaqueSkinWrites.end()){++skinWriteEpoch;}
  if(journal==pending.end())return;
  const auto& writes=journal->second.ordered;
  const auto& checks=journal->second.checks;
  size_t cursor=0;
  for(size_t i=opaque==opaqueSkinWrites.end()?0:opaque->second;i<=writes.size();++i){
   if(accepted&&queue)while(cursor<checks.size()&&checks[cursor].first<=i){
    const auto& entry=checks[cursor++];
    if(entry.first!=i)continue;
    auto observation=entry.second;
    const auto& vb=observation.vertex;
    if(currentStream(vb)){
     for(const auto& v:buffers.at(vb.handle).origins){
      if(v.epoch==skinWriteEpoch&&v.session==streamSession.load(std::memory_order_relaxed)&&v.queue==queue&&v.offset==vb.offset&&v.size<=vb.size){
       observation.origin=v;break;
      }
     }
    }
    auto& aux=observation.auxiliary;
    if(!currentStream(aux)||!observation.origin||uint64_t(observation.auxiliaryStride)*(observation.origin->size/40)>
       std::min(aux.size,buffers.at(aux.handle).size-aux.offset))aux={};
    if(!currentStream(observation.index))observation.draw.indices.clear();
    else{
     auto& ids=observation.draw.indices;
     const auto& matches=buffers.at(observation.index.handle).matches;
     ids.erase(std::remove_if(ids.begin(),ids.end(),[&](const auto& id){
      return !id.observable||!id.upload||std::none_of(matches.begin(),matches.end(),[&](const auto& upload){
       return upload.observable&&upload.seq==id.upload&&upload.dataHash==id.raw;
      });
     }),ids.end());
    }
    if(!observation.direct.empty()||!observation.draw.indices.empty()||
       (observation.origin&&(observation.origin->raw[0]||observation.origin->raw[1])))accepted->push_back(std::move(observation));
   }
   if(i<writes.size())remember(writes[i],queue);
  }
 }
 void updated(uintptr_t command,uint64_t dst,uint64_t offset,uint64_t size,const void* data,
              std::optional<uint32_t> fill={}){
  RenderPerf::Scope measure(perf,RenderPerf::BufferTrack);
  if(!gpuBuffersEnabled())return;
  std::lock_guard<std::mutex> l(m);auto d=buffers.find(dst);if(d==buffers.end()||offset>=d->second.size)return;
  if(size==~0ull&&!data)size=d->second.size-offset;
  if(fill){size-=size%sizeof(uint32_t);}
  if(!size||size>d->second.size-offset)return;
  std::optional<uint32_t> hash;if(data&&size<=65536)hash=crc32c(0,data,size_t(size));
  PendingWrite write{dst,d->second.generation,offset,size,0,0,false,hash};
  if(command&&(data||fill)&&(canReadShadow(dst,d->second)||
     ((d->second.usage&0x10)&&observeUniforms.load(std::memory_order_relaxed)&&d->second.shadowEligible))){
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
  result.legacy=hash.legacy;result.cause=CopyUnknown;saveWrite(command,result);
 }
 void copiedImage(uintptr_t command,uint64_t src,uint64_t dst,const ImageCopy& copy,const void* hostBytes=nullptr){
  if(!gpuEnabled())return;
  std::lock_guard<std::mutex> l(m);const auto target=images.find(dst);if(target==images.end())return;
  auto& image=target->second;if(copy.mip>=image.mips||copy.layer>=image.layers)return;
  PendingWrite result{dst,image.generation,0,0,copy.mip,copy.layer,true,{}};
  const unsigned w=std::max(1u,image.width>>copy.mip),h=std::max(1u,image.height>>copy.mip);
  const auto source=buffers.find(src);
  const auto bw=image.blockWidth,bh=image.blockHeight;
  UploadMiss miss=!image.blockBytes?Unsupported:!hostBytes&&source==buffers.end()?NoSource:InvalidRange;
  if((copy.whole||copy.rectangle)&&copy.x<w&&copy.y<h&&copy.width&&copy.height&&
     copy.width<=w-copy.x&&copy.height<=h-copy.y&&(hostBytes||source!=buffers.end())&&image.blockBytes&&bw&&bh&&
     copy.x%bw==0&&copy.y%bh==0&&(!(copy.width%bw)||copy.width==w-copy.x)&&(!(copy.height%bh)||copy.height==h-copy.y)){
   const auto cols=[&](unsigned n){return (uint64_t(n)+bw-1)/bw*image.blockBytes;};
   const auto bytes=cols(copy.width),pitch=cols(copy.rowLength?copy.rowLength:copy.width);
   const auto rows=(uint64_t(copy.height)+bh-1)/bh,layerRows=(uint64_t(copy.layerStrideRows?copy.layerStrideRows:copy.height)+bh-1)/bh;
   const auto rowBytes=cols(w),total=rowBytes*((uint64_t(h)+bh-1)/bh);
   const auto size=hostBytes?uint64_t(maxBlob):source->second.size;
   if(bytes<=pitch&&pitch<=maxBlob&&rows<=layerRows&&layerRows<=maxBlob&&total<=maxBlob&&copy.offset<=size&&
      copy.layerIndex<=(size-copy.offset)/(pitch*layerRows)){
    const auto offset=copy.offset+copy.layerIndex*pitch*layerRows;
    const auto n=(rows-1)*pitch+bytes;
    const bool complete=copy.width==w&&copy.height==h;
    result.total=uint32_t(total);result.prefix=uint32_t(std::min(total,uint64_t(w)*h));
    if(pendingOverflow.count(command))miss=JournalFull;
    else if(n<=maxBlob&&n<=size-offset){
     const auto* prior=hostBytes?nullptr:latestBufferWrite(command,src,[&](const auto& write){
      return write.generation==source->second.generation&&overlaps(offset,n,write.offset,write.size);
     });
     const auto* data=hostBytes?static_cast<const uint8_t*>(hostBytes)+offset:prior?nullptr:host(source->second,offset,n);
     if(prior&&prior->bytes&&offset>=prior->offset&&n<=prior->bytes->size()&&
        offset-prior->offset<=prior->bytes->size()-n)data=prior->bytes->data()+(offset-prior->offset);
     miss=data?TileLimit:prior?PriorWrite:NoHost;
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
  result.cause=miss;
  if(inspectResources){++imageUploads;if(result.tiles)++imageTiles;else if(!result.hash){++imageUnknown;++imageMisses[miss];}}
  saveWrite(command,result);
 }
 std::optional<uint32_t> shaderCreated(uint64_t handle,const void* data,size_t size){
  std::optional<uint32_t> digest;
  if(data&&size&&size<=maxBlob)digest=crc32c(0,data,size);
  std::lock_guard<std::mutex> l(m);
  if(digest)shaders.insert_or_assign(handle,*digest);else shaders.erase(handle);
  return digest;
 }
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
  if(generation)state.vertexLimit=std::max(state.vertexLimit,slot+1);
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
   if(to.handle==sets[i]&&to.generation==set->second.generation&&to.offsets.size()==dynamic.size()){
    // Descriptor layout and dynamic keys are fixed for this allocation.
    for(const auto& key:dynamic){
     auto& old=to.offsets.at(key);
     const auto value=offsets[consumed++];
     if(!compute&&old!=value)c.constantsCurrent=false;
     old=value;
    }
    continue;
   }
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
  windowSamples.fill(0);if(!result.empty())sampleLimit=6;
  return result;
 }
 std::deque<std::string> takeImageSamples(){
  std::lock_guard<std::mutex> l(m);std::deque<std::string> out;out.swap(imageSamples);
  if(imageUploads||imageCopies||imageGpuWrites||imageSamplesDropped||imageJournalLost||staleViews||staleImages){
   out.push_front("uploads="+std::to_string(imageUploads)+" split="+std::to_string(imageTiles)+
    " unreadable="+std::to_string(imageUnknown)+" copies="+std::to_string(imageCopies)+" other_writes="+std::to_string(imageGpuWrites)+
    " unsupported="+std::to_string(imageMisses[Unsupported])+" no_source="+std::to_string(imageMisses[NoSource])+
    " invalid_range="+std::to_string(imageMisses[InvalidRange])+" journal_full="+std::to_string(imageMisses[JournalFull])+
    " prior_write="+std::to_string(imageMisses[PriorWrite])+" no_host="+std::to_string(imageMisses[NoHost])+
    " tile_limit="+std::to_string(imageMisses[TileLimit])+" image_journal_lost="+std::to_string(imageJournalLost)+" samples_dropped="+std::to_string(imageSamplesDropped)+
    " stale_view="+std::to_string(staleViews)+" stale_image="+std::to_string(staleImages));
   staleViews=staleImages=0;
   imageMisses.fill(0);imageSamplesDropped=imageJournalLost=0;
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
  RenderPerf::Scope measure(perf,RenderPerf::DrawMatch);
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
  SkinHit compatibility,remainder,unpacked;bool remainderConflict=false,unpackedConflict=false;
  std::shared_ptr<const SkinFrameSelection> pinned;
  bool frameRead=false;
  auto accept=[&](SkinHit& hit,unsigned profile,unsigned slot,uint32_t relative,bool& ambiguous,std::optional<uint32_t> hash={}){
   if(!frameRead){pinned=pinSkinFrames(command,std::atomic_load(&skinFrames));frameRead=true;}
   if(pinned){if(!pinned->allows(profile))return;profile=pinned->resolve(profile);}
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
   std::optional<uint32_t> lodRule;
   // Most game draws have no matching rules. Keep the surrounding resource
   // checks and LOD observations even when this mask is empty.
   for(unsigned bits=upload.candidates;bits;bits&=bits-1){
    const unsigned i=__builtin_ctz(bits);
    if(!(upload.hashes[i].widths&(state.width==2?1:2)))continue;
    const auto hash=upload.hashes[i].value;auto probe=probes.find(hash);if(probe==probes.end())continue;
    if(identities){identities->push_back({hash,uint32_t((begin-upload.offset)/state.width),uint32_t(upload.bytes/state.width),
                                         upload.observable&&!pendingOverflow.count(command)&&upload.bytes%state.width==0,upload.seq,upload.dataHash});}
    auto& draws=probe->second.draws;
    if(skin&&allSkins){
     const auto relative=uint32_t((begin-upload.offset)/state.width);
     const auto rules=iniSkinRules.find(hash);
     if(rules!=iniSkinRules.end()){
      iniChecked=true;if(lodWatching)lodRule=hash;
      for(const auto& rule:rules->second){
       if(baseVertex||count%3||upload.bytes%state.width)continue;
       if(rule.excludedFirst&&instances==1&&!firstInstance&&!rule.excludedFirst->count(relative)&&skinActive(rule.profile)){
        accept(remainder,rule.profile,rule.slot,relative,remainderConflict,hash);
       }
       if(rule.unpackedFirst&&instances==1&&!firstInstance&&rule.unpackedFirst->count(relative)&&skinActive(rule.profile)){
        accept(unpacked,rule.profile,rule.slot,relative,unpackedConflict,hash);
       }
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
    if(!recordDrawHashes||draws.size()==maxDrawsPerHash||std::any_of(draws.begin(),draws.end(),[&](const Draw& d){return d.upload==upload.seq&&d.bindOffset==state.offset&&d.indexBits==8*state.width&&d.first==first&&d.count==count&&d.instances==instances&&d.baseVertex==baseVertex&&d.firstInstance==firstInstance;}))continue;
    draws.push_back({upload.seq,state.buffer,upload.offset,state.offset,first,uint32_t((begin-upload.offset)/state.width),count,instances,firstInstance,baseVertex,8*state.width,hash});
   }
   if(lodWatching&&upload.observable&&upload.bytes%state.width==0&&lodRecorded.size()<512){
    const uint32_t relative=uint32_t((begin-upload.offset)/state.width),total=uint32_t(upload.bytes/state.width);
    if(iniChecked||lodRanges.count({total,relative,count})){
     addLodDraw(lodRecorded[command],{{upload.seq,state.buffer,upload.offset,state.offset,first,relative,count,instances,
        firstInstance,baseVertex,8*state.width,0},state.generation,total,upload.dataHash,lodRule});
    }
   }
   break;
  }
  if(skin){
   if(conflict){*skin={};noteSkinMiss(SkinMiss::Ambiguous);}
   else if(!*skin){
    if(remainderConflict||unpackedConflict||(unpacked&&remainder))noteSkinMiss(SkinMiss::Ambiguous);
    else if(unpacked&&!compatibility&&!compatConflict){*skin=unpacked;skin->emptySegmentOnly=true;}
    else if(remainder&&!compatibility&&!compatConflict){*skin=remainder;skin->skipRemainder=true;}
    else if(iniChecked)noteSkinMiss(SkinMiss::DrawRange);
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
void reservePage(bool debug) noexcept;
bool install(std::string& detail,std::string* installDebug=nullptr);
void preparePaimonTextures(const std::string& modelDir,bool skin=false);
void configureVulkanProbes(std::vector<uint32_t> probes);
std::string missingPublicLibraries(const std::string& shared,const std::string& converted);
void stageVulkanRegistry(const std::string& shared,const std::vector<std::string>& selected,const std::vector<std::string>& compatibility);
std::vector<std::string> publishVulkanRegistry(bool enabled,const std::vector<std::string>& selected,
                                             const std::vector<std::string>& compatibility,const std::string& fit);
}
