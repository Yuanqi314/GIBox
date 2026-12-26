// SPDX-License-Identifier: GPL-3.0-only
// GIBox 3DMigoto logic core: command lists and when they run.
// Ported from 3DMigoto (XXMI fork) at a7847eae (see third_party/3dmigoto/README.md):
//  - IniHandler.cpp: ParseCommandList, ParseCommandListLine, ParseConstantsSection, RegisterGlobalVariable, the
//    TextureOverride section keys and sort order, RegisterPresetKeyBindings;
//  - CommandList.cpp: AddCommandToList (pre/post placement), local variables and their scopes, the if / else if /
//    else / endif parser and IfCommand::run, RunExplicitCommandList, CheckTextureOverrideCommand, handling,
//    VariableAssignment, the draw command keys, _RunCommandList (recursion limit, abort), process_texture_filter;
//  - Override.cpp: key types (activate, hold, toggle, cycle), conditions, cycles (wrap, smart), the global save of
//    held keys, transitions, and the key "run" lists;
//  - HackerDXGI.cpp RunFrameActions and Present: the order [Present] pre, input, transitions, frame_number++, the
//    game's Present, [Present] post, with named presets evaluated between input and transitions;
//    HackerContext.cpp: [Constants] pre then post, BeforeDraw / AfterDraw.
// GPU operations are represented as
// a recorded effect or a diagnostic; nothing here touches DirectX, Windows, Unity or JNI.
#pragma once
#include "expr.hpp"
#include "input.hpp"
#include <algorithm>
#include <atomic>
#include <array>
#include <cfloat>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <deque>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>
#include <set>

namespace migoto {

struct AttachmentRef {
 uint64_t view=0,generation=0;
 explicit operator bool()const{return view&&generation;}
 bool operator==(const AttachmentRef& other)const{return view==other.view&&generation==other.generation;}
};
struct ImageDimensions {
 uint32_t width=0,height=0,layers=0,mips=0;
 uint32_t dimensions=2,depth=1,samples=0,format=0,bindFlags=0,knownBindFlags=0;
};
struct BufferDescription {uint64_t bytes=0;uint32_t stride=0,bindFlags=0,knownBindFlags=0;};
struct BufferRef {
 uint64_t handle=0,generation=0,offset=0,size=0;
 uint32_t stride=0; // Raw access uses four bytes, which is not a D3D StructureByteStride.
 uint32_t misc=0; // Declared BUFFER_STRUCTURED / BUFFER_ALLOW_RAW_VIEWS only.
 uint32_t format=0; // Optional backend texel format.
 explicit operator bool()const{return handle&&generation;}
 bool operator==(const BufferRef& other)const{
  return std::tie(handle,generation,offset,size,stride,misc,format)==std::tie(other.handle,other.generation,other.offset,other.size,other.stride,other.misc,other.format);
 }
};
// Resources include packed assets, observed game bindings and tracked Vulkan attachment views.
struct Ref {
 enum Kind {None,Null,Game,Mod,Attachment,Buffer} kind=None;uint32_t hash=0;std::string resource;bool hashKnown=true;
 uint64_t owner=0;
 AttachmentRef attachment{};
 std::shared_ptr<const void> attachmentLease{};
 // A private snapshot is not visible until the producing command buffer is submitted.
 std::shared_ptr<uint64_t> depthPublication{};
 BufferRef buffer{};
 std::shared_ptr<const void> bufferLease{};
 uint64_t bindingVersion=0;
 std::optional<uint32_t> worldOffset{};
 // Immutable source of a full file-to-UAV initialization, never a claim
 // that the mutable buffer still has the same bytes as its source.
 std::shared_ptr<const std::string> fileSeed{};
 // Namespace lifetime and GPU retirement are independent. Recording retains
 // the strong lease even if the defining program has since been replaced.
 std::weak_ptr<const uint64_t> session{};
 bool managed()const{return (kind==Buffer&&buffer&&bufferLease)||(kind==Attachment&&attachmentLease);}
 bool liveOwner()const{
  if(!owner||!managed())return true;
  const auto token=session.lock();
  return token&&*token==owner;
 }
 static Ref game(uint32_t h){Ref r;r.kind=Game;r.hash=h;return r;}
 static Ref mod(const std::string& k){Ref r;r.kind=Mod;r.resource=k;return r;}
 static Ref attached(AttachmentRef view){Ref r;r.kind=Attachment;r.hashKnown=false;r.attachment=view;return r;}
 bool operator==(const Ref& o)const{return kind==o.kind&&hash==o.hash&&resource==o.resource&&hashKnown==o.hashKnown&&owner==o.owner&&attachment==o.attachment&&buffer==o.buffer&&worldOffset==o.worldOffset;}
 bool operator!=(const Ref& o)const{return !(*this==o);}
};
struct ResourceAllocation {
 Ref ref;
 const char* error=nullptr;
 bool pending=false; // A retryable, queued allocation, never a usable resource.
};
using AttachmentAllocation=ResourceAllocation;

enum class BufferTexel {None,Float,UInt,SInt,Float4};
struct BufferDeclaration {
 uint64_t size=0;
 uint32_t stride=0;
 const char* error=nullptr;
 uint32_t misc=0;
 BufferTexel texel=BufferTexel::None;
};
struct FrameLimit {
 uint64_t frame=UINT64_MAX;
 uint32_t maximum=0,used=0;
 bool invalid=false;
};
struct ResourceDef {
 mutable FrameLimit limit{};
 std::string name,shortName,ns,path;
 std::map<std::string,std::string> values;
 std::optional<BufferDeclaration> buffer{};
 std::string attachmentFormat{};
};
struct ResourcePool;
struct PoolState {
 struct Element {std::optional<uint32_t> key;uint64_t used=UINT64_MAX,generation=0;float variable=0;bool variableWritten=false,saveVariable=false;};
 std::vector<Element> elements;
 std::map<uint32_t,size_t> slots;
 std::weak_ptr<ResourcePool> source;
 size_t size=0,next=0;
 uint64_t lastExpiration=UINT64_MAX;
};
struct ResourcePool : std::enable_shared_from_this<ResourcePool> {
 enum Mode {Ring,Static,Fifo,Spatial} mode=Ring;
 ResourceDef definition;
 PoolState state;
 uint64_t expiration=UINT64_MAX;
 uint32_t identity=0,radius=1;
 float defaultValue=0;
 bool allocateOnRead=false,refreshOnRead=false,resetOnExpiration=true,resetOnTypeChange=true,persist=false;
 ResourcePool& root(){
  auto* pool=this;
  while(auto source=pool->state.source.lock()){pool=source.get();}
  return *pool;
 }
 std::string key(size_t i)const{
  return definition.name+"["+std::to_string(i)+"]@"+std::to_string(state.elements[i].generation);
 }
 std::string variableKey(size_t i)const{return "$"+definition.name+"["+std::to_string(i)+"]";}
};
inline std::string attachmentFormat(const ResourceDef& definition){
 const auto& fields=definition.values;
 const auto format=fields.find("format"),type=fields.find("type");
 if(format==fields.end()||fields.size()!=(type==fields.end()?1u:2u)||
    (type!=fields.end()&&lower(trim(type->second))!="texture2d"))return {};
 return lower(trim(format->second));
}
inline std::string bufferKind(std::string type){
 type=lower(trim(type));
 if(type=="rwbuffer")return "buffer";
 if(type=="rwstructuredbuffer")return "structuredbuffer";
 if(type=="rwbyteaddressbuffer"||type=="byteaddressbuffer"||type=="rwrawbuffer")return "rawbuffer";
 return type;
}
inline std::optional<BufferDeclaration> bufferDeclaration(const ResourceDef& definition){
 const auto& fields=definition.values;
 const auto type=fields.find("type");
 if(type==fields.end()||fields.count("filename")||fields.count("data"))return {};
 const auto kind=bufferKind(type->second);
 BufferTexel texel=BufferTexel::None;
 if(kind=="buffer"&&fields.count("format")&&(fields.count("array")||fields.count("byte_width"))){
  auto format=lower(trim(fields.at("format")));
  if(startsWith(format,"dxgi_format_"))format.erase(0,12);
  if(format=="r32_float")texel=BufferTexel::Float;
  else if(format=="r32_uint")texel=BufferTexel::UInt;
  else if(format=="r32_sint")texel=BufferTexel::SInt;
  else if(format=="r32g32b32a32_float")texel=BufferTexel::Float4;
  else return BufferDeclaration{0,0,"声明式 Typed Buffer 暂仅支持 R32_FLOAT、R32_UINT、R32_SINT 和 R32G32B32A32_FLOAT"};
 }else if(kind!="structuredbuffer"&&kind!="rawbuffer")return {};
 for(const auto& field:fields){
  const auto& name=field.first;
  if(name=="format"&&texel!=BufferTexel::None)continue;
  if(name!="type"&&name!="stride"&&name!="array"&&name!="byte_width"){
   return BufferDeclaration{0,0,"声明式 Vulkan Buffer 含有尚未支持的资源属性"};
  }
 }
 const auto number=[&](const char* key,uint32_t fallback){
  const auto it=fields.find(key);
  if(it==fields.end())return fallback;
  const auto value=trim(it->second);
  uint32_t out=0;
  const auto end=value.data()+value.size();
  const auto result=std::from_chars(value.data(),end,out);
  return result.ec==std::errc{}&&result.ptr==end?out:0;
 };
 const unsigned unit=texel==BufferTexel::Float4?16:4;
 const auto stride=number("stride",kind=="structuredbuffer"?0:unit);
 const auto length=number("array",0);
 const uint64_t size=fields.count("byte_width")?number("byte_width",0):uint64_t(stride)*length;
 if(!stride||stride%4||(kind=="structuredbuffer"&&stride>2048)||(kind!="structuredbuffer"&&stride!=unit)||!size||size%stride){
  return BufferDeclaration{0,0,"声明式 Vulkan Buffer 的 stride、array 或 byte_width 无效"};
 }
 return BufferDeclaration{size,stride,nullptr,kind=="structuredbuffer"?0x40u:kind=="rawbuffer"?0x20u:0u,texel};
}
using CpuBuffer=std::shared_ptr<const std::vector<uint8_t>>;
using CpuBuffers=std::map<std::string,CpuBuffer>;
inline float storedFloat(const std::vector<uint8_t>& bytes,uint64_t offset){
 float value=0;
 if(offset<=bytes.size()&&sizeof(value)<=bytes.size()-offset){std::memcpy(&value,bytes.data()+offset,sizeof(value));}
 return value;
}

struct DrawArguments {
 bool indexed=false;
 uint32_t count=0,instances=1,first=0,firstInstance=0;
 int32_t baseVertex=0;
 // XXMI DrawCallInfo.h exposes Draw through DrawIndexedInstanced as values 1 to 4.
 float drawType()const{
  return float(1+unsigned(indexed)+2*unsigned(instances!=1||firstInstance!=0));
 }
};

// One draw as the adapter sees it: what the game bound, the draw arguments it knows, and the order in which the
// host configuration (d3dx.ini ShaderOverride / ShaderRegex lists) runs checktextureoverride for it. That order is
// configuration, not 3DMigoto code, so the adapter states it.
struct ListSection;
struct DrawInfo {
 std::map<std::string,Ref> bindings;
 std::vector<std::string> checks;
 std::map<std::string,float> call;   // vertex_count, index_count, instance_count, first_vertex, first_index, first_instance, ...
 std::optional<DrawArguments> callerGeometry{};
 bool live=false;
 bool presentGraphics=false;
 bool isolateComposites=false;
 std::function<AttachmentAllocation(uint64_t,const ResourceDef&)> presentTarget{};
 bool shaderParams=false;
 std::function<bool(const std::vector<std::string>&)> skinShaderResources{};
 bool shaderRegex=false;
 bool shaderRegexOutline=false;
 bool offsetRegex=false;
 // Device-proven equivalents of public API lists. Author lists retain their original identity.
 const std::map<const ListSection*,ListSection*>* nativeLists=nullptr;
 // A verified material-only replacement. Never changes shader filter values.
 const std::map<const ListSection*,ListSection*>* materialLists=nullptr;
 bool packedMaterials=false;
 unsigned reflectedMaterials=0;
 std::array<unsigned,3> sampledRoles{~0u,~0u,~0u};
 bool packedSkinInputs=false;
 bool deformSkin=false;
 BufferRef priorDeformation{};
 std::string vulkanMatch{};
 std::vector<std::string> shaderLists{};
 std::map<std::string,std::vector<std::pair<uint32_t,std::string>>> vulkanSlotMatches{};
 // Only for a verified, image-only alias. Ordinary ps-t0 writes are literal.
 std::string diffuseOverride{};
 std::map<std::string,ImageDimensions> sampledShapes{};
 std::map<std::string,BufferDescription> bufferShapes{};
 std::function<std::optional<ImageDimensions>(const Ref&)> describeSampled{};
 std::function<std::optional<float>(const Ref&,uint64_t)> readCpuBuffer{};
 // Only verified, ordered public observations may schedule a field store.
 // A missing sample must not roll back preceding INI instructions (e.g. counts).
 std::function<bool(std::string_view,uint32_t,const Var&)> observedStore{};
 std::function<Ref(const std::string&)> bufferAt{};
 std::function<std::optional<Ref>(const std::vector<std::string>&,const std::string&)> worldAt{};
 std::function<Ref(const std::string&)> sampledAt{};
 std::function<ResourceAllocation(const Ref&)> resolveBuffer{};
 std::function<ResourceAllocation(uint64_t,const std::string&,const Ref&)> allocateBuffer{};
 std::function<ResourceAllocation(uint64_t,const std::string&,const BufferDeclaration&)> declaredBuffer{};
 std::function<const char*(const Ref&)> checkBufferCopy{};
 std::function<bool(const Ref&)> validBuffer{};
 std::function<bool(const Ref&)> foreignBuffer{},validAttachment{};
 std::function<bool(const Ref&)> hasModAsset{};
 std::function<std::optional<std::array<uint32_t,2>>()> renderTargetSize{};
 std::function<Ref(const std::string&)> attachmentAt{};
 std::function<Ref()> backBufferAt{};
 std::function<std::optional<ImageDimensions>(AttachmentRef)> describeAttachment{};
 std::function<AttachmentAllocation(uint64_t,const std::string&,AttachmentRef,std::string_view,bool)> allocateAttachment{};
 std::function<const char*(const Ref&)> checkAttachmentCopy{};
 bool attachmentClears=false;
};
struct ShaderRegexInputs {
 struct IndexSpan {uint32_t offset=0,count=0;};
 struct TransparencyMatch {
  IndexSpan range;
  size_t request;
  bool confirmMaterial,backFace;
  bool operator==(const TransparencyMatch& other)const{
   return range.offset==other.range.offset&&range.count==other.range.count&&request==other.request&&
          confirmMaterial==other.confirmMaterial&&backFace==other.backFace;
  }
 };
 std::array<Ref,2> textures{};
 // Two vec4 rows in the Vulkan uniform block, indexed as INI params 69 and 70.
 std::array<float,8> params{0,1,1,0,0,0,0,0};
 bool transparency=false,backFace=false;
 std::vector<TransparencyMatch> transparencyMatches{};
 // Captured per issued draw, before ShaderRegex's post list cleans the virtual slots.
 struct Offset {
  std::array<float,4> params{0,0,0,1};
  std::array<std::array<float,4>,2> centers{};
  unsigned unavailable=0;
  bool enabled()const{return params[0]!=0||params[1]!=0;}
  bool operator==(const Offset& other)const{
   return params==other.params&&centers==other.centers&&unavailable==other.unavailable;
  }
 } offset{};
 bool hsvEnabled()const{
  return std::fmod(std::trunc(std::fabs(params[0])),4.f)==2.f&&
         (params[5]!=0||params[6]!=0||params[7]!=0);
 }
 bool transparentLayer()const{return params[4]<-1.f;}
 bool suppressLayerOutline()const{
  return (params[4]==-10.f||params[4]==-20.f)&&std::fmod(std::trunc(std::fabs(params[0])),2.f)==0.f;
 }
 bool texFx()const{return textures[0].kind==Ref::Mod||textures[1].kind==Ref::Mod||params[3]!=0||transparentLayer();}
 explicit operator bool()const{return offset.enabled()||texFx();}
};
struct IssuedDraw {std::string kind,where,line;std::vector<float> args;bool automatic=false,fromCaller=false;std::map<std::string,Ref> bindings;
 struct Indirect {Ref buffer;uint64_t offset=0;std::optional<std::array<uint32_t,5>> words{};};
 std::optional<Indirect> indirect{};
 std::vector<std::string> shaderStack{};
 std::map<unsigned,Ref> outputs{};
 std::optional<std::array<uint32_t,2>> viewport{};
 std::map<std::pair<int,char>,float> shaderParams{};
 ShaderRegexInputs shaderRegex{};
 bool probePoint=false;
 bool autoVertices()const{return kind=="draw"&&automatic;}
 bool scopedNonIndexed()const{
  return !shaderStack.empty()&&!automatic&&!fromCaller&&(kind=="draw"||kind=="drawinstanced");
 }
 std::optional<DrawArguments> explicitArguments()const{
  if(automatic||fromCaller)return {};
  const bool indexed=kind=="drawindexed"||kind=="drawindexedinstanced";
  const bool instanced=kind=="drawinstanced"||kind=="drawindexedinstanced";
  if(indirect){
   if(!indirect->words||!instanced)return {};
   const auto& words=*indirect->words;
   int32_t base=0;
   if(indexed){std::memcpy(&base,&words[3],sizeof(base));}
   return DrawArguments{indexed,words[0],words[1],words[2],words[indexed?4:3],base};
  }
  if(!indexed&&kind!="draw"&&kind!="drawinstanced")return {};
  const size_t base=instanced?3:2;
  if(args.size()!=(indexed?3u:2u)+(instanced?2u:0u))return {};
  for(size_t i=0;i<args.size();i++){
   const double value=args[i];
   const bool signedValue=indexed&&i==base;
   const auto minimum=signedValue?double(INT32_MIN):0;
   const auto maximum=signedValue?double(INT32_MAX):double(UINT32_MAX);
   if(value<minimum||value>maximum||std::floor(value)!=value)return {};
  }
  DrawArguments result;
  result.indexed=indexed;
  result.count=uint32_t(args[0]);result.first=uint32_t(args[instanced?2:1]);
  if(indexed){result.baseVertex=int32_t(args[base]);}
  if(instanced){
   result.instances=uint32_t(args[1]);result.firstInstance=uint32_t(args[indexed?4:3]);
  }
  return result;
 }
};
struct AttachmentClear {
 std::optional<unsigned> colorSlot;
 AttachmentRef view{};
 std::shared_ptr<const void> imageLease{};
 std::array<float,4> value{};
 uint8_t stencil=0;
 bool depthOnly=false,stencilOnly=false,afterCaller=false;
 size_t beforeDraw=0,order=0;
 std::string where;
 Ref buffer{};
 uint32_t bufferPattern=0;
 bool privateScratch=false;
};
struct ResourceCopy {
 Ref source,destination;
 bool afterCaller=false;
 size_t beforeDraw=0,order=0;
 std::string where;
 bool resolve=false;
};
struct AttachmentBinding {
 unsigned slot; // 0–7 color, 8 depth/stencil
 Ref source;
 bool afterCaller=false;
 size_t beforeDraw=0,order=0;
 std::string where;
};
struct DrawResult {
 bool baseSkin=false,missingMaterial=false,reflectedMaterial=false;
 struct TransparencyRequest {
  IssuedDraw draw;
  size_t beforeDraw;
  bool afterCaller;
  size_t pairedDraws=0;
 };
 bool skip=false;                        // handling = skip: the game's own draw does not happen
 std::vector<IssuedDraw> draws;          // draws the command lists issue, with the slots at that moment
 size_t preDraws=0;
 bool unsupported=false;
 bool pointerRead=false;
 std::vector<std::string> unsupportedCommands;
 std::vector<std::string> omittedComposites{};
 struct Composite {
  size_t beforeDraw,order;
  std::shared_ptr<DrawResult> plan;
  std::string where;
 };
 std::vector<Composite> composites{};
 std::map<std::string,Ref> bindings;     // the slots after the pre lists
 std::vector<std::string> matched;       // TextureOverride sections run (pre), in order
 std::vector<std::string> customShaders; // run = CustomShader...: recorded, not executed
 std::vector<std::string> shaderCalls;
 ShaderRegexInputs shaderRegex{};
 std::vector<TransparencyRequest> texFxRequests{};
 std::vector<std::string> texFxNotes{};
 std::vector<AttachmentClear> clears{};
 std::vector<ResourceCopy> copies{};
 std::vector<AttachmentBinding> outputs{};
 std::vector<std::array<float,4>> pointerRegions{};
 size_t nextAttachmentOrder()const{return clears.size()+copies.size()+outputs.size();}
};

// Everything that happened, in order; tests compare these against upstream's semantics.
struct Event {enum Kind {Assign,Branch,Run,Bind,Draw,Skip,Abort,Match,Key,Unported} kind;std::string where,detail;float before=0,after=0;};

class Engine;
struct Command;
struct FramePreset;
struct PresetTriggers {
 bool triggered=false,excluded=false;
 std::set<const Command*> unique;
};
using ResourceBindings=std::map<std::string,Ref>;
struct DrawUndo {
 // A speculative resource selection must never consume the real random stream.
 bool probing=false,indeterminate=false;
 Engine* engine=nullptr;
 bool persistDirty=false;
 bool publicPersistDirty=false;
 std::map<Var*,float> vars;
 std::map<FrameLimit*,FrameLimit> limits;
 std::map<std::pair<int,char>,std::optional<float>> params;
 std::map<std::pair<ResourceBindings*,std::string>,std::optional<Ref>> resources;
 std::map<FramePreset*,PresetTriggers> presets;
 std::map<ResourcePool*,PoolState> pools;
 std::map<ResourcePool*,ResourcePool> poolDefinitions;
 DrawUndo()=default;
 DrawUndo(const DrawUndo&)=delete;
 DrawUndo& operator=(const DrawUndo&)=delete;
 ~DrawUndo();
 void begin(Engine&);
 void remember(ResourceBindings&,const std::string&);
 void commit(){engine=nullptr;}
};
struct RunState;
// kind: what a command is, for the parser's endif and the import scan (no RTTI: the Android build may not have it).
enum class Kind {Other,Check,Assign,Else,If,Run,Bind,Draw,CustomShader,Store,Clear,Preset,Skip,Unported,Unbind};
struct Command {std::string line;virtual ~Command()=default;virtual void run(RunState&)=0;virtual Kind kind()const{return Kind::Other;}};
using CommandPtr=std::shared_ptr<Command>;
struct CommandList {std::vector<CommandPtr> commands;bool post=false;std::string section,unavailable{};bool captureTexFxDraw=false;};
// A section with command lists ([TextureOverride], [CommandList], [Present], [Constants], a key's run). Locals live
// with the section, start at 0 and keep their value between runs (upstream static_vars).
struct ListSection {std::string name,ns;CommandList pre,post;std::deque<Var> locals;FrameLimit limit{};};

struct FuzzyNumber {enum Op {Any,Eq,Ne,Lt,Le,Gt,Ge} op=Any;uint32_t value=0;
 bool matches(uint32_t v)const{switch(op){case Any:return true;case Eq:return v==value;case Ne:return v!=value;case Lt:return v<value;case Le:return v<=value;case Gt:return v>value;case Ge:return v>=value;}return false;}};
inline FuzzyNumber::Op fuzzyOperator(std::string& text){
 const std::pair<std::string_view,FuzzyNumber::Op> operators[]={
  {"<=",FuzzyNumber::Le},{">=",FuzzyNumber::Ge},{"==",FuzzyNumber::Eq},{"!=",FuzzyNumber::Ne},
  {"=",FuzzyNumber::Eq},{"!",FuzzyNumber::Ne},{"<",FuzzyNumber::Lt},{">",FuzzyNumber::Gt}};
 for(const auto& [token,op]:operators)if(text.compare(0,token.size(),token)==0){text=trim(text.substr(token.size()));return op;}
 return FuzzyNumber::Eq;
}
inline std::optional<uint32_t> descriptorNumber(std::string_view text,int base=10){
 uint32_t value=0;
 const auto parsed=std::from_chars(text.data(),text.data()+text.size(),value,base);
 return parsed.ec==std::errc{}&&parsed.ptr==text.data()+text.size()?std::optional(value):std::nullopt;
}
inline std::optional<FuzzyNumber> fuzzyNumber(std::string text){
 const auto op=fuzzyOperator(text);
 const auto number=descriptorNumber(text);
 return number?std::optional(FuzzyNumber{op,*number}):std::nullopt;
}
enum DescriptionField {DescWidth,DescHeight,DescDepth,DescLayers,DescMips,DescSamples,DescBytes,DescStride,DescTotal};
using DescriptionValues=std::array<uint64_t,DescTotal>;
struct DescriptionPredicate {
 FuzzyNumber cmp;
 int first=-1,second=-1;
 uint32_t numerator=1,denominator=1;
 bool matches(uint64_t lhs,const DescriptionValues& desc)const{
  if(!lhs||lhs>UINT32_MAX)return false;
  if(first<0)return cmp.matches(uint32_t(lhs));
  auto rhs=desc[first];
  const auto scale=second<0?1:desc[second];
  if(!rhs||!scale||scale>UINT32_MAX||rhs>UINT32_MAX/scale)return false;
  rhs*=scale;
  if(numerator&&rhs>UINT32_MAX/numerator)return false;
  return FuzzyNumber{cmp.op,uint32_t(rhs*numerator/denominator)}.matches(uint32_t(lhs));
 }
};
inline std::optional<DescriptionPredicate> descriptionPredicate(std::string text){
 if(const auto literal=fuzzyNumber(text)){return DescriptionPredicate{*literal};}
 DescriptionPredicate out;out.cmp.op=fuzzyOperator(text);
 const auto term=[&](std::string_view operators){
  const auto end=text.find_first_of(operators);
  auto token=trim(text.substr(0,end));text=end==text.npos?std::string{}:text.substr(end);
  return token;
 };
 const auto field=[](const std::string& name){
  if(name=="width")return int(DescWidth);
  if(name=="height")return int(DescHeight);
  if(name=="depth")return int(DescDepth);
  if(name=="array")return int(DescLayers);
  return -1;
 };
 out.first=field(term("*/"));
 if(out.first<0)return {};
 if(!text.empty()&&text.front()=='*'){
  text.erase(0,1);const auto rhs=term("*/");
  if(const auto number=descriptorNumber(rhs)){out.numerator=*number;}
  else{
   out.second=field(rhs);
   if(out.second<0)return {};
   if(!text.empty()&&text.front()=='*'){
    text.erase(0,1);const auto number=descriptorNumber(term("/"));
    if(!number)return {};
    out.numerator=*number;
   }
  }
 }
 if(!text.empty()&&text.front()=='/'){
  const auto number=descriptorNumber(trim(text.substr(1)));
  if(!number||!*number)return {};
  out.denominator=*number;text.clear();
 }
 return text.empty()?std::optional(out):std::nullopt;
}
inline std::optional<uint32_t> resourceFormat(std::string_view name){
 constexpr std::pair<uint32_t,std::string_view> formats[]={
  {2,"r32g32b32a32_float"},{10,"r16g16b16a16_float"},{11,"r16g16b16a16_unorm"},{16,"r32g32_float"},
  {24,"r10g10b10a2_unorm"},{26,"r11g11b10_float"},{28,"r8g8b8a8_unorm"},{29,"r8g8b8a8_unorm_srgb"},
  {31,"r8g8b8a8_snorm"},{34,"r16g16_float"},{35,"r16g16_unorm"},{40,"d32_float"},{41,"r32_float"},
  {45,"d24_unorm_s8_uint"},{49,"r8g8_unorm"},{51,"r8g8_snorm"},{54,"r16_float"},{55,"d16_unorm"},
  {56,"r16_unorm"},{61,"r8_unorm"},{63,"r8_snorm"},{71,"bc1_unorm"},{72,"bc1_unorm_srgb"},
  {74,"bc2_unorm"},{75,"bc2_unorm_srgb"},{77,"bc3_unorm"},{78,"bc3_unorm_srgb"},
  {80,"bc4_unorm"},{81,"bc4_snorm"},{83,"bc5_unorm"},{84,"bc5_snorm"},{87,"b8g8r8a8_unorm"},
  {91,"b8g8r8a8_unorm_srgb"},{95,"bc6h_uf16"},{96,"bc6h_sf16"},{98,"bc7_unorm"},{99,"bc7_unorm_srgb"}
 };
 if(name.substr(0,12)=="dxgi_format_"){name.remove_prefix(12);}
 const auto number=descriptorNumber(name);
 for(const auto& [code,text]:formats){if(number==code||text==name)return code;}
 return {};
}
struct DescriptionMatch {
 unsigned dimensions=0;
 uint32_t format=0,bindFlags=0,bindMask=0,miscFlags=0,miscMask=0;
 bool managedOnly=false;
 std::optional<FuzzyNumber> quality{};
 std::array<std::optional<DescriptionPredicate>,DescTotal> fields{};
 bool matches(const DescriptionValues& desc,uint32_t flags,uint32_t known,uint32_t misc=0)const{
  if((managedOnly&&!misc)||(miscMask&&(!misc||(misc&miscMask)!=miscFlags)))return false;
  if(quality&&(desc[DescSamples]!=1||!quality->matches(0)))return false;
  if((bindMask&known)!=bindMask||(flags&bindMask)!=bindFlags)return false;
  for(unsigned i=0;i<fields.size();++i){if(fields[i]&&!fields[i]->matches(desc[i],desc))return false;}
  return true;
 }
};
struct TextureOverride {ListSection* list=nullptr;std::string name;uint32_t hash=0;int priority=0;float filterIndex=FLT_MAX;bool drawMatch=false;std::map<std::string,FuzzyNumber> match;std::string vulkanMatch;
 DescriptionMatch description;
};

struct Transition {float start=0,target=0;double activation=0;int time=-1;bool cosine=false;};
struct Preset {
 std::map<Var*,float> vars,saved;std::map<std::pair<int,char>,float> params,savedParams;int transition=0,releaseTransition=0;bool cosine=false,releaseCosine=false;
 bool conditional=false,active=false,inspectable=false;Expression condition;std::unique_ptr<ListSection> run;   // run: activate (pre) and deactivate (post) lists
};
struct FramePreset {
 Preset settings;
 unsigned required=0;
 PresetTriggers triggers;
};
struct KeySection {
 struct Physical {std::vector<KeyChord> chords;double since=0;bool matched=false,pressed=false;};
 std::string name,ns,type,path;
 std::vector<std::string> keys,backs;
 std::vector<Preset> presets;
 Physical forward,back;
 int available=-1;
 int current=-1;bool wrap=true,smart=true,singleGuard=false,library=false;int delay=0,releaseDelay=0;
 std::string section()const{return ns.empty()?name:name.substr(0,3)+name.substr(ns.size()+5);}
};

struct PackedDrawPolicy {
 std::set<const Command*> omit,optionalFilters;
 std::map<const CommandList*,std::string> probeTargets;
 std::map<const Command*,std::pair<unsigned,float>> materialSelectors;
};
struct RunState:Context {
 const PackedDrawPolicy* packedPolicy=nullptr;
 bool optionalFilter=false,probe=false;
 Engine& e;bool post=false,aborted=false;int recursion=0;const DrawInfo* draw=nullptr;DrawResult* result=nullptr;std::map<std::string,Ref>* bindings=nullptr;std::string thisSlot;bool diffuseTarget=false;
 DrawUndo* undo=nullptr;
 bool observing=false,afterCaller=false;
 // The caller's bindings remain the result of the pre phase. Post commands
 // can read them directly until a slot changes. A nested shader's temporary
 // binding table is already private and must not detach the outer table.
 ResourceBindings* postCopy=nullptr;
 ResourceBindings& writableBindings(){
  if(postCopy&&bindings==&result->bindings){
   *postCopy=*bindings;
   bindings=postCopy;
  }
  return *bindings;
 }
 bool captureTexFxDraw=false;
 const std::string* localTarget=nullptr;
 const Ref* localImage=nullptr;
 bool targetSizeRead=false;
 std::optional<std::array<uint32_t,2>> targetSize{};
 std::map<std::string,Ref> material;
 std::map<unsigned,Ref> outputs;
 std::optional<std::array<uint32_t,2>> viewport;
 using BufferContents=std::variant<Ref,uint32_t,std::monostate>;
 std::map<std::pair<uint64_t,uint64_t>,BufferContents> bufferWrites;
 // A failed preflight may still request downstream scratch of the same
 // shape. These sources are never installed as bindings or copied.
 std::map<std::string,Ref> pendingShapes;
 std::map<std::string,unsigned> copyOccurrences;
 std::string scratchKey(const std::string& where,const std::string& slot){
  // Other commands may be conditional, cold, or emit attachment copies.
  // Only repetitions of this same site need distinct scratch identities.
  auto key="@copy/"+where+"/"+slot;
  const auto index=copyOccurrences[key]++;
  return key+"/"+std::to_string(index);
 }
 std::vector<std::string> shaderStack;
 BufferContents bufferContents(const Ref& ref)const{
  if(ref.kind==Ref::Buffer){
   const auto source=bufferWrites.find({ref.buffer.handle,ref.buffer.generation});
   if(source!=bufferWrites.end())return source->second;
  }
  return ref;
 }
 std::optional<uint32_t> bufferWord(const Ref& ref,uint64_t offset)const;
 explicit RunState(Engine& engine);
 float keywordValue(const Keyword& k)override;float slotFilter(const std::string& slot)override;float param(int i,char c)override;float randomValue(float max)override;
 float resourceProperty(const std::string& slot,ResourceProperty member)override;
 float poolValue(const std::string& name,std::optional<float> value,ResourceProperty member)override;
};

class Engine {
public:
 static constexpr int maxRecursion=256;   // MAX_COMMAND_LIST_RECURSION
 std::map<std::string,std::map<std::string,std::string>> materialCalls;
 std::set<std::string> materialResources;
 std::vector<CommandPtr> materialResets;
 Diagnostics diag;IniSet ini;std::vector<Event>* trace=nullptr;
 std::map<std::string,Var> globals;std::map<std::string,float> initial;
 std::map<std::string,std::unique_ptr<ListSection>> lists;   // lowercase section name -> lists
 std::vector<std::unique_ptr<ListSection>> publicCpuPresent;
 std::map<std::string,ResourceDef> resources;                 // lowercase section name
 std::map<std::string,std::shared_ptr<ResourcePool>> pools;
 std::shared_ptr<const CpuBuffers> cpuBuffers;
 std::map<uint32_t,std::vector<TextureOverride>> overrides;    // sorted by (match_priority, section name)
 std::map<uint32_t,std::vector<TextureOverride>> sampledOverrides;
 std::map<uint32_t,std::vector<TextureOverride>> formatOverrides,heightOverrides,bufferOverrides,strideOverrides,bufferBindOverrides;
 std::vector<KeySection> keys;
 std::map<std::string,FramePreset> framePresets;
 Buttons lastPhysical;
 bool physicalPending=false;
 std::map<std::pair<int,char>,float> params;
 std::map<std::string,Ref> contextBindings;                   // slots set outside a draw (Present, keys)
 ResourceBindings customResources;                           // what `ResourceX = ref ps-t0` left in a [Resource]
 uint64_t resourceBindingVersion=0;
 std::shared_ptr<Engine> publicScope;
 uint64_t resourceOwner=0;
 std::shared_ptr<const uint64_t> resourceSession;
 void ownAllocation(Ref& ref){
  if(resourceOwner&&ref.managed()){
   ref.owner=resourceOwner;ref.session=resourceSession;
  }
 }
 uint64_t attachmentScope=0;
 std::set<std::string> publicOverrides;                       // enabled public rules already routed by the adapter
 std::map<std::string,float> host;                            // host keyword values the adapter provides
 std::function<float()> uniform;                              // optional [0,1) source for deterministic tests
 std::unique_ptr<std::mt19937> randomSource;
 double nowSeconds=0;float frameTime=0,fps=0;uint64_t frameNumber=0;bool persistDirty=false;
 std::map<Var*,Transition> varTransitions;std::map<std::pair<int,char>,Transition> paramTransitions;
 struct GlobalSave {float save=0;int refcount=0;};std::map<Var*,GlobalSave> globalSaves;std::map<std::pair<int,char>,GlobalSave> globalParamSaves;
 std::vector<CommandList*> pendingPost;
 // Select (GIBox, not upstream): a cycle key's preset by its index, activated as a press reaching it would activate it
 // (condition, transition, run); upstream only steps (Down / Back), and mods offer direct jumps as activate keys.
 struct Input {size_t key;enum Kind {Down,Up,Back,Select} kind;int index=-1;uint64_t seq=0;};std::vector<Input> queued;
 // Only the latest App event drives UI feedback. Several INI sections may share the same chord.
 enum class KeyResult {Rejected,Blocked,Applied,Expired};
 uint64_t appSeq=0;KeyResult appResult=KeyResult::Rejected;
 bool sampleKeyGuards=false;
 bool traceKeyGuard=false;
 std::string blockedGuard;
 void appRequest(uint64_t seq,bool expired=false){
  if(!seq)return;
  blockedGuard.clear();
  appSeq=seq;appResult=expired?KeyResult::Expired:KeyResult::Rejected;
 }
 // Capture at rejection, before another key, a transition or Present post
 // can change the values. Never re-evaluate an expression for logging.
 void describeBlockedGuard(const KeySection& key,const Preset& preset){
  blockedGuard="seq="+std::to_string(appSeq)+" frame="+std::to_string(frameNumber)+
   " key="+key.section().substr(0,128)+" condition="+preset.condition.text.substr(0,192);
  if(!preset.inspectable)return;
  std::array<const Var*,8> seen{};
  unsigned count=0;
  const auto visit=[&](auto&& self,const Node* node,unsigned depth)->void{
   if(!node||depth>=32||count==seen.size())return;
   if(node->kind==Node::Variable&&node->var&&std::find(seen.begin(),seen.end(),node->var)==seen.end()){
    seen[count++]=node->var;
    const auto& name=node->var->name;
    const auto split=name.rfind('\\');
    blockedGuard+=" "+(split==std::string::npos?name.substr(0,96):"$"+name.substr(split+1,96))+"="+std::to_string(node->var->value);
   }
   self(self,node->lhs.get(),depth+1);self(self,node->rhs.get(),depth+1);
  };
  visit(visit,preset.condition.root.get(),0);
 }

 void note(Event::Kind k,const std::string& where,const std::string& detail,float before=0,float after=0){if(trace)trace->push_back({k,where,detail,before,after});}
 void limitation(const std::string& where,const std::string& m){diag.add(Diagnostic::Limitation,where,m);}
 void warning(const std::string& where,const std::string& m){diag.add(Diagnostic::Warning,where,m);}
 void seedRandom(uint32_t seed){randomSource=std::make_unique<std::mt19937>(seed);}
 float randomUnit(){
  if(uniform)return uniform();
  if(!randomSource){
   uint32_t seed=uint32_t(std::chrono::steady_clock::now().time_since_epoch().count());
   static std::atomic<uint32_t> sequence{0};
   seed^=sequence.fetch_add(0x9e3779b9u,std::memory_order_relaxed);
   try{seed^=std::random_device{}();}catch(const std::exception&){}
   seedRandom(seed);
  }
  return float((*randomSource)()>>8)/16777216.0f;
 }

 // ---- lookups
 Var* privateGlobal(const std::string& lowName,const std::string& ns){if(!ns.empty()){auto it=globals.find(namespacedVar(lowName,ns));if(it!=globals.end())return &it->second;}
  auto it=globals.find(lowName);return it==globals.end()?nullptr:&it->second;}
 Var* global(const std::string& lowName,const std::string& ns){
  if(auto* var=privateGlobal(lowName,ns)){return var;}
  return publicScope?publicScope->privateGlobal(lowName,ns):nullptr;
 }
 void linkPublic(std::shared_ptr<Engine> shared){
  static std::atomic<uint64_t> nextOwner{1};
  if(publicScope)releasePublicReferences();
  publicScope=std::move(shared);
  resourceOwner=0;
  if(publicScope){
   resourceOwner=nextOwner.fetch_add(1,std::memory_order_relaxed);
   resourceSession=std::make_shared<const uint64_t>(resourceOwner);
   nowSeconds=publicScope->nowSeconds;frameTime=publicScope->frameTime;
   fps=publicScope->fps;frameNumber=publicScope->frameNumber;
  }
 }
 void releasePublicReferences(){
  if(!publicScope)return;
  releasePublicOverrides();
  resourceSession.reset();
  auto& refs=publicScope->customResources;
  for(auto it=refs.begin();it!=refs.end();){
   if(it->second.owner==resourceOwner){it=refs.erase(it);}
   else{++it;}
  }
 }
 uint64_t runtimeResourceScope(){
  static std::atomic<uint64_t> next{1};
  if(!attachmentScope){attachmentScope=next.fetch_add(1,std::memory_order_relaxed);}
  return attachmentScope;
 }
 void dirty(Var* var){
  if(!(var->flags&VarPersist))return;
  if(publicScope&&publicScope->privateGlobal(var->name,"")==var){publicScope->persistDirty=true;}
  else{persistDirty=true;}
 }
 template<class Map>typename Map::mapped_type* bySection(Map& m,const std::string& name,const std::string& ns){std::string n;
  if(!ns.empty()&&namespacedSection(name,ns,n)){auto it=m.find(lower(n));if(it!=m.end())return &it->second;}
  auto it=m.find(lower(name));return it==m.end()?nullptr:&it->second;}
 ListSection* listSection(const std::string& name,const std::string& ns){
  if(auto* p=bySection(lists,name,ns)){return p->get();}
  if(publicScope){if(auto* p=bySection(publicScope->lists,name,ns)){return p->get();}}
  return nullptr;
 }
 FramePreset* framePreset(const std::string& name,const std::string& ns){
  const auto find=[&](const std::string& candidate){
   const auto local=framePresets.find(candidate);
   if(local!=framePresets.end())return &local->second;
   if(publicScope){
    const auto shared=publicScope->framePresets.find(candidate);
    if(shared!=publicScope->framePresets.end())return &shared->second;
   }
   return static_cast<FramePreset*>(nullptr);
  };
  const auto prefixed="preset"+name;
  if(!ns.empty())for(const auto* candidate:{&prefixed,&name}){
   std::string qualified;
   if(namespacedSection(*candidate,ns,qualified))if(auto* preset=find(lower(qualified)))return preset;
  }
  if(auto* preset=find(prefixed))return preset;
  return find(name);
 }
 std::string resourceKey(const std::string& name,const std::string& ns){
  auto* r=bySection(resources,name,ns);
  if(!r&&publicScope){r=bySection(publicScope->resources,name,ns);}
  return r?lower(r->name):std::string();
 }
 ResourcePool* pool(const std::string& name,const std::string& ns){
  if(auto* own=bySection(pools,name,ns))return own->get();
  if(publicScope)if(auto* shared=bySection(publicScope->pools,name,ns))return shared->get();
  return nullptr;
 }
 ResourceBindings& resourceBindings(const std::string& key){
  if(publicScope&&startsWith(key,"pool")){
   const auto name=key.substr(0,key.find('['));
   if(!pools.count(name)&&publicScope->pools.count(name)){return publicScope->customResources;}
  }
  if(publicScope&&publicScope->resources.count(key)&&!resources.count(key)){return publicScope->customResources;}
  return customResources;
 }
 const ResourceDef* resourceDefinition(const std::string& key)const{
  if(startsWith(key,"pool")){
   const auto name=key.substr(0,key.find('['));
   if(const auto found=pools.find(name);found!=pools.end())return &found->second->definition;
   if(publicScope){
    if(const auto found=publicScope->pools.find(name);found!=publicScope->pools.end())return &found->second->definition;
   }
  }
  if(const auto def=resources.find(key);def!=resources.end())return &def->second;
  if(publicScope){
   if(const auto def=publicScope->resources.find(key);def!=publicScope->resources.end())return &def->second;
  }
  return nullptr;
 }
 std::optional<float> readPackedBuffer(const std::string& key,uint64_t offset)const{
  if(cpuBuffers){
   const auto at=cpuBuffers->find(key);
   if(at!=cpuBuffers->end())return storedFloat(*at->second,offset);
  }
  if(publicScope&&!resources.count(key))return publicScope->readPackedBuffer(key,offset);
  return {};
 }
 bool matchesDraw(const TextureOverride& t,const DrawInfo* d){
  if(d&&d->live&&!t.vulkanMatch.empty()&&t.vulkanMatch!=d->vulkanMatch)return false;
  if(!t.drawMatch)return true;
  if(!d)return false;
  for(const auto& m:t.match){
   const auto c=d->call.find(m.first);
   if(c==d->call.end()){limitation(t.name,"match_"+m.first+" 需要绘制调用的 "+m.first+"，但适配层未提供");return false;}
   const double value=c->second;
   if(!(value>=0&&value<=UINT32_MAX&&m.second.matches(uint32_t(value))))return false;
  }
  return true;
 }
 std::vector<const TextureOverride*> matches(uint32_t hash,const DrawInfo* d){std::vector<const TextureOverride*> out;auto it=overrides.find(hash);if(it==overrides.end())return out;
  for(auto& t:it->second){if(matchesDraw(t,d)){out.push_back(&t);}}
  return out;}
 std::vector<const TextureOverride*> boundMatches(const Ref& ref,const DrawInfo* d,const std::string& slot){
  const bool managed=ref.kind==Ref::Buffer&&ref.buffer&&ref.bufferLease;
  auto out=ref.kind==Ref::Game&&ref.hashKnown?matches(ref.hash,d):std::vector<const TextureOverride*>{};
  const auto ordered=[](const auto* a,const auto* b){return std::tie(a->priority,a->name)<std::tie(b->priority,b->name);};
  if(ref.kind==Ref::Game&&ref.hashKnown&&publicScope&&!publicOverrides.empty()){
   const auto local=out.size();
   for(auto* rule:publicScope->matches(ref.hash,d)){if(publicOverrides.count(rule->name)){out.push_back(rule);}}
   if(out.size()!=local){std::sort(out.begin(),out.end(),ordered);}
  }
  if(!d)return out;
  const auto prior=d->bindings.find(slot);
  if(managed){
   const auto& b=ref.buffer;
   if(!b.size||b.size>UINT32_MAX)return out;
   const uint32_t stride=b.misc==0x40?b.stride:0;
   const DescriptionValues values{0,0,0,0,0,0,b.size,stride};
   const auto append=[&](const auto& index,uint32_t key){
    if(auto it=index.find(key);it!=index.end())for(const auto& rule:it->second){
     if(rule.description.matches(values,0,0,b.misc)&&matchesDraw(rule,d))out.push_back(&rule);
    }
   };
   append(bufferOverrides,uint32_t(b.size));
   if(stride)append(strideOverrides,stride);
   std::sort(out.begin(),out.end(),ordered);
   return out;
  }
  const bool temporary=ref.kind==Ref::Attachment&&ref.attachmentLease&&ref.liveOwner()&&d->describeAttachment;
  if(!temporary&&(prior==d->bindings.end()||prior->second!=ref))return out;
  const auto aliases=d->vulkanSlotMatches.find(slot);
  if(!temporary&&aliases!=d->vulkanSlotMatches.end())for(const auto& alias:aliases->second){
   const auto append=[&](const auto& source){
    if(auto rules=source.find(alias.first);rules!=source.end())for(const auto& rule:rules->second){
     // The Vulkan adapter already verified the selector and draw range for this slot.
     if(rule.name==alias.second&&std::find(out.begin(),out.end(),&rule)==out.end()){out.push_back(&rule);}
    }
   };
   append(overrides);
   if(publicScope&&publicOverrides.count(alias.second)){append(publicScope->overrides);}
  }
  if(aliases!=d->vulkanSlotMatches.end()){std::sort(out.begin(),out.end(),ordered);}
  // At draw time XXMI runs hash matches first, followed by description matches.
  if(ref.kind==Ref::Game||temporary){
   const auto first=out.size();
   const auto appendDescription=[&](const auto& source,uint32_t anchor,const DescriptionValues& desc,
                                    unsigned dimensions,uint32_t format,uint32_t flags,uint32_t known){
    if(auto rows=source.find(anchor);rows!=source.end())for(const auto& rule:rows->second){
     const auto& match=rule.description;
     if((match.dimensions==dimensions||(match.dimensions==4&&dimensions))&&(!match.format||match.format==format)&&
        match.matches(desc,flags,known)&&matchesDraw(rule,d)){out.push_back(&rule);}
    }
   };
   const auto desc=d->sampledShapes.find(slot);
   const auto dynamic=temporary?d->describeAttachment(ref.attachment):std::nullopt;
   if(temporary&&!dynamic)return out;
   if(dynamic||desc!=d->sampledShapes.end()){
    const auto& shape=dynamic?*dynamic:desc->second;
    const DescriptionValues values{shape.width,shape.dimensions>=2?shape.height:0,shape.dimensions==3?shape.depth:0,
                                   shape.dimensions<3?shape.layers:0,shape.mips,shape.dimensions==2?shape.samples:0,0,0};
    appendDescription(sampledOverrides,shape.width,values,shape.dimensions,shape.format,shape.bindFlags,shape.knownBindFlags);
    if(!heightOverrides.empty())appendDescription(heightOverrides,shape.height,values,shape.dimensions,shape.format,shape.bindFlags,shape.knownBindFlags);
    appendDescription(formatOverrides,shape.format,values,shape.dimensions,shape.format,shape.bindFlags,shape.knownBindFlags);
   }else if(const auto buffer=d->bufferShapes.find(slot);buffer!=d->bufferShapes.end()){
    const auto& shape=buffer->second;
    if(shape.bytes<=UINT32_MAX){
     const DescriptionValues values{0,0,0,0,0,0,shape.bytes,shape.stride};
     appendDescription(bufferOverrides,uint32_t(shape.bytes),values,0,0,shape.bindFlags,shape.knownBindFlags);
     if(!bufferBindOverrides.empty())appendDescription(bufferBindOverrides,shape.bindFlags,values,0,0,shape.bindFlags,shape.knownBindFlags);
     if(shape.stride)appendDescription(strideOverrides,shape.stride,values,0,0,shape.bindFlags,shape.knownBindFlags);
    }
   }
   if(out.size()>first+1){std::sort(out.begin()+first,out.end(),ordered);}
  }
  return out;
 }

 // ---- loading
 bool referenceOnly=false;
 bool executeShaderLists=false;
 bool hasRuntimeResources=false,hasFrameLimits=false;
 bool hasStoreCommands=false;
 bool hasAutoVertexDraw=false;
 std::array<ListSection*,2> texFxDrawLists{};
 ListSection* texFxDrawCleanup=nullptr;
 Var* texFxOutlineOverride=nullptr;
 std::array<Var*,3> texFxTransparency{};
 std::map<std::string,std::string> copySources;    // resource destination -> sole plain source, empty for other writes
 std::map<std::string,std::string> preparedCopies; // resource destination -> separate immutable GPU asset
 void readSections(const std::vector<IniFile>& files);
 enum class LoadMode { Legacy, ModelGeometry, Vulkan };
 void load(const std::vector<IniFile>& files,LoadMode mode);
 void load(const std::vector<IniFile>& files,bool vulkanShaders=false){
  load(files,vulkanShaders?LoadMode::Vulkan:LoadMode::Legacy);
 }
 ShaderRegexInputs drawInputs(const std::map<std::string,Ref>& bindings,const RunState& state)const{
  auto result=state.draw->shaderRegex?regexInputs(bindings):ShaderRegexInputs{};
  if(!state.draw->offsetRegex)return result;
  auto& offset=result.offset;
  const std::array<std::pair<int,char>,4> slots{{{169,'x'},{169,'y'},{170,'x'},{171,'x'}}};
  for(unsigned i=0;i<slots.size();i++){
   const auto it=params.find(slots[i]);
   if(it==params.end())continue;
   if(!std::isfinite(it->second)){offset.unavailable=3;continue;}
   offset.params[i]=it->second;
  }
  if(offset.params[1]!=0)for(unsigned i=0;i<2;i++){
   const auto found=bindings.find(i?"vs-cb13":"vs-cb12");
   if(found==bindings.end()||found->second.kind==Ref::Null||found->second.kind==Ref::None)continue;
   const auto& ref=found->second;
   for(unsigned k=0;k<3;k++){
    const auto word=state.bufferWord(ref,(12+k)*sizeof(float));
    auto& value=offset.centers[i][k];
    if(word)std::memcpy(&value,&*word,sizeof(value));
    if(!word||!std::isfinite(value)){offset.unavailable|=1u<<i;break;}
   }
  }
  return result;
 }
 ShaderRegexInputs regexInputs(const std::map<std::string,Ref>& bindings)const{
  ShaderRegexInputs result;
  for(size_t i=0;i<result.textures.size();i++){
   const auto slot=bindings.find(i==0?"ps-t69":"ps-t70");
   if(slot!=bindings.end()&&slot->second.kind==Ref::Mod){result.textures[i]=slot->second;}
  }
  if(!result&&!params.count({69,'w'})&&!params.count({70,'x'}))return result;
  for(size_t i=0;i<result.params.size();i++){
   const auto at=params.find({69+int(i/4),"xyzw"[i%4]});
   if(at==params.end())continue;
   if(std::isfinite(at->second)){result.params[i]=at->second;}
   // Missing strengths default to one. Invalid arithmetic must not turn a
   // disabled mask into full-strength emission or enable invalid flags.
   else if(i==1||i==2){result.params[i]=0.f;}
   else if(!i){return {};}
  }
  if(std::fmod(std::fabs(result.params[0]),2.0f)>=1.0f)return {};
  const auto& scope=publicScope&&publicScope->texFxTransparency[0]?*publicScope:*this;
  const auto value=[&](unsigned index){
   const auto* var=scope.texFxTransparency[index];return var?var->value:0.f;
  };
  result.transparency=value(0)>0.f;
  result.backFace=result.transparency&&value(1)+value(2)>0.f;
  return result;
 }
 // [Constants]: globals back to their initial values, the pre list, persisted values (upstream runs d3dx_user.ini's
 // [Constants] lines inside the pre list, last), then the post list. On load and on every reload.
 void start(const std::map<std::string,float>& persisted={});
 // One presented frame. Draws of the frame come before it (draw()); input queued since the last frame is dispatched
 // after [Present] pre, like DispatchInputEvents in RunFrameActions.
 void frame(double seconds,bool preHandled=false);
 void setFrameTime(double seconds);
 void beginFrame(double seconds);
 bool hasPresentPre()const{
  const auto present=lists.find("present");
  return present!=lists.end()&&!present->second->pre.commands.empty();
 }
 DrawResult planPresentPre(const DrawInfo& context,DrawUndo& undo);
 DrawResult planPublicCpuPresent(const DrawInfo& context,DrawUndo& undo);
 void advanceFrame();
 void finishFrame();
 DrawResult draw(const DrawInfo& d,DrawUndo* undo=nullptr,const PackedDrawPolicy* policy=nullptr);
 struct CallerReplay {size_t count=0;bool skip=false;};
 std::string observe(const std::string& name,const DrawInfo& info,bool post,CallerReplay* replay=nullptr,std::vector<std::pair<std::string,float>>* changes=nullptr);
 void keyDown(const std::string& section){queue(section,Input::Down);}
 enum class KeyInput {Press,Back,Select,HoldDown,HoldUp};
 static bool directCycle(const KeySection& key){
    if(key.type!="cycle"||key.presets.empty())return false;
    const auto& first=key.presets.front();
    const auto sameTargets=[](const auto& a,const auto& b){
     return a.size()==b.size()&&std::equal(a.begin(),a.end(),b.begin(),[](const auto& x,const auto& y){return x.first==y.first;});
    };
    if(first.vars.empty()&&first.params.empty())return false;
    if(std::any_of(key.presets.begin(),key.presets.end(),[&](const auto& preset){
        return (preset.conditional&&!key.singleGuard)||preset.run||!sameTargets(first.vars,preset.vars)||!sameTargets(first.params,preset.params);
       }))return false;
    return true;
 }
 bool appKey(const KeySection& key,KeyInput in,int index=-1,uint64_t seq=0){
  const auto begin=queued.size();
  appRequest(seq);
  switch(in){
   case KeyInput::Back:if(key.backs.empty()||key.type!="cycle")return false;appShortcut(key,true);break;
   case KeyInput::Select:{
    if(key.type!="cycle"||index<0||size_t(index)>=key.presets.size())return false;
    if(!directCycle(key))return false;
    keySelect(key.name,index);break;}
   case KeyInput::HoldDown:if(key.type!="hold")return false;keyDown(key.name);break;
   case KeyInput::HoldUp:if(key.type!="hold")return false;keyUp(key.name);break;
   case KeyInput::Press:if(key.type=="hold")return false;appShortcut(key,false);break;
  }
  if(seq)for(size_t i=begin;i<queued.size();++i){
   if(queued[i].kind!=Input::Up||in==KeyInput::HoldUp)queued[i].seq=seq;
  }
  return true;
 }
 void keyUp(const std::string& section){queue(section,Input::Up);}
 void keyBack(const std::string& section){queue(section,Input::Back);}
 void keySelect(const std::string& section,int index){queue(section,Input::Select,index);}
 bool usesPointerButtons()const{
  return std::any_of(keys.begin(),keys.end(),[](const auto& key){
   return std::any_of(key.forward.chords.begin(),key.forward.chords.end(),[](const auto& chord){return chord.pointer();})||
          std::any_of(key.back.chords.begin(),key.back.chords.end(),[](const auto& chord){return chord.pointer();});
  });
 }
 void physicalInput(const Buttons& buttons,double seconds,bool reset=false){
  if(!reset&&!physicalPending&&buttons==lastPhysical)return;
  lastPhysical=buttons;
  physicalPending=false;
  for(size_t i=0;i<keys.size();++i){
   auto& key=keys[i];
   const auto dispatch=[&](KeySection::Physical& state,Input::Kind press){
    const bool matched=!reset&&std::any_of(state.chords.begin(),state.chords.end(),[&](const auto& chord){return chord.matches(buttons);});
    if(state.matched!=matched){state.matched=matched;state.since=seconds;}
    if(state.pressed==matched)return;
    const int delay=matched?key.delay:key.releaseDelay;
    if(!reset&&seconds-state.since<double(std::max(0,delay))/1000.0){physicalPending=true;return;}
    state.pressed=matched;
    if(matched||press==Input::Down)queued.push_back({i,matched?press:Input::Up});
   };
   dispatch(key.forward,Input::Down);
   if(key.type=="cycle"){dispatch(key.back,Input::Back);}
  }
 }
 // What each key shows now: a cycle's preset matching the variables (smart's resync, without changing anything; -1 none),
 // whether an activate key's assignments are all in effect, whether a toggle / hold is on.
 struct KeyState {std::string name,type;int current=-1;bool active=false,matches=false;int available=-1,choices=0;};
 bool matchesCurrent(const Preset& p){if(p.vars.empty()&&p.params.empty())return false;for(auto& v:p.vars)if(v.second!=currentOrTarget(v.first))return false;for(auto& v:p.params)if(v.second!=currentOrTarget(v.first))return false;return true;}
 // A cycle may reset a notification flag to the same value in every
 // position. Present can immediately change it. Only the UI indicator
 // ignores constant columns, and only when one position remains possible.
 int varyingChoice(const KeySection& key){
  const auto& first=key.presets.front();
  if(first.vars.size()<2||!first.params.empty())return -1;
  std::vector<Var*> varying;
  for(const auto& column:first.vars){
   if(std::any_of(key.presets.begin()+1,key.presets.end(),[&](const Preset& p){return p.vars.at(column.first)!=column.second;}))
    varying.push_back(column.first);
  }
  if(varying.empty()||varying.size()==first.vars.size())return -1;
  int candidate=-1;
  for(size_t i=0;i<key.presets.size();++i){
   if(!std::all_of(varying.begin(),varying.end(),[&](Var* v){return key.presets[i].vars.at(v)==currentOrTarget(v);}))continue;
   if(candidate!=-1)return -1;
   candidate=int(i);
  }
  return candidate;
 }
 std::vector<KeyState> keyStates(){std::vector<KeyState> out;
  for(auto& k:keys){KeyState st;st.name=k.name;st.type=k.type;
   st.available=k.available;
   if(directCycle(k)&&k.presets.size()<=size_t(INT32_MAX-2))st.choices=int(k.presets.size());
   if(k.type=="cycle"){if(k.current>=0&&size_t(k.current)<k.presets.size()&&matchesCurrent(k.presets[size_t(k.current)]))st.current=k.current;
    else for(size_t i=0;i<k.presets.size();i++)if(matchesCurrent(k.presets[i])){st.current=int(i);break;}
    if(st.current<0&&st.choices>1)st.current=varyingChoice(k);}
   else if(!k.presets.empty()){st.active=k.presets[0].active;st.matches=matchesCurrent(k.presets[0]);}
   out.push_back(st);}
  return out;}
 std::map<std::string,float> persistent()const{std::map<std::string,float> m;for(auto& kv:globals)if(kv.second.flags&VarPersist)m[kv.first]=kv.second.value;
  for(const auto& [name,entry]:pools){auto& pool=*entry;if(!pool.persist)continue;
   for(size_t i=0;i<pool.state.size;++i){
    const auto& item=pool.state.elements[i];
    if(item.saveVariable){m.emplace(pool.variableKey(i),item.variableWritten?item.variable:pool.defaultValue);}
   }
  }
  return m;
 }

 // ---- execution (used by the commands)
 void runList(CommandList& l,RunState& s,bool recursive=true){
  if(!l.unavailable.empty()){
   if(s.result){s.result->unsupported=true;s.result->unsupportedCommands.push_back(l.unavailable);}
   else{diag.add(Diagnostic::Notice,l.section,l.unavailable);}
   return;
  }
  if(s.recursion>maxRecursion){
   warning(l.section,"命令列表递归超过上限，可能存在循环引用");
   if(s.undo&&s.result){s.result->unsupported=true;s.result->unsupportedCommands.push_back(l.section+"：命令列表递归超过上限");}
   return;
  }
  if(l.commands.empty())return;
  const bool capture=s.captureTexFxDraw;
  s.captureTexFxDraw|=l.captureTexFxDraw;
  if(recursive)s.recursion++;
  for(size_t i=0;i<l.commands.size()&&!s.aborted;i++){
   const auto* cmd=l.commands[i].get();
   if(s.packedPolicy&&!(s.draw&&s.draw->deformSkin)&&s.packedPolicy->omit.count(cmd)){s.result->baseSkin=true;continue;}
   l.commands[i]->run(s);
  }
  if(recursive)s.recursion--;
  s.captureTexFxDraw=capture;}
 void checkSlot(RunState& s,const std::string& slot,bool together,const std::string& where);
 bool activate(const std::string& name,Preset& p,bool hold);
 void deactivate(Preset& p);
 void releasePublicOverrides();
 void resetFramePresets(){
  for(auto& [name,preset]:framePresets){preset.settings.active=false;preset.triggers={};}
 }
 void schedule(const std::map<Var*,float>& vars,const std::map<std::pair<int,char>,float>& ps,int time,bool cosine){
  for(auto& v:vars){scheduleVariable(v.first,v.second,time,cosine);}
  for(auto& v:ps){Transition t;t.start=params[v.first];t.target=v.second;t.activation=nowSeconds;t.time=time;t.cosine=cosine;paramTransitions[v.first]=t;}}
 static float step(Transition& t,double now){if(t.time==-1)return FLT_MAX;if(t.time==0){t.time=-1;return t.target;}
  float percent=float((now-t.activation)*1000.0/t.time);if(percent>=1.0f){t.time=-1;return t.target;}
  if(t.cosine)percent=float((1.0-std::cos(percent*3.14159265358979323846))/2.0);
  return t.target*percent+t.start*(1.0f-percent);}
 void stepVariables(double seconds){
  for(auto it=varTransitions.begin();it!=varTransitions.end();){
   if(seconds<it->second.activation){++it;continue;}
   float v=step(it->second,seconds);
   if(it->first->value!=v){note(Event::Assign,"transition",it->first->name,it->first->value,v);it->first->value=v;dirty(it->first);}
   if(it->second.time==-1)it=varTransitions.erase(it);else ++it;}
 }
 void updateTransitions(){
  for(auto it=paramTransitions.begin();it!=paramTransitions.end();){params[it->first]=step(it->second,nowSeconds);if(it->second.time==-1)it=paramTransitions.erase(it);else ++it;}
  stepVariables(nowSeconds);
  if(publicScope){publicScope->stepVariables(std::max(nowSeconds,publicScope->nowSeconds));}
  auto pending=pendingPost;pendingPost.clear();for(auto* l:pending){RunState s(*this);s.post=true;s.bindings=&contextBindings;runList(*l,s);}}
 float currentOrTarget(Var* v){auto& changes=variableScope(v).varTransitions;auto it=changes.find(v);return it!=changes.end()&&it->second.time!=-1?it->second.target:v->value;}
 float currentOrTarget(const std::pair<int,char>& p){auto it=paramTransitions.find(p);return it!=paramTransitions.end()&&it->second.time!=-1?it->second.target:params[p];}

private:
 Engine& variableScope(Var* var){return publicScope&&publicScope->privateGlobal(var->name,"")==var?*publicScope:*this;}
 void scheduleVariable(Var* var,float target,int time,bool cosine){
  auto& scope=variableScope(var);
  scope.varTransitions[var]={var->value,target,std::max(nowSeconds,scope.nowSeconds),time,cosine};
 }
 void restoreVariable(Preset& preset,Var* var){
  auto& saves=variableScope(var).globalSaves;
  const auto found=saves.find(var);
  if(found!=saves.end()&&--found->second.refcount==0){
   preset.saved[var]=found->second.save;saves.erase(found);
  }
 }
 struct Scope {std::deque<std::map<std::string,Var*>> levels;};
 // One App step represents the first advertised shortcut. Dispatch all sections sharing
 // that exact chord in engine order, without changing held hardware keys or other MODs.
 // Numeric selection and explicit Hold events stay local to their named section.
 void appShortcut(const KeySection& key,bool reverse){
  const auto& bindings=reverse?key.back.chords:key.forward.chords;
  if(bindings.empty()){
   if(reverse)keyBack(key.name);
   else{keyDown(key.name);keyUp(key.name);}
   return;
  }
  const auto& chord=bindings.front();
  const auto bound=[&](const KeySection::Physical& state){
   return std::any_of(state.chords.begin(),state.chords.end(),[&](const auto& candidate){
    return candidate.down==chord.down&&candidate.up==chord.up;
   });
  };
  const auto start=queued.size();
  for(size_t i=0;i<keys.size();++i){
   const auto& other=keys[i];
   if(other.library!=key.library)continue;
   if(!other.forward.pressed&&other.type!="hold"&&bound(other.forward))queued.push_back({i,Input::Down});
   if(other.type=="cycle"&&!other.back.pressed&&bound(other.back))queued.push_back({i,Input::Back});
  }
  const auto end=queued.size();
  for(size_t i=start;i<end;++i)if(queued[i].kind==Input::Down)queued.push_back({queued[i].key,Input::Up});
 }
 // section: the namespaced name, or the name as the MOD writes it when only one file has a key of that name.
 void queue(const std::string& section,Input::Kind k,int index=-1){std::vector<size_t> hits;
  for(size_t i=0;i<keys.size();i++){std::string full;if(lower(keys[i].name)==lower(section)){hits={i};break;}
   if(!keys[i].ns.empty()&&namespacedSection(section,keys[i].ns,full)&&lower(full)==lower(keys[i].name))hits.push_back(i);}
  if(hits.size()!=1)throw std::invalid_argument(std::string(hits.empty()?"找不到按键段 ":"存在多个同名按键段 ")+section);
  queued.push_back({hits[0],k,index});}
 Resolver resolver(const std::string& ns,Scope* scope){return [this,ns,scope](const std::string& name)->Var*{std::string low=lower(name);
  if(scope)for(auto& level:scope->levels){auto it=level.find(low);if(it!=level.end())return it->second;}
  return global(low,ns);};}
 Expression expression(const std::string& text,const std::string& ns,Scope* scope,bool inList){
  return parseExpression(lower(text),resolver(ns,scope),inList,[&](const auto& name){
   hasRuntimeResources=true;
   if(startsWith(name,"pool")){
    const auto* found=pool(name,ns);
    return found?found->definition.name:std::string{};
   }
   return slotName(name)?name:resourceKey(name,ns);
  });
 }
 void parseConstantsGlobals(std::vector<Line>& rest);
 void parseList(ListSection& ls,const std::vector<Line>& lines,const std::set<std::string>& whitelist);
 bool parseLine(ListSection& ls,Scope& scope,const Line& line,const std::string& key,const std::string& val,const std::string& raw,CommandList* explicitList,CommandList& target);
 void parseKey(const Section& s);
 void parsePresetSettings(Preset& p,const Section& s,const std::string& condition,const std::string& run);
 void parsePreset(const Section& s,FramePreset& preset);
 void parsePool(const Section& s);
 void parseTextureOverride(const Section& s,ListSection& ls);
 float staticValue(const std::string& text,const std::string& ns,const std::string& where,bool& ok);
};

inline void DrawUndo::begin(Engine& owner){
 if(engine==&owner)return;
 engine=&owner;persistDirty=owner.persistDirty;
 publicPersistDirty=owner.publicScope&&owner.publicScope->persistDirty;
}
inline void DrawUndo::remember(ResourceBindings& refs,const std::string& key){
 const auto old=refs.find(key);
 resources.try_emplace({&refs,key},old==refs.end()?std::nullopt:std::optional<Ref>(old->second));
}
inline DrawUndo::~DrawUndo(){
 if(!engine)return;
 for(const auto& [limit,prior]:limits)*limit=prior;
 for(auto& [preset,triggers]:presets){preset->triggers=std::move(triggers);}
 for(auto& [pool,description]:poolDefinitions){*pool=std::move(description);}
 for(auto& [pool,state]:pools){pool->state=std::move(state);}
 for(const auto& [var,value]:vars){var->value=value;}
 for(const auto& [key,value]:params){
  if(value){engine->params.find(key)->second=*value;}else{engine->params.erase(key);}
 }
 for(auto& [entry,value]:resources){
  auto& [refs,key]=entry;
  if(value){refs->insert_or_assign(key,std::move(*value));}else{refs->erase(key);}
 }
 engine->persistDirty=persistDirty;
 if(engine->publicScope){engine->publicScope->persistDirty=publicPersistDirty;}
}

// ------------------------------------------------------------------ commands
inline void add(CommandPtr c,CommandList* explicitList,CommandList* sensible,CommandList& pre,CommandList& post){
 if(explicitList)explicitList->commands.push_back(c);else if(sensible)sensible->commands.push_back(c);else{pre.commands.push_back(c);post.commands.push_back(c);}}

struct Assign:Command {Kind kind()const override{return Kind::Assign;}Var* var=nullptr;int index=0;char comp='x';bool param=false;Expression value;std::string where;
 void run(RunState& s)override{
  s.optionalFilter=s.packedPolicy&&s.packedPolicy->optionalFilters.count(this);
  float v=value(s);
  if(s.optionalFilter&&s.draw&&s.draw->reflectedMaterials&&s.result&&v==0){
   const auto use=s.packedPolicy->materialSelectors.find(this);
   if(use!=s.packedPolicy->materialSelectors.end()&&(s.draw->reflectedMaterials&(1u<<use->second.first))){
    v=use->second.second;
    s.result->reflectedMaterial=true;
   }
  }
  s.optionalFilter=false;
  if(param){auto k=std::make_pair(index,comp);
  const auto old=s.e.params.find(k);
  if(s.undo){s.undo->params.try_emplace(k,old==s.e.params.end()?std::nullopt:std::optional<float>(old->second));}
  float b=s.e.params[k];s.e.params[k]=v;s.e.note(Event::Assign,where,std::string(1,comp)+std::to_string(index),b,v);return;}
  if(s.undo){s.undo->vars.try_emplace(var,var->value);}
  float b=var->value;var->value=v;s.e.note(Event::Assign,where,var->name,b,v);if(v!=b){s.e.dirty(var);}}};
struct ElsePlaceholder:Command {Kind kind()const override{return Kind::Else;}void run(RunState&)override{}};
inline void resourceUnsupported(RunState&,const std::string&,const char*);
struct If:Command {Kind kind()const override{return Kind::If;}Expression cond;CommandList truePre,truePost,falsePre,falsePost;bool preDone=false,postDone=false,elseIf=false,nested=false;std::string where;
 void run(RunState& s)override{bool yes=cond(s)!=0;if(s.e.trace)s.e.note(Event::Branch,where,line+(yes?" : true":" : false"),0,yes);
  CommandList& l=yes?(s.post?truePost:truePre):(s.post?falsePost:falsePre);
  if(s.packedPolicy&&!s.packedPolicy->probeTargets.empty()){
   const auto probe=s.packedPolicy->probeTargets.find(&l);
   if(probe!=s.packedPolicy->probeTargets.end()){
    const auto& name=probe->second;
    const auto* def=s.e.resourceDefinition(name);
    if(!s.draw||!s.draw->deformSkin||!s.draw->presentTarget||!def||s.localTarget){
     s.result->omittedComposites.push_back(name+"：Geometry Shader 探针缺少可用的蒙皮输入或独立附件");return;
    }
    auto image=s.draw->presentTarget(s.e.runtimeResourceScope(),*def);
    if(image.error||image.ref.kind!=Ref::Attachment||!image.ref.attachmentLease){
     resourceUnsupported(s,name,image.error?image.error:"探针附件未就绪");return;
    }
    // Keep scratch GS/CS slots (including explicit post unbinds) local.
    // Named resources and the simulation's global flags still escape.
    auto local=*s.bindings;auto* outer=s.bindings;s.bindings=&local;
    s.localTarget=&name;s.localImage=&image.ref;s.probe=true;
    s.e.runList(l,s,false);
    s.localTarget=nullptr;s.localImage=nullptr;s.probe=false;s.bindings=outer;
    return;
   }
  }
  s.e.runList(l,s,false);}};
inline bool planIndependentComposite(RunState& s,ListSection& list);
struct RunList:Command {Kind kind()const override{return Kind::Run;}ListSection* target=nullptr;bool together=false;std::string where;
 void run(RunState& s)override{if(s.e.trace)s.e.note(Event::Run,where,target->name+(together?" (pre+post)":s.post?" (post)":" (pre)"));
  auto* list=target;
  if(s.draw&&s.draw->nativeLists){
   const auto at=s.draw->nativeLists->find(target);
   if(at!=s.draw->nativeLists->end())list=at->second;
  }
  if(s.draw&&s.draw->materialLists&&s.shaderStack.empty()&&list==target){
   const auto at=s.draw->materialLists->find(target);
   if(at!=s.draw->materialLists->end())list=at->second;
  }
  if(s.draw&&s.draw->isolateComposites&&!together&&planIndependentComposite(s,*list))return;
  if(together){bool saved=s.post;s.post=false;s.e.runList(list->pre,s);s.post=true;s.e.runList(list->post,s);s.post=saved;}
  else s.e.runList(s.post?list->post:list->pre,s);}};
inline void resourceUnsupported(RunState& s,const std::string& line,const char* why){
 const auto reason=line+"："+why;
 if(s.result){s.result->unsupported=true;s.result->unsupportedCommands.push_back(reason);}
 else{s.e.diag.add(Diagnostic::Notice,line,reason);}
}
inline bool resourceVisible(RunState& s,const Ref& ref,const std::string& line){
 if(!ref.liveOwner()){
  resourceUnsupported(s,line,"动态资源所属 MOD 已停用或更新");
  return false;
 }
 if(ref.kind==Ref::Attachment&&(!s.draw||!s.draw->describeAttachment||!s.draw->describeAttachment(ref.attachment)||
    (ref.attachmentLease&&s.draw->validAttachment&&!s.draw->validAttachment(ref)))){
  resourceUnsupported(s,line,"无法确认 Vulkan 附件引用仍有效");
  return false;
 }
 if(ref.buffer&&s.draw&&s.draw->validBuffer&&!s.draw->validBuffer(ref)){
  resourceUnsupported(s,line,"Vulkan Buffer 引用的身份或范围已失效");
  return false;
 }
 if(!ref.owner||ref.owner==s.e.resourceOwner)return true;
 if(ref.managed()&&s.draw&&((ref.kind==Ref::Buffer&&s.draw->validBuffer)||
    (ref.kind==Ref::Attachment&&s.draw->describeAttachment)))return true;
 if(ref.kind==Ref::Mod&&s.draw&&s.draw->foreignBuffer&&s.draw->foreignBuffer(ref))return true;
 resourceUnsupported(s,line,"公共资源引用来自另一个 MOD 或旧转换版本，当前 Vulkan 无法跨包绑定");
 return false;
}
// Packed-model clients declare which references a public material application consumes.
struct MaterialCall:Command {
 std::map<std::string,std::string> fields;
 bool clearFlags=false;
 void run(RunState& s)override{
  if(!s.draw||!s.bindings)return;
  s.material.clear();
  for(const auto& [name,source]:fields){
   const auto& refs=startsWith(source,"resource")?s.e.resourceBindings(source):*s.bindings;
   const auto at=refs.find(source);
   if(at!=refs.end()&&!resourceVisible(s,at->second,line))return;
   if(at!=refs.end()&&at->second.kind==Ref::Attachment){
    resourceUnsupported(s,line,"当前材质通道不能采样活动 Vulkan 附件");
    return;
   }
   s.material[name]=at!=refs.end()&&at->second.kind==Ref::Mod?at->second:Ref{Ref::Null,0,{}};
  }
  // Reuse the public assignments so a failed GPU plan also rolls back the
  // flags. The PC-only x70 shader filter is not a material flag.
  if(clearFlags)for(const auto& reset:s.e.materialResets)reset->run(s);
  // ORFix Clear also clears the GIMI named inputs, for all three entry paths.
  for(const auto& source:s.e.materialResources){
   auto& refs=s.e.resourceBindings(source);
   auto at=refs.find(source);
   if(at==refs.end())continue;
   if(s.undo){s.undo->remember(refs,source);}
   at->second=Ref{Ref::Null,0,{}};
  }
 }
};
struct Skip:Command {Kind kind()const override{return Kind::Skip;}std::string where;void run(RunState& s)override{s.e.note(Event::Skip,where,"handling = skip");if(s.result)s.result->skip=true;}};
struct Abort:Command {std::string where;void run(RunState& s)override{s.e.note(Event::Abort,where,"handling = abort");s.aborted=true;}};
struct CheckOverride:Command {Kind kind()const override{return Kind::Check;}std::string slot,where;bool together=false;void run(RunState& s)override{s.e.checkSlot(s,slot,together,where);}};
inline bool customShaderSection(const std::string& name){
 return istarts(name,"CustomShader")||istarts(name,"BuiltInCustomShader");
}
inline bool customShaderSetting(const std::string& key){
 static const std::set<std::string> settings{
  "vs","hs","ds","gs","ps","cs","flags","max_executions_per_frame",
  "blend","alpha","mask","alpha_to_coverage","sample_mask","blend_state_merge",
  "depth_enable","depth_write_mask","depth_func","stencil_enable","stencil_read_mask","stencil_write_mask",
  "stencil_front","stencil_back","stencil_ref","depth_stencil_state_merge",
  "fill","cull","front","depth_bias","depth_bias_clamp","slope_scaled_depth_bias",
  "depth_clip_enable","scissor_enable","multisample_enable","antialiased_line_enable","rasterizer_state_merge","topology","sampler"
 };
 return settings.count(key)||startsWith(key,"blend[")||startsWith(key,"alpha[")||
        startsWith(key,"mask[")||startsWith(key,"blend_factor[");
}
struct CustomShaderRun:Command {
 Kind kind()const override{return Kind::CustomShader;}
 std::string name,where;
 ListSection* target=nullptr;
 void run(RunState& s)override;
};
struct Unported:Command {
 Kind kind()const override{return Kind::Unported;}
 std::string where,what;
 bool missingLocalVertexRef=false;
 void run(RunState& s)override{
  s.e.note(Event::Unported,where,what);
  // XXMI rejects an undeclared resource at parse time. In a related skin pass
  // the final VB identities must still match the packed draw before any replay.
  if(missingLocalVertexRef&&s.draw&&s.draw->packedSkinInputs)return;
  if(s.result){s.result->unsupported=true;s.result->unsupportedCommands.push_back(where+" "+what);}
 }
};
struct TriggerPreset:Command {
 Kind kind()const override{return Kind::Preset;}
 FramePreset* preset=nullptr;
 bool exclude=false;
 void run(RunState& s)override{
  auto& state=preset->triggers;
  if(exclude?state.excluded:(state.triggered||state.unique.count(this)))return;
  if(s.undo){s.undo->presets.try_emplace(preset,state);}
  if(exclude){state.excluded=true;}
  else if(!preset->required){state.triggered=true;}
  else{state.unique.insert(this);state.triggered=state.unique.size()>=preset->required;}
 }
};
inline std::optional<unsigned> outputIndex(const std::string& slot){
 if(slot=="od"||slot=="oD")return 8;
 if(!outputSlot(slot))return {};
 const auto index=std::strtoul(slot.c_str()+1,nullptr,10);
 return index<8?std::optional<unsigned>(unsigned(index)):std::nullopt;
}
inline void bindOutput(RunState& s,unsigned slot,const Ref& ref,const std::string& where){
 if(!s.draw||!s.result||!s.draw->attachmentAt){resourceUnsupported(s,where,"需要可跟踪的 Vulkan 附件绑定");return;}
 if(s.result->outputs.size()>=128){resourceUnsupported(s,where,"单次绘制的附件换绑次数超出上限");return;}
 s.result->outputs.push_back({slot,ref,s.afterCaller,s.result->draws.size(),s.result->nextAttachmentOrder(),where});
 s.outputs.insert_or_assign(slot,ref);
}
// The limit belongs to the target, including a library shared by several callers.
// Like variables it must roll back when the Vulkan plan cannot be recorded.
inline bool updateFrameLimit(RunState& s,FrameLimit& limit,const std::string& where,bool reset=false){
 if(limit.invalid){resourceUnsupported(s,where,"每帧执行上限需要非负整数");return false;}
 if(!limit.maximum)return true;
 const uint64_t frame=s.e.publicScope?s.e.publicScope->frameNumber:s.e.frameNumber;
 if(!reset&&limit.frame==frame&&limit.used>=limit.maximum)return false;
 if(s.undo)s.undo->limits.try_emplace(&limit,limit);
 if(reset||limit.frame!=frame){limit.frame=frame;limit.used=0;}
 if(!reset)++limit.used;
 return true;
}
struct ResetLimit:Command {
 FrameLimit* target=nullptr;
 std::string where;
 void run(RunState& s)override{
  if(target)updateFrameLimit(s,*target,where,true);
  else resourceUnsupported(s,where+" "+line,"reset_per_frame_limits 找不到目标");
 }
};
inline void CustomShaderRun::run(RunState& s){
 if(!s.result||!target){
  s.e.note(Event::Unported,where,"run = "+name);
  if(s.result){s.result->customShaders.push_back(name);}
  return;
 }
 if(!updateFrameLimit(s,target->limit,where))return;
 if(s.shaderStack.size()>=32){
  resourceUnsupported(s,where,"CustomShader 嵌套超过上限");return;
 }
 const auto id=lower(target->name);
 s.result->shaderCalls.push_back(id);
 s.shaderStack.push_back(id);
 s.e.note(Event::Run,where,target->name);
 auto savedOutputs=s.outputs;
 const auto savedViewport=s.viewport;
 const bool savedPost=s.post;
 s.post=false;s.e.runList(target->pre,s);
 s.post=true;s.e.runList(target->post,s);
 s.post=savedPost;s.shaderStack.pop_back();
 // RunCustomShaderCommand restores its saved output-merger bindings after both lists.
 for(const auto& [slot,current]:s.outputs){
  const auto prior=savedOutputs.find(slot);
  const auto saved=prior!=savedOutputs.end()?prior->second:s.draw->attachmentAt(slot==8?"od":"o"+std::to_string(slot));
  if(saved==current)continue;
  if(saved.kind!=Ref::Null&&saved.kind!=Ref::Attachment){
   resourceUnsupported(s,where,"无法恢复 CustomShader 调用前的 Vulkan 附件");continue;
  }
  bindOutput(s,slot,saved,where);
 }
 s.outputs=std::move(savedOutputs);s.viewport=savedViewport;
}
struct UnbindOutputs:Command {
 Kind kind()const override{return Kind::Unbind;}
 std::string where;
 void run(RunState& s)override{
  if(!s.draw||!s.result||!s.draw->attachmentAt){resourceUnsupported(s,where,"需要可跟踪的 Vulkan 附件绑定");return;}
  for(unsigned slot=0;slot<=8;++slot){bindOutput(s,slot,Ref{Ref::Null,0,{}},where);}
 }
};
struct PointerRegion:Command {
 std::array<Expression,4> bounds;
 void run(RunState& s)override{
  if(!s.result||!s.draw||!s.draw->presentGraphics)return;
  std::array<float,4> rectangle;
  for(size_t i=0;i<rectangle.size();++i){rectangle[i]=bounds[i](s);}
  if(s.result->pointerRegions.size()<128&&std::all_of(rectangle.begin(),rectangle.end(),[](float value){return std::isfinite(value);})&&
     rectangle[2]>0&&rectangle[3]>0){s.result->pointerRegions.push_back(rectangle);}
 }
};
inline void resetPoolElement(RunState& s,ResourcePool& pool,size_t index,bool resource,bool variable){
 auto& item=pool.state.elements[index];
 if(resource){
  const auto key=pool.key(index);
  auto& refs=s.e.resourceBindings(key);
  if(s.undo){s.undo->remember(refs,key);}
  refs.erase(key);++item.generation;
 }
 if(variable&&item.variableWritten){
  item.variableWritten=false;
  if(pool.persist){auto& scope=s.e.pools.count(pool.definition.name)?s.e:*s.e.publicScope;scope.persistDirty=true;}
 }
}
inline std::optional<size_t> poolSlot(RunState& s,ResourcePool& pool,float value,bool write,bool physical=false){
 auto& state=pool.state;
 const auto remember=[&]{if(s.undo){s.undo->pools.try_emplace(&pool,state);}};
 if(pool.expiration!=UINT64_MAX&&state.lastExpiration!=s.e.frameNumber){
  remember();state.lastExpiration=s.e.frameNumber;
  for(size_t i=0;i<state.size;++i){
   auto& item=state.elements[i];
   if(item.used==UINT64_MAX||s.e.frameNumber<item.used||s.e.frameNumber-item.used<=pool.expiration)continue;
   item.used=UINT64_MAX;
   if(item.key){state.slots.erase(*item.key);item.key.reset();}
   if(pool.resetOnExpiration){resetPoolElement(s,pool,i,true,true);}
  }
 }
 size_t index=0;
 if(!physical&&(pool.mode==ResourcePool::Fifo||pool.mode==ResourcePool::Spatial)){
  const auto key=bitsOf(value);
  const auto found=state.slots.find(key);
  if(found!=state.slots.end()){index=found->second;}
  else{
   std::optional<size_t> nearby,empty;
   if(pool.mode==ResourcePool::Spatial){
    const auto axis=[](uint32_t a,uint32_t b,uint32_t length){
     const auto d=a>b?a-b:b-a;
     return std::min(d,length-d);
    };
    const auto radius=std::ceil(double(pool.radius)*std::max(0.f,s.e.frameTime)*120.0);
    uint32_t distance=UINT32_MAX;
    for(size_t i=0;i<state.size;++i){
     const auto old=state.elements[i].key;
     if(!old){if(!empty){empty=i;}continue;}
     const auto d=std::max({axis(*old>>20,key>>20,4096),axis((*old>>12)&255,(key>>12)&255,256),axis(*old&4095,key&4095,4096)});
     if(d<distance&&double(d)<=radius){distance=d;nearby=i;}
    }
   }
   if(!nearby&&!write&&!pool.allocateOnRead)return {};
   remember();
   if(nearby||empty){index=nearby?*nearby:*empty;}
   else{index=state.next;state.next=(index+1)%state.size;}
   auto& item=state.elements[index];
   if(item.key){state.slots.erase(*item.key);}
   item.key=key;state.slots.emplace(key,index);
  }
 }else{
  if(!std::isfinite(value))return {};
  const auto size=double(state.size);
  const auto remainder=std::fmod(std::trunc(double(value)),size);
  index=size_t(remainder<0?remainder+size:remainder);
 }
 auto& item=state.elements[index];
 if(pool.expiration!=UINT64_MAX&&(write||pool.refreshOnRead)&&item.used!=s.e.frameNumber){
  remember();item.used=s.e.frameNumber;
 }
 return index;
}
inline void poolVariable(RunState& s,ResourcePool& pool,size_t index,float value){
 if(s.undo){s.undo->pools.try_emplace(&pool,pool.state);}
 auto& item=pool.state.elements[index];
 if(pool.resetOnTypeChange&&!item.variableWritten){
  const auto key=pool.key(index);
  auto& refs=s.e.resourceBindings(key);
  if(s.undo){s.undo->remember(refs,key);}
  if(refs.erase(key)){++item.generation;}
 }
 item.variable=value;item.variableWritten=true;
 if(pool.persist){
  item.saveVariable=true;
  auto& scope=s.e.pools.count(pool.definition.name)?s.e:*s.e.publicScope;
  scope.persistDirty=true;
 }
}
struct PoolWrite:Command {
 ResourcePool* pool=nullptr;
 std::shared_ptr<Node> index;
 Expression expression;
 bool all=false,reset=false;
 void run(RunState& s)override{
  auto& owner=!all&&pool->mode==ResourcePool::Static?*pool:pool->root();
  if(all){
   if(s.undo){s.undo->pools.try_emplace(&owner,owner.state);}
   const auto value=reset?owner.defaultValue:expression(s);
   for(size_t i=0;i<owner.state.size;++i){
    if(reset){resetPoolElement(s,owner,i,false,true);}
    else if(const auto slot=poolSlot(s,owner,float(i),true,true)){poolVariable(s,owner,*slot,value);}
   }
  }else{
   const auto value=expression(s);
   if(const auto slot=poolSlot(s,owner,evaluate(*index,s),true)){poolVariable(s,owner,*slot,value);}
  }
 }
};
struct PoolCopy:Command {
 enum Mode {Alias,Description,Unlink,Clear} mode=Alias;
 ResourcePool *source=nullptr,*destination=nullptr;
 void run(RunState& s)override{
  auto& dst=mode==Clear?destination->root():*destination;
  if(s.undo){s.undo->pools.try_emplace(&dst,dst.state);}
  if(mode==Clear){
   for(size_t i=0;i<dst.state.size;++i){resetPoolElement(s,dst,i,true,false);}
   return;
  }
  if(mode==Alias){
   auto& root=source->root();
   if(&dst!=&root){dst.state.source=root.weak_from_this();}
   else if(destination!=source){s.e.diag.add(Diagnostic::Notice,line,"忽略循环 Pool 引用");}
   return;
  }
  const bool linked=!dst.state.source.expired();
  dst.state.source.reset();
  if(mode==Unlink&&linked)return;
  if(mode==Description&&source!=destination){
   if(s.undo){s.undo->poolDefinitions.try_emplace(&dst,dst);}
   dst.mode=source->mode;dst.radius=source->radius;
   dst.expiration=source->expiration;dst.resetOnExpiration=source->resetOnExpiration;
   dst.defaultValue=source->defaultValue;dst.persist=source->persist;
   dst.definition.values=source->definition.values;
   dst.definition.buffer=source->definition.buffer;
   dst.definition.attachmentFormat=source->definition.attachmentFormat;
   dst.state.size=source->state.size;
   if(dst.state.elements.size()<dst.state.size){dst.state.elements.resize(dst.state.size);}
  }
  dst.state.slots.clear();dst.state.next=0;dst.state.lastExpiration=UINT64_MAX;
  for(auto& item:dst.state.elements){item.key.reset();item.used=0;}
 }
};
inline Ref resolveResource(RunState& s,const std::string& source){
 if(s.localTarget&&source==*s.localTarget)return *s.localImage;
 if(source=="null")return Ref{Ref::Null,0,{}};
 if(slotName(source)||source=="this"){
  const auto& slot=source=="this"?s.thisSlot:source;
  if(backBufferSlot(slot)){
   return slot!="fakeswapchain"&&s.draw&&s.draw->backBufferAt?s.draw->backBufferAt():Ref{};
  }
  if(const auto index=outputIndex(slot)){
   if(const auto saved=s.outputs.find(*index);saved!=s.outputs.end())return saved->second;
  }
  const auto it=s.bindings->find(slot);
  if(it!=s.bindings->end())return it->second;
  if(s.draw&&s.draw->attachmentAt&&outputSlot(slot))return s.draw->attachmentAt(slot);
  if(s.draw&&s.draw->bufferAt){
   auto ref=s.draw->bufferAt(slot);
   if(ref.kind!=Ref::None)return ref;
  }
  if(s.draw&&s.draw->sampledAt)return s.draw->sampledAt(slot);
  return {};
 }
 auto& refs=s.e.resourceBindings(source);
 const auto bound=refs.find(source);
 if(bound!=refs.end()){
  if(!bound->second.liveOwner()){
   resourceUnsupported(s,source,"动态资源所属 MOD 已停用或更新");
   bound->second=Ref{Ref::Null,0,{}};
  }
  return bound->second;
 }
 if(s.e.preparedCopies.count(source)||s.e.materialResources.count(source))return Ref{Ref::Null,0,{}};
 const auto* definition=s.e.resourceDefinition(source);
 if(definition&&(!definition->attachmentFormat.empty()||(&refs!=&s.e.customResources&&definition->values.empty()))){
  return Ref{Ref::Null,0,{}};
 }
 if(definition&&definition->buffer&&s.draw&&s.draw->declaredBuffer){
  const auto& buffer=*definition->buffer;
  if(buffer.error){resourceUnsupported(s,source,buffer.error);return {};}
  auto& scope=&refs==&s.e.customResources?s.e:*s.e.publicScope;
  auto allocation=s.draw->declaredBuffer(scope.runtimeResourceScope(),source,buffer);
  if(allocation.error){resourceUnsupported(s,source,allocation.error);return {};}
  if(s.undo){s.undo->remember(refs,source);}
  scope.ownAllocation(allocation.ref);
  return refs.emplace(source,std::move(allocation.ref)).first->second;
 }
 return startsWith(source,"pool")?Ref{Ref::Null,0,{}}:Ref::mod(source);
}
inline bool emptyResource(const Engine& engine,const Ref& ref){
 if(ref.kind==Ref::Null)return true;
 const auto* definition=ref.kind==Ref::Mod&&(!ref.owner||ref.owner==engine.resourceOwner)?
                        engine.resourceDefinition(ref.resource):nullptr;
 return definition&&definition->values.empty();
}
inline std::optional<uint32_t> RunState::bufferWord(const Ref& ref,uint64_t offset)const{
 const auto contents=bufferContents(ref);
 if(const auto* bits=std::get_if<uint32_t>(&contents))return *bits;
 const auto* source=std::get_if<Ref>(&contents);
 if(!source)return {};
 std::optional<float> value;
 if(source->kind==Ref::Mod&&(!source->owner||source->owner==e.resourceOwner)){value=e.readPackedBuffer(source->resource,offset);}
 if(!value&&draw&&draw->readCpuBuffer){value=draw->readCpuBuffer(*source,offset);}
 return value?std::optional<uint32_t>(bitsOf(*value)):std::nullopt;
}
struct Store:Command {
 Kind kind()const override{return Kind::Store;}
 Var* var=nullptr;
 std::string source,where;
 Expression index;
 void run(RunState& s)override{
  const bool mapped=s.observing&&s.draw&&s.draw->observedStore&&startsWith(source,"ps-cb")&&
                    !s.bindings->count(source)&&(var->flags&VarGlobal);
  const auto ref=resolveResource(s,source);
  if(!mapped&&(emptyResource(s.e,ref)||!resourceVisible(s,ref,where)))return;
  if(ref.kind==Ref::Attachment){resourceUnsupported(s,where+" "+line,"store 的源必须是 Buffer");return;}
  const double element=std::trunc(index(s));
  if(mapped){
   if(element>=0&&element<=UINT32_MAX&&s.draw->observedStore(source,uint32_t(element),*var))return;
   if(emptyResource(s.e,ref)){
    resourceUnsupported(s,where+" "+line,"没有已验证的常量缓冲区字段映射");return;
   }
   if(!resourceVisible(s,ref,where))return;
  }
  // XXMI's offset counts float-sized values across the Buffer, including structured Buffers.
  const uint64_t offset=element>=0&&element<=UINT32_MAX?uint64_t(element)*sizeof(float):UINT64_MAX;
  std::optional<float> value;
  if(ref.buffer&&(offset>ref.buffer.size||sizeof(float)>ref.buffer.size-offset)){value=0.f;}
  if(!value)if(const auto bits=s.bufferWord(ref,offset)){
   float decoded=0;std::memcpy(&decoded,&*bits,sizeof(decoded));value=decoded;
  }
  if(!value){
   const auto reason=line+"：源 Buffer 缺少当前内容的 CPU 快照，不能同步读取";
   if(s.result){s.result->unsupported=true;s.result->unsupportedCommands.push_back(where+" "+reason);}
   else{s.e.diag.add(Diagnostic::Notice,where,reason);}
   return;
  }
  if(s.undo){s.undo->vars.try_emplace(var,var->value);}
  s.e.note(Event::Assign,where,var->name,var->value,*value);
  var->value=*value;
 }
};
struct ClearAttachment:Command {
 Kind kind()const override{return Kind::Clear;}
 AttachmentClear request;
 std::string target;
 bool depthStencil=false;
 void run(RunState& s)override{
  const auto& slot=target=="this"?s.thisSlot:target;
  const auto ref=resolveResource(s,slot);
  if(backBufferSlot(slot)&&ref.kind!=Ref::Attachment){unsupported(s,"当前 Vulkan 绘制未确认对应的交换链图像");return;}
  if(emptyResource(s.e,ref))return;
  // XXMI's ClearViewCommand cannot clear a shader-resource view. Keep storage and attachment clears intact.
  if(startsWith(slot,"ps-t")||startsWith(slot,"vs-t")||startsWith(slot,"cs-t"))return;
  if(!resourceVisible(s,ref,request.where+" "+line))return;
  const bool buffer=ref.kind==Ref::Buffer&&ref.buffer.stride&&!depthStencil;
  const bool supported=s.draw&&s.draw->attachmentClears&&s.result&&(outputSlot(slot)||ref.kind==Ref::Attachment||buffer);
  if(supported&&s.result->clears.size()<128){
   auto op=request;
   if(buffer){
    op.buffer=ref;
    s.bufferWrites.insert_or_assign({ref.buffer.handle,ref.buffer.generation},op.bufferPattern);
   }
   if(ref.kind==Ref::Attachment){op.view=ref.attachment;op.imageLease=ref.attachmentLease;}
   if(outputSlot(slot)){
    const auto index=outputIndex(slot);
    if(!index){unsupported(s,"颜色附件槽位超出支持范围");return;}
    if(*index<8){op.colorSlot=*index;}
   }
   op.beforeDraw=s.result->draws.size();
   op.order=s.result->nextAttachmentOrder();
   op.afterCaller=s.afterCaller;
   op.privateScratch=s.probe&&s.localTarget&&slot==*s.localTarget;
   s.result->clears.push_back(std::move(op));
   return;
  }
  unsupported(s,supported?"单次绘制的清理次数超出上限":"需要可写的 Vulkan 附件或受管理的 RawBuffer / StructuredBuffer");
 }
 void unsupported(RunState& s,const char* why)const{
  const auto message=request.where+"："+why;
  if(!s.result){s.e.diag.add(Diagnostic::Notice,request.where,message);return;}
  s.result->unsupported=true;
  auto& errors=s.result->unsupportedCommands;
  if(std::find(errors.begin(),errors.end(),message)==errors.end()){errors.push_back(message);}
 }
};
// dst = [options] src. A slot gets the source as the draw sees it; a [Resource] keeps what the source held then.
enum CopyOption : uint16_t {
 CopyData=1<<0, CopyReference=1<<1, CopyUnlessNull=1<<2, CopyResolveMsaa=1<<3,
 CopyMono=1<<5, CopyStereoToMono=1<<6, CopyDescription=1<<7, CopySetViewport=1<<8,
 CopyNoViewCache=1<<9, CopyRawView=1<<10, CopyStereo=1<<11
};
inline constexpr uint16_t copyMask=CopyData|CopyResolveMsaa|CopyStereoToMono|CopyDescription;
inline constexpr uint16_t copyTypeMask=copyMask|CopyReference;
inline constexpr uint16_t unmappedCopyOptions=CopyResolveMsaa|CopyMono|CopyStereoToMono|CopyStereo|CopyRawView;
struct Bind:Command {Kind kind()const override{return Kind::Bind;}std::string dst,src,where,ns;bool dstResource=false;
 uint16_t options=0;
 ResourcePool *dstPool=nullptr,*srcPool=nullptr;
 Expression dstIndex,srcIndex,dstLast,srcLast;
 bool vulkanCopies=false,all=false;
 bool has(CopyOption bit)const{return options&bit;}
 bool copies()const{return options&copyMask;}
 bool plainCopy()const{return copies()&&!(options&(CopyDescription|unmappedCopyOptions));}
 void inferCopyType(){
  if((options&copyTypeMask)||src=="null")return;
  const auto slotType=[](std::string_view key){
   if(key.size()>=4&&key[2]=='-')return key[3];
   return key.empty()?'\0':key.front();
  };
  const auto target=slotType(dst),source=slotType(src);
  if(dstResource){options|=CopyData;}
  else if(outputSlot(dst)||startsWith(src,"resource")||target==source||dst=="this"||src=="this"||
          (target=='t'&&(src=="ini_params"||src=="cursor_mask"||src=="cursor_color"))){options|=CopyReference;}
  else{options|=CopyData;}
 }
 void run(RunState& s)override{
  auto* destination=dstPool?&dstPool->root():nullptr;
  auto* source=srcPool?&srcPool->root():nullptr;
  if(!all&&!dstLast.root&&!srcLast.root){
   if(dstPool&&dstPool->mode==ResourcePool::Static){destination=dstPool;}
   if(srcPool&&srcPool->mode==ResourcePool::Static){source=srcPool;}
   bind(s,dst,src,destination,source,destination?dstIndex(s):0,source?srcIndex(s):0,false);
   return;
  }
  if(all){
   const auto from=source?srcIndex(s):0.f;
   for(size_t i=0;i<destination->state.size;++i){
    bind(s,dst,src,destination,source,float(i),from,true,false);
    if(s.result&&s.result->unsupported)break;
   }
   return;
  }
  const auto range=[&](const Expression& first,const Expression& last,const std::string& name,const ResourcePool* pool){
   const double start=first(s),end=last(s);
   const size_t limit=pool?pool->state.size:(name.size()>3&&name[3]=='c'?14:name.size()>3&&name[3]=='u'?64:128);
   if(!(start>=INT32_MIN&&end<=INT32_MAX&&end>=start&&end-start<double(limit))||
      (!pool&&(start<0||end>=double(limit))))return std::pair<int32_t,uint32_t>{};
   return std::make_pair(int32_t(start),uint32_t(int64_t(end)-int64_t(start)+1));
  };
  const auto target=dstLast.root?range(dstIndex,dstLast,dst,destination):std::pair<int32_t,uint32_t>{};
  const auto input=srcLast.root?range(srcIndex,srcLast,src,source):std::pair<int32_t,uint32_t>{};
  if((dstLast.root&&!target.second)||(srcLast.root&&!input.second)||
     (target.second&&input.second&&target.second!=input.second)){
   s.e.diag.add(Diagnostic::Notice,where,"Pool 和 Shader 槽位范围无效或长度不同");return;
  }
  const auto count=std::max(target.second,input.second);
  for(unsigned i=0;i<count;++i){
   const auto dstAt=int64_t(target.first)+i,srcAt=int64_t(input.first)+i;
   const auto targetSlot=dstLast.root&&!destination?dst+std::to_string(dstAt):dst;
   const auto sourceSlot=srcLast.root&&!source?src+std::to_string(srcAt):src;
   bind(s,targetSlot,sourceSlot,destination,source,float(dstAt),float(srcAt),true);
   if(s.result&&s.result->unsupported)break;
  }
 }
 void bind(RunState& s,const std::string& targetSlot,const std::string& sourceSlot,
           ResourcePool* destination,ResourcePool* source,float dstAt,float srcAt,bool physical,bool sourcePhysical=true){
  std::string dynamicSource,dynamicDestination;
  if(source){
   const auto index=poolSlot(s,*source,srcAt,false,physical&&sourcePhysical);
   dynamicSource=index?source->key(*index):source->definition.name;
  }
  const auto& from=source?dynamicSource:(sourceSlot=="this"?s.thisSlot:sourceSlot);
  const auto& to=destination?dynamicDestination:((targetSlot=="this"||(s.diffuseTarget&&targetSlot=="ps-t0"))?s.thisSlot:targetSlot);
  const bool live=vulkanCopies||(s.draw&&s.draw->live);
  const bool description=has(CopyDescription);
  // Once an allocation is pending, this plan must fall back. Never
  // resolve its dependants against an old binding from the last draw.
  if(!s.pendingShapes.empty()&&!source&&!destination){
   const auto pending=s.pendingShapes.find(from);
   if(pending!=s.pendingShapes.end()){
    if(s.pendingShapes.size()<128&&s.draw&&s.draw->allocateBuffer&&s.result&&s.result->unsupported){
     if(plainCopy()&&!dstResource&&(startsWith(to,"cs-u")||startsWith(to,"cs-t"))){
      // The backend derives usage/stride from a live source. Request the
      // allocation only. The successful retry must re-resolve all data.
      s.draw->allocateBuffer(s.e.runtimeResourceScope(),s.scratchKey(where,to),pending->second);
     }
     if(plainCopy()||has(CopyReference))s.pendingShapes.insert_or_assign(to,pending->second);
    }
    return;
   }
   s.pendingShapes.erase(to);
  }
  // Only an explicit INI binding takes precedence over a reflected matrix.
  // The descriptor at the same numeric ordinal can be an unrelated UBO.
  std::optional<Ref> world;
  if(live&&s.draw&&s.draw->worldAt&&from=="vs-cb2"&&startsWith(to,"cs-cb")&&
     has(CopyReference)&&!s.shaderStack.empty()&&!s.bindings->count(from)){
   world=s.draw->worldAt(s.shaderStack,to);
  }
  Ref r=world?*world:resolveResource(s,sourceSlot=="this"?sourceSlot:from);
  if(backBufferSlot(to)){resourceUnsupported(s,where,"交换链目标只能作为源资源引用");return;}
  if(backBufferSlot(from)&&r.kind!=Ref::Attachment){
   resourceUnsupported(s,where,from=="fakeswapchain"?"Vulkan 后端没有上游的 FakeSwapChain":"当前 Vulkan 绘制未确认交换链图像");
   return;
  }
  if((description||(live&&(outputSlot(to)||(dstResource&&copies()))))&&emptyResource(s.e,r)){r=Ref{Ref::Null,0,{}};}
  if(live&&outputSlot(from)&&r.kind!=Ref::Attachment&&r.kind!=Ref::Null){
   resourceUnsupported(s,where+" "+line,"当前 Vulkan 颜色或深度附件未跟踪");
   return;
  }
  // A symbolic ref can travel through public slots before any GPU operation needs its asset.
  const bool symbolic=r.kind==Ref::Mod&&!r.buffer&&has(CopyReference)&&
                      (dstResource||(s.draw&&s.draw->presentGraphics));
  if(!symbolic&&!resourceVisible(s,r,where))return;
  if(has(CopyUnlessNull)){
   if(r.kind==Ref::None||r.kind==Ref::Null)return;
   // A bare INI section may be backed by an asset in the converted package.
   if(r.kind==Ref::Mod&&(!r.owner||r.owner==s.e.resourceOwner)&&s.draw&&s.draw->hasModAsset&&
      emptyResource(s.e,r)&&!s.draw->hasModAsset(r))return;
  }
  // Vulkan views are bound from the current resource identity. No D3D cached-view reference is retained by Bind.
  const bool resolve=has(CopyResolveMsaa)&&dstResource&&r.kind==Ref::Attachment;
  if(live&&(options&unmappedCopyOptions&~(resolve?CopyResolveMsaa:0))&&r.kind!=Ref::Null){
   resourceUnsupported(s,where+" "+line,"当前 Vulkan 后端不支持该资源格式转换选项");return;
  }
  if(destination){
   const auto index=poolSlot(s,*destination,dstAt,true,physical);
   if(!index){resourceUnsupported(s,where,"Pool 目标索引无效");return;}
   if(destination->resetOnTypeChange&&destination->state.elements[*index].variableWritten){
    if(s.undo){s.undo->pools.try_emplace(destination,destination->state);}
    resetPoolElement(s,*destination,*index,false,true);
   }
   dynamicDestination=destination->key(*index);
  }
  // Upstream counts non-null custom-resource assignments before choosing copy vs ref.
  if(dstResource&&!destination&&r.kind!=Ref::Null&&r.kind!=Ref::None&&
     (s.e.hasFrameLimits||(s.e.publicScope&&s.e.publicScope->hasFrameLimits))){
   if(const auto* def=s.e.resourceDefinition(to);def&&!updateFrameLimit(s,def->limit,where))return;
  }
  if(live&&outputSlot(to)){
   const auto slot=outputIndex(to);
   const bool setViewport=has(CopySetViewport);
   const bool presentViewport=s.draw&&s.draw->presentGraphics&&to=="o0"&&backBufferSlot(from)&&setViewport;
   if(setViewport&&!presentViewport){
    if(s.shaderStack.empty()||(s.draw->presentGraphics&&!s.localTarget)||r.kind!=Ref::Attachment||!s.draw->describeAttachment){
     resourceUnsupported(s,where,"set_viewport 需要可恢复的 CustomShader 和已跟踪附件");return;
    }
    const auto extent=s.draw->describeAttachment(r.attachment);
    if(!extent||extent->dimensions!=2||!extent->width||!extent->height){
     resourceUnsupported(s,where,"set_viewport 缺少目标二维图像尺寸");return;
    }
    s.viewport=std::array<uint32_t,2>{extent->width,extent->height};
   }
   if(!slot||(copies()&&!presentViewport)||(r.kind!=Ref::Attachment&&r.kind!=Ref::Null)){
    resourceUnsupported(s,where,"Vulkan 输出槽位需要有效的附件引用或 null");return;
   }
   bindOutput(s,*slot,r,where);
   return;
  }
  if(live&&has(CopySetViewport)&&r.kind!=Ref::Null){
   resourceUnsupported(s,where+" "+line,"当前 Vulkan 后端仅支持 Present 交换链目标的 set_viewport");return;
  }
  const bool snapshot=s.probe&&live&&dstResource&&from=="od"&&has(CopyReference);
  if(snapshot&&(r.kind!=Ref::Attachment||r.attachmentLease)){
   resourceUnsupported(s,where,"探针需要当前绘制的原生深度附件");return;
  }
  const bool attachmentCopy=live&&dstResource&&r.kind==Ref::Attachment&&(snapshot||plainCopy()||(resolve&&!description));
  bool bufferOperation=false;
  // File assets are immutable seeds. A UAV reference materialises a private instance;
  // an explicit slot copy is independent of the source resource's mutable identity.
  const bool privateView=!dstResource&&startsWith(to,"cs-u")&&!copies()&&r.kind==Ref::Mod&&!r.buffer;
  if(live&&r.kind!=Ref::Null&&r.kind!=Ref::Attachment&&(description||plainCopy()||privateView)&&s.draw){
   ResourceAllocation found;
   if(r.buffer){found.ref=r;}
   else if(s.draw->resolveBuffer){found=s.draw->resolveBuffer(r);}
   if(found.error){resourceUnsupported(s,where,found.error);return;}
   if(found.ref.buffer){
    const auto* definition=dstResource?s.e.resourceDefinition(to):nullptr;
    const auto* declared=definition&&definition->buffer?&*definition->buffer:nullptr;
    const bool inferred=definition&&definition->values.size()==1&&definition->values.count("type")&&
                        bufferKind(definition->values.at("type"))=="buffer"&&plainCopy();
    if((dstResource&&(!definition||(!definition->values.empty()&&!declared&&!inferred)))||!s.draw->allocateBuffer){
     resourceUnsupported(s,where,"Buffer 操作需要可由后端创建的资源定义");return;
    }
    if(declared&&(declared->error||!s.draw->declaredBuffer||declared->size!=found.ref.buffer.size)){
     resourceUnsupported(s,where,declared->error?declared->error:"声明式 Buffer 需要匹配的复制源字节数");return;
    }
    if(!description){
     if(!s.result||!s.draw->checkBufferCopy||s.result->copies.size()>=128){
      resourceUnsupported(s,where,"当前绘制无法规划 Vulkan Buffer 复制");return;
     }
     if(const char* error=s.draw->checkBufferCopy(found.ref)){resourceUnsupported(s,where,error);return;}
    }
    const auto key=dstResource?to:privateView?r.resource:
                   s.scratchKey(where,to);
    auto& refs=dstResource||privateView?s.e.resourceBindings(key):s.e.customResources;
    auto& scope=&refs==&s.e.customResources?s.e:*s.e.publicScope;
    auto allocation=declared?s.draw->declaredBuffer(scope.runtimeResourceScope(),key,*declared):
                             s.draw->allocateBuffer(scope.runtimeResourceScope(),key,found.ref);
    if(allocation.error){
     if(allocation.pending&&s.result&&plainCopy()&&!declared&&!source&&!destination&&s.pendingShapes.size()<128)
      s.pendingShapes.insert_or_assign(to,found.ref);
     resourceUnsupported(s,where,allocation.error);return;
    }
    if(!description){
     if(found.ref.buffer.handle==allocation.ref.buffer.handle){resourceUnsupported(s,where,"Buffer 不能复制到自身");return;}
     const auto& target=allocation.ref.buffer;
     const auto& input=found.ref.buffer;
     if(plainCopy()&&startsWith(to,"cs-u")&&found.ref.kind==Ref::Mod&&
        !found.ref.owner&&input&&target&&!input.offset&&!target.offset&&input.size&&
        input.size==target.size&&input.stride&&input.stride==target.stride&&input.format==target.format){
      allocation.ref.fileSeed=std::make_shared<const std::string>(found.ref.resource);
     }
     // Keep the source at this copy, even if an INI command later overwrites its temporary Buffer.
     s.bufferWrites.insert_or_assign({target.handle,target.generation},s.bufferContents(found.ref));
     s.result->copies.push_back({std::move(found.ref),allocation.ref,s.afterCaller,s.result->draws.size(),
                                 s.result->nextAttachmentOrder(),where});
    }
    scope.ownAllocation(allocation.ref);
    r=std::move(allocation.ref);
    if(privateView){
     if(s.undo)s.undo->remember(refs,key);
     refs.insert_or_assign(key,r);
    }
    bufferOperation=true;
   }
  }
  if(attachmentCopy){
   if(!s.result||!s.draw||!s.draw->checkAttachmentCopy){
    resourceUnsupported(s,where,"copy 需要已跟踪的 Vulkan 渲染通道");return;
   }
   if(const char* error=s.draw->checkAttachmentCopy(r)){resourceUnsupported(s,where,error);return;}
   if(s.result->copies.size()>=128){resourceUnsupported(s,where,"单次绘制的附件复制次数超出上限");return;}
  }
  if(!bufferOperation&&live&&((description&&r.kind!=Ref::Null)||attachmentCopy)){
   const auto* definition=s.e.resourceDefinition(to);
   if(!dstResource||r.kind!=Ref::Attachment||!definition||
      (!definition->values.empty()&&definition->attachmentFormat.empty())||!s.draw||!s.draw->allocateAttachment){
    resourceUnsupported(s,where,"附件操作需要已跟踪的图像及兼容的 Texture2D 资源描述");
    return;
   }
   auto& scope=&s.e.resourceBindings(to)==&s.e.customResources?s.e:*s.e.publicScope;
   auto allocation=s.draw->allocateAttachment(scope.runtimeResourceScope(),to,r.attachment,definition->attachmentFormat,resolve);
   if(allocation.error){resourceUnsupported(s,where+" "+line,allocation.error);return;}
   scope.ownAllocation(allocation.ref);
   if(attachmentCopy){
    if(r.attachment==allocation.ref.attachment){resourceUnsupported(s,where,"附件不能复制到自身");return;}
    if(snapshot)allocation.ref.depthPublication=std::make_shared<uint64_t>(0);
    s.result->copies.push_back({r,allocation.ref,s.afterCaller,s.result->draws.size(),
                                s.result->nextAttachmentOrder(),where,resolve});
   }
   r=std::move(allocation.ref);
  }else if(r.kind==Ref::Attachment&&(copies()||(!dstResource&&
           !(live&&(startsWith(to,"ps-t")||startsWith(to,"vs-t")||startsWith(to,"cs-t")||startsWith(to,"cs-u")||startsWith(to,"ps-u")||startsWith(to,"vs-u"))&&r.attachmentLease)))){
   resourceUnsupported(s,where+" "+line,"Shader 图像换绑需要受管理的 Vulkan 临时图像");
   return;
  }
  if(!bufferOperation&&live&&r.buffer&&copies()){
   resourceUnsupported(s,where,"当前 Vulkan Buffer 复制需要未覆盖描述的资源段和受支持的复制选项");
   return;
  }
  if(vulkanCopies){
   if(copies()&&!description&&!attachmentCopy&&!bufferOperation&&r.kind!=Ref::Null){
    const auto ready=s.e.preparedCopies.find(to);
    if(plainCopy()&&dstResource&&r.kind==Ref::Mod&&r.resource==src&&ready!=s.e.preparedCopies.end()){
     r=Ref::mod(ready->second);
    }else{
     if(s.result){
      s.result->unsupported=true;
      s.result->unsupportedCommands.push_back(where+" "+line+"：源资源无法提前复制，需在 Vulkan 渲染通道外执行");
     }
     else{s.e.diag.add(Diagnostic::Notice,where,line+"：源资源无法提前复制，当前没有 Vulkan 复制上下文");}
     return;
    }
   }
  }
  if(dstResource){
   auto& refs=s.e.resourceBindings(to);
   if(&refs!=&s.e.customResources&&
      !r.owner&&(r.kind==Ref::Game||(r.kind==Ref::Mod&&s.e.resources.count(r.resource)))){
    r.owner=s.e.resourceOwner;
   }
   if(s.undo){s.undo->remember(refs,to);}
   auto& previous=refs.try_emplace(to).first->second;
   if(r.kind!=Ref::None&&r.kind!=Ref::Null){
    auto& scope=&refs==&s.e.customResources?s.e:*s.e.publicScope;
    r.bindingVersion=previous==r?previous.bindingVersion:++scope.resourceBindingVersion;
   }
   previous=std::move(r);if(s.e.trace)s.e.note(Event::Bind,where,to+" = "+src);return;
  }
  if(!s.draw&&s.bindings==&s.e.contextBindings)s.e.limitation(where,"在绘制调用之外设置了槽位（"+to+"）；Android 上没有可保持该绑定的 D3D 上下文");
  s.writableBindings()[to]=r;if(s.e.trace)s.e.note(Event::Bind,where,to+" = "+src);}};
struct DrawCmd:Command {Kind kind()const override{return Kind::Draw;}std::string type,where;std::vector<Expression> args;bool automatic=false,fromCaller=false;
 std::string argumentBuffer;
 void run(RunState& s)override{IssuedDraw d;d.probePoint=s.probe&&type=="drawindexed";d.kind=type;d.where=where;d.line=line;d.automatic=automatic;d.fromCaller=fromCaller;
  // XXMI DrawCommand::eval_args converts the final expression result to INT.
  // Indirect arguments here are byte offsets, checked separately below.
  for(auto& a:args){
   const float value=a(s);
   if(argumentBuffer.empty()){
    if(!(double(value)>=INT32_MIN&&double(value)<=INT32_MAX)){
     resourceUnsupported(s,where+" "+line,"绘制或调度参数超出有符号整数范围");return;
    }
    d.args.push_back(float(int32_t(value)));
   }else{d.args.push_back(value);}
  }
  d.bindings=*s.bindings;d.bindings.insert(s.material.begin(),s.material.end());d.shaderStack=s.shaderStack;
  if(!argumentBuffer.empty()){
   const double offset=d.args.front();
   const auto invalid=where+" "+line;
   if(!std::isfinite(offset)||offset<0||offset>UINT32_MAX||offset!=std::trunc(offset)||uint32_t(offset)%4){
    resourceUnsupported(s,invalid,"间接参数偏移必须是四字节对齐的非负整数");return;
   }
   auto ref=resolveResource(s,argumentBuffer);
   if(ref.kind==Ref::Mod&&!ref.buffer&&s.draw&&s.draw->resolveBuffer){
    const auto allocation=s.draw->resolveBuffer(ref);
    if(allocation.error){resourceUnsupported(s,invalid,allocation.error);return;}
    if(allocation.ref.buffer){ref=allocation.ref;}
   }
   const unsigned words=type=="dispatch"?3u:type=="drawindexedinstanced"?5u:4u;
   const auto bytes=uint64_t(words)*sizeof(uint32_t);
   if((s.draw&&s.draw->live)&&(!ref.buffer||ref.buffer.offset%4||uint64_t(offset)>ref.buffer.size||bytes>ref.buffer.size-uint64_t(offset))){
    resourceUnsupported(s,invalid,"间接参数 Buffer 身份或读取范围不可用");return;
   }
   if(!ref.buffer&&ref.kind==Ref::Mod&&s.e.cpuBuffers){
    const auto stored=s.e.cpuBuffers->find(ref.resource);
    if(stored!=s.e.cpuBuffers->end()){
     const auto size=stored->second->size();
     if(uint64_t(offset)>size||bytes>size-uint64_t(offset)){
      resourceUnsupported(s,invalid,"间接参数超出转换用 Buffer 的范围");return;
     }
    }
   }
   if(!resourceVisible(s,ref,invalid))return;
   d.indirect=IssuedDraw::Indirect{ref,uint64_t(offset)};
   std::array<uint32_t,5> captured{};
   unsigned available=0;
   for(;available<words;++available){
    const auto word=s.bufferWord(ref,uint64_t(offset)+available*sizeof(uint32_t));
    if(!word)break;
    captured[available]=*word;
   }
   d.args.clear();
   if(available==words){
    d.indirect->words=captured;
    for(unsigned i=0;i<words;++i){
     if(words==5&&i==3){int32_t base;std::memcpy(&base,&captured[i],sizeof(base));d.args.push_back(float(base));}
     else{d.args.push_back(float(captured[i]));}
    }
   }
  }
  if((s.draw&&s.draw->presentGraphics)||
     std::any_of(d.bindings.begin(),d.bindings.end(),[](const auto& binding){return binding.second.kind==Ref::Attachment;})){
   d.outputs=s.outputs;
  }
  d.viewport=s.viewport;
  if(s.draw&&s.draw->shaderParams&&!s.shaderStack.empty()){d.shaderParams=s.e.params;}
  if(s.draw&&(s.draw->shaderRegex||s.draw->offsetRegex)){d.shaderRegex=s.e.drawInputs(d.bindings,s);}
  if(s.captureTexFxDraw){
   if(s.result&&d.shaderRegex.transparency){s.result->texFxRequests.push_back({std::move(d),s.result->draws.size(),s.afterCaller});}
   return;
  }
  if(type=="dispatch"||type=="dispatchindirect"||!d.shaderStack.empty()){
   const bool compute=type=="dispatch"||type=="dispatchindirect";
   for(const auto& [slot,ref]:d.bindings){
    if(compute?!startsWith(slot,"cs-u"):(!startsWith(slot,"ps-u")&&!startsWith(slot,"vs-u")))continue;
    auto buffer=ref.buffer;
    if(!buffer&&ref.kind==Ref::Mod&&s.draw&&s.draw->resolveBuffer){buffer=s.draw->resolveBuffer(ref).ref.buffer;}
    if(buffer){s.bufferWrites.insert_or_assign({buffer.handle,buffer.generation},std::monostate{});}
   }
  }
  if(s.e.trace){std::string detail=type+(automatic?" = auto":fromCaller?" = from_caller":"");for(size_t i=0;i<d.args.size();i++)detail+=(i?",":" = ")+std::to_string(d.args[i]);
  s.e.note(Event::Draw,where,detail);}if(s.result)s.result->draws.push_back(d);else s.e.limitation(where,type+" 位于绘制调用之外：逻辑核心仅记录，不进行绘制");}};

// Present can contain an independent offscreen composite next to CPU
// animation, Compute and menus. Plan its clear, graphics and final blend
// as a unit. Reject a group with escaping resources or external writes.
inline bool planIndependentComposite(RunState& s,ListSection& list){
 if(!s.draw->presentGraphics||!s.result||s.post||
    !s.shaderStack.empty()||!list.pre.unavailable.empty())return false;
 const ClearAttachment* clear=nullptr;
 bool produced=false,composited=false;
 for(const auto& command:list.pre.commands){
  if(command->kind()==Kind::Assign||command->kind()==Kind::Unbind)continue;
  if(command->kind()==Kind::Clear&&!clear){
   clear=static_cast<const ClearAttachment*>(command.get());
   const auto* def=s.e.resourceDefinition(clear->target);
   // ResourceDef::path identifies the declaring INI, including namespaced packages.
   if(!def||def->values.count("filename")||def->values.count("data")||!def->values.count("width")||!def->values.count("height")||
      !def->values.count("type")||lower(trim(def->values.at("type")))!="texture2d"||
      s.e.resourceBindings(clear->target).count(clear->target))return false;
   continue;
  }
  if(!clear||command->kind()!=Kind::CustomShader)return false;
  const auto* shader=static_cast<const CustomShaderRun&>(*command).target;
  if(!shader||shader->limit.maximum||!shader->pre.unavailable.empty()||!shader->post.unavailable.empty())return false;
  bool writes=false,reads=false,screen=false,draw=false;
  for(const auto* part:{&shader->pre,&shader->post})for(const auto& op:part->commands){
   if(op->kind()==Kind::Draw){
    const auto& call=static_cast<const DrawCmd&>(*op);
    if(part!=&shader->pre||call.type!="draw")return false;
    if(writes&&!reads&&!screen&&!composited)produced=true;
    else if(produced&&screen&&reads&&!writes)composited=true;
    else return false;
    draw=true;continue;
   }
   if(op->kind()!=Kind::Bind)return false;
   const auto& b=static_cast<const Bind&>(*op);
   if(b.dstResource||b.copies()||b.srcPool||b.dstPool)return false;
   if(b.dst=="o0"&&!draw){
    writes=b.src==clear->target;screen=backBufferSlot(b.src);
    if(!writes&&!screen)return false;
   }else if(startsWith(b.dst,"ps-t")||startsWith(b.dst,"vs-t")){
    if(b.src==clear->target)reads=true;
   }else return false;
  }
  if(!draw)return false;
 }
 if(!composited)return false;
 const auto& name=clear->target;
 auto& owner=&s.e.resourceBindings(name)==&s.e.customResources?s.e:*s.e.publicScope;
 const auto allocation=s.draw->presentTarget?s.draw->presentTarget(owner.runtimeResourceScope(),*s.e.resourceDefinition(name)):
   AttachmentAllocation{{},"未提供独立离屏附件"};
 if(allocation.error||allocation.ref.kind!=Ref::Attachment||!allocation.ref.attachmentLease){
  // Save locals for the paired post list without touching the GPU.
  for(const auto& command:list.pre.commands)if(command->kind()==Kind::Assign)command->run(s);
  s.result->omittedComposites.push_back(clear->request.where+"："+(allocation.error?allocation.error:"无效的离屏附件"));
  return true;
 }
 auto plan=std::make_shared<DrawResult>();
 plan->bindings=*s.bindings;
 RunState child(s.e);
 child.draw=s.draw;child.undo=s.undo;child.bindings=&plan->bindings;child.result=plan.get();
 child.recursion=s.recursion;child.localTarget=&name;child.localImage=&allocation.ref;
 s.e.runList(list.pre,child);
 plan->preDraws=plan->draws.size();
 if(plan->unsupported||!plan->copies.empty()||!plan->customShaders.empty()){
  s.result->omittedComposites.push_back(plan->unsupportedCommands.empty()?clear->request.where+"：离屏绘制依赖不完整":
                                        plan->unsupportedCommands.front());
 }else{
  s.result->composites.push_back({s.result->draws.size(),s.result->nextAttachmentOrder(),std::move(plan),clear->request.where});
 }
 return true;
}

// Observation rules can publish state independently of a MOD draw. GPU commands still need a draw plan.
inline bool observationCommands(const ListSection& section,bool nativeCompute=false,bool allowChecks=false){
 std::set<const CommandList*> visiting;
 std::set<const CommandList*> accepted;
 const auto allowed=[&](const auto& self,const CommandList& list)->bool{
  if(accepted.count(&list))return true;
  if(!list.unavailable.empty()||visiting.size()>=Engine::maxRecursion||!visiting.insert(&list).second)return false;
  for(const auto& command:list.commands)switch(command->kind()){
   case Kind::Assign:
    if(static_cast<const Assign&>(*command).param)return false;
    break;
   case Kind::Store:
   case Kind::Preset:
    break;
   case Kind::Check:
    if(!allowChecks)return false;
    break;
   case Kind::Skip:
    if(!nativeCompute)return false;
    break;
   case Kind::Draw:
    if(!nativeCompute||!static_cast<const DrawCmd&>(*command).fromCaller)return false;
    break;
   case Kind::If:{
    const auto& branch=static_cast<const If&>(*command);
    if(!self(self,branch.truePre)||!self(self,branch.falsePre)||
       !self(self,branch.truePost)||!self(self,branch.falsePost))return false;
    break;
   }
   case Kind::Run:{
    const auto& run=static_cast<const RunList&>(*command);
    if(!self(self,run.target->pre)||!self(self,run.target->post))return false;
    break;
   }
   default:return false;
  }
  visiting.erase(&list);
  accepted.insert(&list);
  return true;
 };
 return (!section.pre.commands.empty()||!section.post.commands.empty())&&
        allowed(allowed,section.pre)&&allowed(allowed,section.post);
}

// ------------------------------------------------------------------ context
inline RunState::RunState(Engine& engine):e(engine){}
inline float RunState::keywordValue(const Keyword& k){std::string n=k.name;
 if(k.scope==Scope::Frame){if(n=="time")return float(e.nowSeconds);if(n=="frame_time")return e.frameTime;if(n=="fps")return e.fps;return float(e.frameNumber);}
 if(k.scope==Scope::Draw){if(!draw)return 0;auto it=draw->call.find(n);if(it!=draw->call.end())return it->second;
  if(n=="draw_type"&&draw->callerGeometry){return draw->callerGeometry->drawType();}
  if((n=="draw_type"&&draw->presentGraphics)||(n=="indirect_offset"&&draw->callerGeometry))return 0;
  if(result){
   result->unsupported=true;
   if(n=="vs"||n=="ps"){result->unsupportedCommands.push_back(n+" 缺少经 Vulkan Shader hash 验证的 filter_index");}
   else if(observing){result->unsupportedCommands.push_back(n+" 未在当前 Vulkan 观测中提供");}
  }
  e.limitation(n,"适配层未提供绘制调用的 "+n+"，按 0 读取");return 0;}
 if(result&&draw&&draw->presentGraphics&&startsWith(n,"cursor_")){result->pointerRead=true;}
 if(draw&&draw->renderTargetSize&&(n=="rt_width"||n=="rt_height")){
  if(const auto it=outputs.find(0);it!=outputs.end()){
   if(it->second.kind==Ref::Attachment&&draw->describeAttachment){
    if(const auto size=draw->describeAttachment(it->second.attachment))return float(n=="rt_height"?size->height:size->width);
   }
  }else{
   if(!targetSizeRead){targetSizeRead=true;targetSize=draw->renderTargetSize();}
   if(targetSize)return float((*targetSize)[n=="rt_height"]);
  }
  if(result){
   result->unsupported=true;
   result->unsupportedCommands.push_back(n+"：当前 Vulkan 颜色附件 o0 的尺寸不可用");
  }
  return -1;
 }
 auto it=e.host.find(n);if(it!=e.host.end())return it->second;
 if(observing&&result){
  result->unsupported=true;
  result->unsupportedCommands.push_back(n+" 缺少可验证的 Vulkan 宿主值");
 }
 e.limitation(n,"宿主值 "+n+" 不可用，按 0 读取");return 0;}
inline float RunState::slotFilter(const std::string& slot){
 const bool named=istarts(slot,"resource")||startsWith(slot,"pool");
 Ref resolved;
 const auto bound=bindings->find(slot);
 const bool output=outputSlot(slot)||backBufferSlot(slot);
 if(output||(bound==bindings->end()&&(named||(draw&&(draw->bufferAt||draw->sampledAt))))){resolved=resolveResource(*this,slot);}
 const auto& ref=output||bound==bindings->end()?resolved:bound->second;
 if(named?emptyResource(e,ref):ref.kind==Ref::Null)return -0.0f;
 if(ref.kind==Ref::None){
  if(optionalFilter&&result){result->missingMaterial=true;return -0.0f;}
  if(draw&&draw->live&&result){resourceUnsupported(*this,slot,"当前 Vulkan 资源绑定未知");}
  return -0.0f;
 }
 if((ref.kind==Ref::Attachment||ref.buffer||(named&&ref.kind!=Ref::Mod))&&!resourceVisible(*this,ref,slot))return -0.0f;
 if(ref.kind==Ref::Attachment&&!ref.attachmentLease)return 0;
 if(ref.kind==Ref::Mod){
  if(!named){e.limitation(slot,"对存放 MOD 资源的槽位使用贴图过滤：该资源没有可追踪的 hash，按 0 读取（不匹配）");}
  return 0;
 }
 auto m=e.boundMatches(ref,draw,slot);if(m.empty())return 0;for(auto r=m.rbegin();r!=m.rend();++r)if((*r)->filterIndex!=FLT_MAX)return (*r)->filterIndex;return 1;
}
inline float RunState::resourceProperty(const std::string& slot,ResourceProperty member){
 auto ref=resolveResource(*this,slot);
 if(emptyResource(e,ref))return -2.f;
 const auto image=[&](const ImageDimensions& dimensions)->std::optional<float>{
  switch(member){
   case ResourceProperty::Width:return float(dimensions.width);
   case ResourceProperty::Height:return dimensions.dimensions>=2?float(dimensions.height):-4.f;
   case ResourceProperty::Depth:return dimensions.dimensions==3?float(dimensions.depth):-4.f;
   case ResourceProperty::Array:return dimensions.dimensions<3?float(dimensions.layers):-4.f;
   case ResourceProperty::Mips:return float(dimensions.mips);
   case ResourceProperty::Format:if(dimensions.format)return float(dimensions.format);break;
   case ResourceProperty::Size:return -3.f;
   default:break;
  }
  return {};
 };
 const auto key=slot=="this"?thisSlot:slot;
 if(draw&&ref.kind==Ref::Game){
  if(draw->describeSampled){
   if(const auto shape=draw->describeSampled(ref)){if(const auto value=image(*shape)){return *value;}}
  }
  const auto prior=draw->bindings.find(key);
  const auto shape=draw->sampledShapes.find(key);
  if(prior!=draw->bindings.end()&&prior->second==ref&&shape!=draw->sampledShapes.end()){
   if(const auto value=image(shape->second)){return *value;}
  }
 }
 const bool bufferProperty=member==ResourceProperty::Size||member==ResourceProperty::Offset||member==ResourceProperty::Stride;
 if(bufferProperty&&ref.kind==Ref::Mod&&!ref.buffer&&draw&&draw->resolveBuffer){
  const auto buffer=draw->resolveBuffer(ref);
  if(buffer.error){resourceUnsupported(*this,slot,buffer.error);return -1.f;}
  if(buffer.ref.buffer){ref=buffer.ref;}
 }
 if(ref.buffer){
  if(!resourceVisible(*this,ref,slot))return -1.f;
  if(member==ResourceProperty::Size)return float(ref.buffer.size);
  if(member==ResourceProperty::Offset)return float(ref.buffer.offset);
  if(member==ResourceProperty::Stride)return ref.buffer.stride?float(ref.buffer.stride):-1.f;
  return -4.f;
 }
 if(ref.kind==Ref::Attachment&&draw&&draw->describeAttachment){
  if(!resourceVisible(*this,ref,slot))return -1.f;
  if(const auto dimensions=draw->describeAttachment(ref.attachment)){
   if(const auto value=image(*dimensions)){return *value;}
  }
 }
 resourceUnsupported(*this,member==ResourceProperty::Format?slot+"->format":slot,"当前资源缺少可验证的 Vulkan 图像描述");
 return -1.f;
}
inline float RunState::poolValue(const std::string& name,std::optional<float> value,ResourceProperty member){
 auto* pool=e.pool(name,"");
 if(!pool)return -1;
 const auto identity=[](uint32_t id){
  const auto bits=(id&0x3fffffffu)+0x00800000u;
  float result;
  std::memcpy(&result,&bits,sizeof(result));
  return result;
 };
 if(!value||pool->mode!=ResourcePool::Static){pool=&pool->root();}
 if(!value){
  if(member!=ResourceProperty::Identity)return float(pool->state.size);
  return identity(pool->identity);
 }
 const auto index=poolSlot(*this,*pool,*value,false);
 if(member==ResourceProperty::Index)return index?float(*index):-1.f;
 if(member==ResourceProperty::Variable){
  return index&&pool->state.elements[*index].variableWritten?pool->state.elements[*index].variable:pool->defaultValue;
 }
 if(!index)return member==ResourceProperty::Filter||member==ResourceProperty::Identity?-0.f:-2.f;
 const auto key=pool->key(*index);
 if(member==ResourceProperty::Identity){
  const auto ref=resolveResource(*this,key);
  if(ref.kind==Ref::None||ref.kind==Ref::Null)return -0.f;
  uint32_t id=2166136261u;
  const auto append=[&](uint64_t word){for(unsigned i=0;i<8;++i){id=(id^uint8_t(word>>(8*i)))*16777619u;}};
  if(ref.buffer){append(Ref::Buffer);append(ref.buffer.handle);append(ref.buffer.generation);}
  else if(ref.attachment){append(Ref::Attachment);append(ref.attachment.view);append(ref.attachment.generation);}
  else if(ref.kind==Ref::Mod&&draw&&draw->hasModAsset&&draw->hasModAsset(ref)){
   append(Ref::Mod);append(ref.owner?ref.owner:e.resourceOwner);
   for(unsigned char c:ref.resource){id=(id^c)*16777619u;}
  }else if(ref.kind==Ref::Mod&&emptyResource(e,ref)){return -0.f;}
  else{resourceUnsupported(*this,name,"Pool 资源身份缺少可验证的原生对象");return 0;}
  return identity(id);
 }
 return member==ResourceProperty::Filter?slotFilter(key):resourceProperty(key,member);
}
inline float RunState::param(int i,char c){auto it=e.params.find({i,c});return it==e.params.end()?0:it->second;}
inline float RunState::randomValue(float max){
 if(max==0)return 0;
 if(undo&&undo->probing){undo->indeterminate=true;return 0;}
 float sign=max<0?-1.0f:1.0f;float u=e.randomUnit();
 return float(int(u*16777216.0f)&0x00ffffff)/16777216.0f*std::fabs(max)*sign;}

inline void Engine::checkSlot(RunState& s,const std::string& slot,bool together,const std::string& where){
 std::string checked=slot=="this"?s.thisSlot:slot;auto it=s.bindings->find(checked);if(it==s.bindings->end()||(it->second.kind!=Ref::Game&&it->second.kind!=Ref::Buffer&&it->second.kind!=Ref::Attachment)){
  if(it!=s.bindings->end()&&it->second.kind==Ref::Mod)diag.add(Diagnostic::Notice,where,"checktextureoverride = "+checked+"：该槽位存放的是 MOD 资源，没有可追踪的 hash，不会匹配");
  return;}
 if(it->second.kind!=Ref::Game&&!resourceVisible(s,it->second,where))return;
 auto found=boundMatches(it->second,s.draw,checked);std::string saved=s.thisSlot;s.thisSlot=checked;
 for(auto* t:found){if(trace)note(Event::Match,where,t->name+(together?" (pre+post)":s.post?" (post)":" (pre)"));if(!s.post&&s.result&&!together)s.result->matched.push_back(t->name);}
 const bool previous=s.diffuseTarget;
 auto run=[&](const auto* t){
  s.diffuseTarget=s.draw&&!s.draw->diffuseOverride.empty()&&s.draw->diffuseOverride==t->name;
  runList(s.post?t->list->post:t->list->pre,s);
 };
 if(together){bool p=s.post;s.post=false;for(auto* t:found)run(t);s.post=true;for(auto* t:found)run(t);s.post=p;}
 else for(auto* t:found)run(t);
 s.diffuseTarget=previous;
 s.thisSlot=saved;}

// ------------------------------------------------------------------ parsing
inline float Engine::staticValue(const std::string& text,const std::string& ns,const std::string& where,bool& ok){
 float v=0;char* end=nullptr;std::string t=trim(text);v=std::strtof(t.c_str(),&end);if(!t.empty()&&end&&*end==0){ok=true;return v;}
 try{auto e=expression(t,ns,nullptr,false);StaticContext c;c.time=float(nowSeconds);c.frameNumber=float(frameNumber);c.params=[this](int i,char k){return params[{i,k}];};
  if(staticEvaluate(e,c,v)){ok=true;return v;}warning(where,"无法静态求值："+text);}
 catch(const SyntaxError& ex){warning(where,std::string("无法解析表达式 \"")+text+"\"："+ex.what());}
 ok=false;return 0;}

inline std::pair<std::string,unsigned> globalDeclaration(const Line& line){
 std::string name=lower(line.hasEquals?line.key:line.raw);
 unsigned flags=0;
 for(;;){
  if(startsWith(name,"global ")){flags|=VarGlobal;name=trim(name.substr(7));}
  else if(startsWith(name,"persist ")){flags|=VarPersist;name=trim(name.substr(8));}
  else if(startsWith(name,"locked ")){flags|=VarLocked;name=trim(name.substr(7));}
  else return {std::move(name),flags};
 }
}
inline void Engine::parseConstantsGlobals(std::vector<Line>& rest){
 const Section* s=ini.find("Constants");if(!s)return;
 for(auto& l:s->lines){auto [name,flags]=globalDeclaration(l);
  if(!(flags&VarGlobal)){rest.push_back(l);continue;}
  if(!validVariableName(name)){warning("[Constants] @ "+l.ns,"全局变量名无效：\""+name+"\"");continue;}
  if(!l.ns.empty())name=namespacedVar(name,l.ns);
  float v=0;if(!l.val.empty()){bool ok;v=staticValue(lower(l.val),l.ns,"[Constants] "+l.raw,ok);if(!ok)continue;}   // upstream skips the declaration
  if(globals.count(name)){warning("[Constants] @ "+l.ns,"重复声明："+name);continue;}
  Var var;var.name=name;var.value=v;var.flags=flags;globals[name]=var;initial[name]=v;}}

// The keys of a [TextureOverride] that are its own settings, not commands (IniHandler.cpp TextureOverrideIniKeys).
inline const std::set<std::string>& overrideKeys(){static const std::set<std::string> k={"hash","format","width","height","width_multiply","height_multiply",
 "override_byte_stride","override_vertex_count","uav_byte_stride","iteration","filter_index","expand_region_copy","deny_cpu_read","match_priority",
 "match_type","match_usage","match_bind_flags","match_cpu_access_flags","match_misc_flags","match_byte_width","match_stride","match_mips","match_format",
 "match_width","match_height","match_depth","match_array","match_msaa","match_msaa_quality","match_first_vertex","match_first_index","match_first_instance",
 "match_vertex_count","match_index_count","match_instance_count","match_vulkan"};return k;}

inline void Engine::parseList(ListSection& ls,const std::vector<Line>& lines,const std::set<std::string>& whitelist){
 Scope scope;scope.levels.emplace_front();ls.pre.post=false;ls.post.post=true;ls.pre.section=ls.post.section=ls.name;
 for(auto& line:lines){std::string key=lower(line.key),val=lower(line.val),raw=lower(line.raw);
  // This option controls duplicate-hash warnings at ShaderOverride registration time.
  if(whitelist.count(key)||(key=="allow_duplicate_hash"&&istarts(ls.name,"ShaderOverride"))||
     (customShaderSection(ls.name)&&customShaderSetting(key)))continue;
  CommandList* target=&ls.pre;CommandList* explicitList=nullptr;std::string k=key;
  if(startsWith(key,"post ")){k=trim(key.substr(5));target=&ls.post;explicitList=&ls.post;}else if(startsWith(key,"pre ")){k=trim(key.substr(4));explicitList=&ls.pre;}
  try{if(!parseLine(ls,scope,line,k,val,raw,explicitList,*target))warning("["+ls.name+"] @ "+line.ns,"无法识别的条目："+line.raw);}
  catch(const ResourceSyntaxError& e){
   const auto where="["+ls.name+"] @ "+line.ns;
   ls.pre.unavailable=ls.post.unavailable=where+" "+line.raw+"："+e.what();
   warning(where,e.what());
  }
  catch(const SyntaxError& e){warning("["+ls.name+"] @ "+line.ns,"语法错误：\""+line.raw+"\"："+e.what());}}
 if(scope.levels.size()!=1)warning("["+ls.name+"]","作用域不平衡");}

inline bool Engine::parseLine(ListSection& ls,Scope& scope,const Line& line,const std::string& key,const std::string& val,const std::string& raw,CommandList* explicitList,CommandList& target){
 const std::string& ns=line.ns;std::string where="["+ls.name+"] "+line.raw;
 // Variable assignment (and local declarations); no "pre"/"post" check applies here, the target list does.
 {std::string l=key.empty()?raw:key;bool local=startsWith(l,"local");
  if(local||(!l.empty()&&l[0]=='$')){
   std::string name=local?trim(l.substr(5)):trim(l);
   if(local){if(l.size()<6||(l[5]!=' '&&l[5]!='\t'))return false;
    if(!validVariableName(name)){warning(where,"局部变量名无效：\""+name+"\"");return true;}
    for(auto& level:scope.levels)if(level.count(name)){warning(where,"局部变量重复声明：\""+name+"\"");return true;}
    if(global(name,ns))diag.add(Diagnostic::Notice,where,"局部变量 \""+name+"\" 遮蔽了同名全局变量");
    ls.locals.emplace_front();ls.locals.front().name=name;scope.levels.front()[name]=&ls.locals.front();if(val.empty())return true;}
   if(startsWith(name,"$pool")&&name.back()==']'){
    if(name.size()>3&&name.compare(name.size()-3,3,"[*]")==0){
     auto* owner=pool(name.substr(1,name.size()-4),ns);
     if(!owner)throw ResourceSyntaxError("批量赋值找不到 Pool",0);
     auto assignment=std::make_shared<PoolWrite>();assignment->pool=owner;assignment->all=true;
     assignment->reset=val=="null";assignment->line=line.raw;
     if(!assignment->reset){assignment->expression=expression(val,ns,&scope,true);}
     hasRuntimeResources=true;target.commands.push_back(assignment);return true;
    }
    auto lhs=expression(name,ns,&scope,true);
    if(lhs.root->kind!=Node::Pool||lhs.root->property!=ResourceProperty::Variable||!lhs.root->rhs)return false;
    auto assignment=std::make_shared<PoolWrite>();
    assignment->pool=pool(lhs.root->slot,"");assignment->index=std::move(lhs.root->rhs);
    assignment->expression=expression(val,ns,&scope,true);assignment->line=line.raw;
    target.commands.push_back(assignment);return true;
   }
   Var* v=resolver(ns,&scope)(name);if(!v)return false;
   if(v->flags&VarLocked){warning(where,"对锁定变量赋值："+name);return true;}
   auto a=std::make_shared<Assign>();a->var=v;a->where=where;a->line=line.raw;a->value=expression(val,ns,&scope,true);target.commands.push_back(a);return true;}}
 // Flow control: if / elif / else if / else / endif (never with an explicit pre/post).
 if(!explicitList){
  auto openIf=[&](size_t prefix,bool elseIf){auto c=std::make_shared<If>();c->elseIf=elseIf;c->where="["+ls.name+"]";c->line=trim(raw);
   size_t p=raw.find_first_not_of(" \t",prefix);c->cond=expression(p==std::string::npos?"":raw.substr(p),ns,&scope,true);return c;};
  if(startsWith(raw,"if ")){auto c=openIf(3,false);scope.levels.emplace_front();add(c,nullptr,nullptr,ls.pre,ls.post);return true;}
  if(startsWith(raw,"elif ")||startsWith(raw,"else if ")){auto c=openIf(startsWith(raw,"elif ")?5:8,true);if(scope.levels.size()>1)scope.levels.front().clear();
   add(std::make_shared<ElsePlaceholder>(),nullptr,nullptr,ls.pre,ls.post);add(c,nullptr,nullptr,ls.pre,ls.post);return true;}
  if(raw=="else"){if(scope.levels.size()>1)scope.levels.front().clear();add(std::make_shared<ElsePlaceholder>(),nullptr,nullptr,ls.pre,ls.post);return true;}
  if(raw=="endif"){
   std::function<bool(CommandList&,bool,bool)> close=[&](CommandList& list,bool post,bool nested)->bool{size_t elsePos=list.commands.size();
    for(size_t k=list.commands.size();k-->0;){if(list.commands[k]->kind()==Kind::Else)elsePos=k;
     auto* c=list.commands[k]->kind()==Kind::If?static_cast<If*>(list.commands[k].get()):nullptr;if(!c||(post?c->postDone:c->preDone))continue;
     CommandList& t=post?c->truePost:c->truePre;CommandList& f=post?c->falsePost:c->falsePre;t.post=f.post=post;t.section=f.section=ls.name;
     t.commands.assign(list.commands.begin()+long(k)+1,list.commands.begin()+long(elsePos));
     if(elsePos!=list.commands.size())f.commands.assign(list.commands.begin()+long(elsePos)+1,list.commands.end());
     list.commands.erase(list.commands.begin()+long(k)+1,list.commands.end());(post?c->postDone:c->preDone)=true;c->nested=nested;
     return c->elseIf?close(list,post,true):true;}
    warning(where,"语句 \"endif\" 缺少对应的 \"if\"");return false;};
   if(close(ls.pre,false,false)&&close(ls.post,true,false)&&scope.levels.size()>1)scope.levels.pop_front();
   return true;}}
 // General commands.
 if(key=="ui_input_rect"){
  auto command=std::make_shared<PointerRegion>();command->line=line.raw;
  size_t start=0;
  for(size_t i=0;i<command->bounds.size();++i){
   const auto comma=val.find(',',start);
   if((comma==val.npos)!=(i+1==command->bounds.size()))return false;
   command->bounds[i]=expression(val.substr(start,comma==val.npos?comma:comma-start),ns,&scope,true);
   if(comma!=val.npos){start=comma+1;}
  }
  add(command,explicitList,&ls.pre,ls.pre,ls.post);return true;
 }
 if(key=="checktextureoverride"){auto c=std::make_shared<CheckOverride>();c->slot=val;c->where=where;c->line=line.raw;c->together=explicitList!=nullptr;
  if(!slotName(val)&&val!="this")return false;
  add(c,explicitList,nullptr,ls.pre,ls.post);return true;}
 if(key=="run"){
  if(startsWith(val,"customshader")||startsWith(val,"builtincustomshader")){auto c=std::make_shared<CustomShaderRun>();c->name=val;c->where=where;c->line=line.raw;
   if(!executeShaderLists){limitation(where,"Android 上不运行自定义着色器（仅记录）");}
   else{c->target=listSection(val,ns);}
   add(c,explicitList,&ls.pre,ls.pre,ls.post);return true;}
  if(startsWith(val,"commandlist")||startsWith(val,"builtincommandlist")){
   auto* local=bySection(lists,val,ns);
   ListSection* t=local?local->get():nullptr;
   if(!t&&!materialCalls.empty()){
    auto material=materialCalls.find(val);
    if(material!=materialCalls.end()){
     auto c=std::make_shared<MaterialCall>();c->fields=material->second;c->line=line.raw;
     c->clearFlags=val=="commandlist\\global\\orfix\\orfix"||val=="commandlist\\global\\orfix\\nnfix"||
                   val=="commandlist\\gimi\\settexture"||val=="commandlist\\gimi\\settextures";
     add(c,explicitList,&ls.pre,ls.pre,ls.post);return true;
    }
   }
   if(!t){t=listSection(val,ns);}
   if(!t&&val=="builtincommandlistunbindallrendertargets"){
    auto c=std::make_shared<UnbindOutputs>();c->where=where;c->line=line.raw;
    hasRuntimeResources=true;
    add(c,explicitList,&ls.pre,ls.pre,ls.post);return true;
   }
   if(!t&&startsWith(val,"builtincommandlist")){auto c=std::make_shared<Unported>();c->where=where;c->what=line.raw;c->line=line.raw;   // defined inside 3DMigoto, not in an INI
    limitation(where,"内置命令列表作用于 D3D 状态，不可用");add(c,explicitList,nullptr,ls.pre,ls.post);return true;}
   if(!t){
    if(!referenceOnly)return false;
    auto c=std::make_shared<Unported>();c->where=where;c->what=line.raw;c->line=line.raw;
    diag.add(Diagnostic::Notice,where,"找不到外部命令列表："+val);
    add(c,explicitList,nullptr,ls.pre,ls.post);return true;
   }
   auto c=std::make_shared<RunList>();c->target=t;c->together=explicitList!=nullptr;c->where=where;c->line=line.raw;add(c,explicitList,nullptr,ls.pre,ls.post);return true;}}
 if(key=="handling"){if(val=="skip"){auto c=std::make_shared<Skip>();c->where=where;c->line=line.raw;add(c,explicitList,&ls.pre,ls.pre,ls.post);return true;}
  if(val=="abort"){auto c=std::make_shared<Abort>();c->where=where;c->line=line.raw;add(c,explicitList,nullptr,ls.pre,ls.post);return true;}}
 if(key=="store"){
  const auto first=val.find(',');
  const auto second=first==val.npos?val.npos:val.find(',',first+1);
  if(second==val.npos)return false;
  auto* variable=resolver(ns,&scope)(trim(val.substr(0,first)));
  auto source=trim(val.substr(first+1,second-first-1));
  if(!variable||(variable->flags&VarLocked)||source.empty())return false;
  if(istarts(source,"resource")){source=resourceKey(source,ns);}
  if(source.empty()||(!istarts(source,"resource")&&!slotName(source)&&source!="this"&&source!="null"))return false;
  auto command=std::make_shared<Store>();
  command->line=line.raw;command->where=where;command->source=std::move(source);command->var=variable;
  command->index=expression(val.substr(second+1),ns,&scope,true);
  hasStoreCommands=true;
  add(command,explicitList,&ls.pre,ls.pre,ls.post);return true;
 }
 if(key=="clear"){
  auto command=std::make_shared<ClearAttachment>();
  auto& op=command->request;
  command->line=line.raw;op.where=where;
  std::array<uint32_t,4> integers{};
  bool depth=false,stencil=false;
  size_t count=0;
  std::istringstream tokens(val);
  for(std::string token;tokens>>token;){
   if(command->target.empty()&&(slotName(token)||istarts(token,"resource")||token=="this"||token=="null"||token=="bb")){
    command->target=std::move(token);continue;
   }
   if(token=="depth"){depth=true;continue;}
   if(token=="stencil"){stencil=true;continue;}
   if(token=="int")continue; // The modifier selects a UAV clear. RTV uses the float values.
   if(count==op.value.size())return false;
   char* end=nullptr;
   if(startsWith(token,"0x")){
    const auto value=std::strtoull(token.c_str(),&end,16);
    if(end!=token.c_str()+token.size()||value>UINT32_MAX)return false;
    integers[count]=uint32_t(value);
    std::memcpy(&op.value[count],&integers[count],sizeof(float));
   }else{
    const auto value=std::strtof(token.c_str(),&end);
    if(end!=token.c_str()+token.size()||!std::isfinite(value))return false;
    op.value[count]=value;
    const auto whole=std::trunc(double(value));
    if(whole>=INT32_MIN&&whole<=UINT32_MAX){integers[count]=uint32_t(int64_t(whole));}
   }
   ++count;
  }
  if(command->target.empty())return false;
  if(istarts(command->target,"resource")){
   command->target=resourceKey(command->target,ns);
   if(command->target.empty())return false;
  }
  op.depthOnly=depth&&!stencil;op.stencilOnly=stencil&&!depth;
  op.stencil=uint8_t(integers[op.stencilOnly?0:1]);
  op.bufferPattern=integers[0];command->depthStencil=depth||stencil;
  for(size_t i=std::max(size_t(1),count);i<op.value.size();++i){op.value[i]=op.value[i-1];}
  hasRuntimeResources=true;
  add(command,explicitList,&ls.pre,ls.pre,ls.post);
  return true;
 }
 if(key=="preset"||key=="exclude_preset"){
  auto* preset=framePreset(val,ns);
  if(!preset)return false;
  auto command=std::make_shared<TriggerPreset>();
  command->preset=preset;command->exclude=key=="exclude_preset";command->line=line.raw;
  add(command,explicitList,&ls.pre,ls.pre,ls.post);
  return true;
 }
 if(key=="reset_per_frame_limits"){
  auto command=std::make_shared<ResetLimit>();command->line=line.raw;command->where=where;
  if(startsWith(val,"resource")){
   if(const auto* def=resourceDefinition(resourceKey(val,ns)))command->target=&def->limit;
  }else if(customShaderSection(val)){
   if(auto* shader=listSection(val,ns))command->target=&shader->limit;
  }
  if(!command->target)limitation(where,"reset_per_frame_limits 找不到目标 "+val);
  add(command,explicitList,&ls.pre,ls.pre,ls.post);return true;
 }
 static const std::set<std::string> unported={"analyse_options","dump","special"};
 if(unported.count(key)||startsWith(key,"commandlist")){auto c=std::make_shared<Unported>();c->where=where;c->what=line.raw;c->line=line.raw;
  limitation(where,key+" 未移植（属于 GPU 或帧分析操作）");add(c,explicitList,&ls.pre,ls.pre,ls.post);return true;}
 static const std::map<std::string,size_t> drawKinds={{"draw",2},{"drawauto",0},{"drawindexed",3},{"drawindexedinstanced",5},{"drawinstanced",4},{"dispatch",3}};
 auto dk=drawKinds.find(key);
 // XXMI requires three arguments here. Discard the incomplete zero-count
 // placeholder with a diagnostic, without rejecting the rest of the file.
 if(key=="drawindexed"&&val=="0"){
  diag.add(Diagnostic::Notice,where,"已忽略缺少起点和基准顶点的零索引绘制");
  return true;
 }
 if(dk!=drawKinds.end()){auto c=std::make_shared<DrawCmd>();c->type=key;c->where=where;c->line=line.raw;
  if(key=="draw"&&val=="from_caller")c->fromCaller=true;else if((key=="draw"||key=="drawindexed"||key=="drawindexedinstanced")&&val=="auto")c->automatic=true;
  else if(dk->second){size_t start=0;for(;;){size_t comma=val.find(',',start);c->args.push_back(expression(val.substr(start,comma==std::string::npos?std::string::npos:comma-start),ns,&scope,true));
    if(comma==std::string::npos)break;
    start=comma+1;}
   if(c->args.size()!=dk->second)return false;}
  if(c->automatic&&key=="draw"){hasAutoVertexDraw=true;}
  add(c,explicitList,&ls.pre,ls.pre,ls.post);return true;}
 if(key=="drawindexedinstancedindirect"||key=="drawinstancedindirect"||key=="dispatchindirect"){
  const auto comma=val.find(',');
  if(comma==val.npos)return false;
  auto source=trim(val.substr(0,comma));
  if(istarts(source,"resource")){source=resourceKey(source,ns);}
  if(source.empty()||(!istarts(source,"resource")&&!slotName(source)&&source!="this")){
   throw ResourceSyntaxError("间接参数需要已声明的 Buffer 或绑定槽位",0);
  }
  auto command=std::make_shared<DrawCmd>();
  command->type=key.substr(0,key.size()-8);
  command->where=where;command->line=line.raw;command->argumentBuffer=std::move(source);
  command->args.push_back(expression(val.substr(comma+1),ns,&scope,true));
  hasRuntimeResources=true;
  add(command,explicitList,&ls.pre,ls.pre,ls.post);return true;
 }
 // Ini params: x = ..., y3 = ...
 {int index;char comp;if(iniParam(key,index,comp)){auto a=std::make_shared<Assign>();a->param=true;a->index=index;a->comp=comp;a->where=where;a->line=line.raw;
   a->value=expression(val,ns,&scope,true);target.commands.push_back(a);return true;}}
 // Resource copy directive: dst = [options] src.
 {bool dstPool=startsWith(key,"pool"),dstResource=istarts(key,"resource")||dstPool;
  const auto prefix=[](const std::string& name){return name.substr(0,name.find('['));};
  const auto shaderRange=[&](const std::string& name){
   if(name.size()<6||name.back()!=']'||name.find('[')==name.npos)return false;
   const auto start=prefix(name);
   return start.size()>=4&&start[2]=='-'&&(start[3]=='t'||start[3]=='u'||start.substr(3)=="cb")&&slotName(start+"0");
  };
  const bool dstSpan=shaderRange(key);
  if(dstResource||dstSpan||slotName(key)||key=="this"){
   static const std::map<std::string,CopyOption> options={{"ref",CopyReference},{"reference",CopyReference},
    {"copy",CopyData},{"copy_desc",CopyDescription},{"copy_description",CopyDescription},{"unless_null",CopyUnlessNull},
    {"no_view_cache",CopyNoViewCache},{"set_viewport",CopySetViewport},{"raw",CopyRawView},{"mono",CopyMono},
    {"resolve_msaa",CopyResolveMsaa},{"stereo",CopyStereo},{"stereo2mono",CopyStereoToMono}};
   auto c=std::make_shared<Bind>();c->where=where;c->line=line.raw;c->ns=ns;c->vulkanCopies=referenceOnly;
   std::string rest=val;
   for(;;){
    const auto space=rest.find_first_of(" \t");const auto option=options.find(rest.substr(0,space));
    if(space==std::string::npos||option==options.end())break;
    c->options|=option->second;
    rest=trim(rest.substr(space+1));
   }
   for(;;){
    const auto suffix=rest.find_last_of(" \t");
    if(suffix==std::string::npos)break;
    const auto option=options.find(rest.substr(suffix+1));
    if(option==options.end())break;
    c->options|=option->second;
    rest=trim(rest.substr(0,suffix));
   }
   auto missingResource=[&](const std::string& resource){
    if(!referenceOnly)return false;
    auto unsupported=std::make_shared<Unported>();unsupported->where=where;unsupported->what=line.raw;unsupported->line=line.raw;
    unsupported->missingLocalVertexRef=startsWith(key,"vb")&&slotName(key)&&resource.find('\\')==resource.npos&&
                                      (c->options==0||c->options==CopyReference);
    diag.add(Diagnostic::Notice,where,"找不到 INI 资源："+resource);
    target.commands.push_back(unsupported);return true;
   };
   const auto parseRange=[&](const std::string& spec,Expression& first,Expression& last){
    size_t colon=spec.npos;int depth=0;
    for(size_t i=0;i<spec.size();++i){
     if(spec[i]=='['){++depth;}
     else if(spec[i]==']'){--depth;}
     else if(spec[i]==':'&&!depth){colon=i;break;}
    }
    if(colon==spec.npos)return false;
    first=expression(spec.substr(0,colon),ns,&scope,true);
    last=expression(spec.substr(colon+1),ns,&scope,true);
    return true;
   };
   const auto poolCopy=[&](PoolCopy::Mode mode,ResourcePool* source,ResourcePool* dest){
    auto op=std::make_shared<PoolCopy>();op->mode=mode;op->source=source;op->destination=dest;op->line=line.raw;
    hasRuntimeResources=true;target.commands.push_back(op);return true;
   };
   if(dstPool&&key.find('[')==key.npos){
    auto* destination=pool(key,ns);
    if(!destination)throw ResourceSyntaxError("找不到目标 Pool",0);
    if(rest=="null")return poolCopy(PoolCopy::Unlink,nullptr,destination);
    if(auto* source=pool(rest,ns)){
     if(c->options&unmappedCopyOptions)throw ResourceSyntaxError("Pool 不支持该资源格式转换选项",0);
     if(c->has(CopyDescription))return poolCopy(PoolCopy::Description,source,destination);
     if(!c->copies())return poolCopy(PoolCopy::Alias,source,destination);
     throw ResourceSyntaxError("Pool 之间仅支持引用及描述复制",0);
    }
    c->dstPool=destination;c->all=true;
   }
   const auto parsePoolTarget=[&](const std::string& name,ResourcePool*& targetPool,Expression& index,Expression& last,bool target){
    const auto open=name.find('[');
    if(open==name.npos||name.back()!=']')return false;
    targetPool=pool(name.substr(0,open),ns);
    if(!targetPool)return false;
    const auto indexText=trim(name.substr(open+1,name.size()-open-2));
    if(indexText=="*"&&target){c->all=true;return true;}
    if(parseRange(indexText,index,last))return true;
    if(targetPool->mode==ResourcePool::Static){
     char* end=nullptr;std::strtof(indexText.c_str(),&end);
     if(end==indexText.c_str()||*end)return false;
    }
    index=expression(indexText,ns,&scope,true);
    return true;
   };
   if(dstPool){
    if(!c->dstPool&&!parsePoolTarget(key,c->dstPool,c->dstIndex,c->dstLast,true))throw ResourceSyntaxError("Pool 目标或索引无效",0);
    if(c->all&&rest=="null")return poolCopy(PoolCopy::Clear,nullptr,c->dstPool);
    c->dst=c->dstPool->definition.name;c->dstResource=true;
   }else if(dstResource){c->dst=resourceKey(key,ns);c->dstResource=true;if(c->dst.empty())return missingResource(key);}
   else if(dstSpan){
    c->dst=prefix(key);
    if(!parseRange(key.substr(c->dst.size()+1,key.size()-c->dst.size()-2),c->dstIndex,c->dstLast))return false;
   }else{c->dst=key;}
   const bool srcSpan=shaderRange(rest);
   if(rest=="null"||slotName(rest)||rest=="this")c->src=rest;
   else if(istarts(rest,"resource")){c->src=resourceKey(rest,ns);if(c->src.empty())return missingResource(rest);}
   else if(startsWith(rest,"pool")){
    if(!parsePoolTarget(rest,c->srcPool,c->srcIndex,c->srcLast,false))throw ResourceSyntaxError("Pool 来源或索引无效",0);
    c->src=c->srcPool->definition.name;
   }
   else if(srcSpan){
    c->src=prefix(rest);
    if(!parseRange(rest.substr(c->src.size()+1,rest.size()-c->src.size()-2),c->srcIndex,c->srcLast))return false;
   }else return false;
   c->inferCopyType();
   if(dstSpan||srcSpan||c->dstLast.root||c->srcLast.root){
    const bool bind=dstSpan&&((c->srcLast.root&&c->srcPool)||(!c->srcPool&&(rest=="null"||istarts(rest,"resource"))));
    const bool fetch=srcSpan&&c->dstLast.root&&c->dstPool;
    if(!(bind||fetch)||c->all)throw ResourceSyntaxError("Shader 槽范围与 Pool 范围必须成对且具有明确边界",0);
    hasRuntimeResources=true;
   }
   if(outputSlot(c->dst)||outputSlot(c->src)||backBufferSlot(c->src)||c->copies()||startsWith(c->dst,"cs-u")||c->dstPool||c->srcPool){hasRuntimeResources=true;}
   if(referenceOnly&&dstResource&&!c->dstPool){
    const auto plainSource=c->plainCopy()&&resources.count(c->src)?c->src:std::string{};
    const auto [entry,inserted]=copySources.try_emplace(c->dst,plainSource);
    if(!inserted&&entry->second!=plainSource){entry->second.clear();}
   }
   target.commands.push_back(c);return true;}}
 return false;}

inline void Engine::parseTextureOverride(const Section& s,ListSection& ls){
 std::map<std::string,std::string> kv;for(auto& l:s.lines)if(l.hasEquals&&overrideKeys().count(lower(l.key))){std::string k=lower(l.key);
  if(kv.count(k))warning("["+s.name+"]","非命令列表键重复："+k);else kv[k]=lower(l.val);}
 const bool hashed=kv.count("hash");
 TextureOverride t;t.list=&ls;t.name=s.name;
 if(hashed){t.hash=uint32_t(std::strtoul(kv["hash"].c_str(),nullptr,16));}
 if(auto gpu=kv.find("match_vulkan");gpu!=kv.end()){t.vulkanMatch=trim(gpu->second);}
 if(kv.count("match_priority"))t.priority=std::atoi(kv["match_priority"].c_str());
 if(kv.count("filter_index")){bool ok;float f=staticValue(kv["filter_index"],s.ns,"["+s.name+"] filter_index",ok);if(ok)t.filterIndex=f;}
 for(const char* m:{"first_vertex","first_index","first_instance","vertex_count","index_count","instance_count"}){auto it=kv.find(std::string("match_")+m);if(it==kv.end())continue;
  const auto value=fuzzyNumber(it->second);
  if(!value){limitation("["+s.name+"]","match_"+std::string(m)+" = "+it->second+"：不支持该字段表达式");return;}
  t.match[m]=*value;t.drawMatch=true;}
 if(hashed){overrides[t.hash].push_back(std::move(t));return;}
 if(!referenceOnly){limitation(s.name,"无 hash 的匹配需要 Vulkan 资源描述");return;}
 auto type=kv["match_type"];
 if(startsWith(type,"d3d11_resource_dimension_")){type.erase(0,25);}
 auto& desc=t.description;
 const auto bind=kv.count("match_bind_flags")?kv.at("match_bind_flags"):std::string{};
 const bool bufferOnly=bind.find("index_buffer")!=bind.npos||bind.find("vertex_buffer")!=bind.npos||
                       bind.find("constant_buffer")!=bind.npos;
 if(type=="buffer"||(type.empty()&&(kv.count("match_byte_width")||kv.count("match_stride")||bufferOnly))){desc.dimensions=0;}
 else if(type=="texture1d"){desc.dimensions=1;}
 else if(type=="texture2d"){desc.dimensions=2;}
 else if(type=="texture3d"){desc.dimensions=3;}
 else if(type.empty()){desc.dimensions=4;}
 else{limitation(s.name,"无法验证 Vulkan 资源类型 "+type);return;}
 const auto flags=[&](std::string_view value,bool misc=false){
  // Unsigned names require an exact match, including the absence of
  // additional bind capabilities. Unknown storage usage never proves that.
  constexpr std::pair<std::string_view,uint32_t> named[]={
   {"vertex_buffer",0x01},{"index_buffer",0x02},{"constant_buffer",0x04},
   {"shader_resource",0x08},{"render_target",0x20},{"depth_stencil",0x40},
   {"buffer_structured",0x40},{"buffer_allow_raw_views",0x20}
  };
  const uint32_t known=misc?0x60:desc.dimensions?0xe8:0x8f;
  auto& want=misc?desc.miscFlags:desc.bindFlags;
  auto& maskBits=misc?desc.miscMask:desc.bindMask;
  if(value.substr(0,2)=="0x"){
   const auto slash=value.find('/');
   if(slash==value.npos){
    const auto bits=descriptorNumber(value.substr(2),16);
    if(misc||!bits||(*bits&~known))return false;
    want=*bits;maskBits=known;return true;
   }
   auto mask=trim(std::string(value.substr(slash+1)));
   const auto bits=descriptorNumber(trim(std::string(value.substr(2,slash-2))),16);
   const auto masked=startsWith(mask,"0x")?descriptorNumber(mask.substr(2),16):std::nullopt;
   if(!bits||!masked||!*masked||(*masked&~known)||(*bits&~*masked))return false;
   want=*bits;maskBits=*masked;return true;
  }
  std::istringstream input{std::string(value)};
  std::string token;bool masked=false;
  while(input>>token){
   const bool sign=token.front()=='+'||token.front()=='-';
   const bool clear=token.front()=='-';masked|=sign;
   auto name=std::string_view(token).substr(sign);
   if(!misc&&name.substr(0,11)=="d3d11_bind_"){name.remove_prefix(11);}
   if(misc&&name.substr(0,20)=="d3d11_resource_misc_"){name.remove_prefix(20);}
   if(misc!=(name=="buffer_structured"||name=="buffer_allow_raw_views"))return false;
   const auto flag=std::find_if(std::begin(named),std::end(named),[&](const auto& n){return n.first==name;});
   if(flag==std::end(named)||!(flag->second&known)||(maskBits&flag->second))return false;
   maskBits|=flag->second;
   if(!clear){want|=flag->second;}
  }
  if(!masked&&!misc&&maskBits){maskBits=known;return true;}
  return masked&&maskBits;
 };
 const std::map<std::string_view,DescriptionField> fields={{"match_width",DescWidth},{"match_height",DescHeight},
  {"match_depth",DescDepth},{"match_array",DescLayers},{"match_mips",DescMips},{"match_msaa",DescSamples},
  {"match_byte_width",DescBytes},{"match_stride",DescStride}};
 for(const auto& [key,value]:kv){
  if(!startsWith(key,"match_")||key=="match_type"||key=="match_priority"||t.match.count(key.substr(6)))continue;
  if(key=="match_format"&&desc.dimensions){
   if(const auto format=resourceFormat(value)){desc.format=*format;continue;}
  }else if(key=="match_bind_flags"&&flags(value)){continue;}
  else if(key=="match_misc_flags"&&!desc.dimensions&&flags(value,true)){continue;}
  else if(!desc.dimensions&&((key=="match_usage"&&(value=="default"||value=="d3d11_usage_default"||value=="0"))||
          (key=="match_cpu_access_flags"&&(value=="0"||value=="0x0")))){
   // Only declared GPU-only resources have a known DEFAULT / no-CPU-access equivalent.
   desc.managedOnly=true;continue;
  }else if(key=="match_msaa_quality"&&desc.dimensions){
   if(auto test=fuzzyNumber(value)){desc.quality=*test;continue;}
  }else if(const auto field=fields.find(key);field!=fields.end()&&
          ((field->second<DescBytes)==bool(desc.dimensions))){
   if(const auto match=descriptionPredicate(value)){desc.fields[field->second]=*match;continue;}
  }
  limitation(s.name,"无法验证 Vulkan 资源描述条件 "+key+" = "+value);return;
 }
 const auto& anchor=desc.fields[desc.dimensions?DescWidth:DescBytes];
 if(anchor&&anchor->first<0&&anchor->cmp.op==FuzzyNumber::Eq&&anchor->cmp.value){
  auto& index=desc.dimensions?sampledOverrides:bufferOverrides;
  index[anchor->cmp.value].push_back(std::move(t));return;
 }
 if(desc.format){formatOverrides[desc.format].push_back(std::move(t));return;}
 const auto& secondary=desc.fields[desc.dimensions?DescHeight:DescStride];
 if(secondary&&secondary->first<0&&secondary->cmp.op==FuzzyNumber::Eq&&secondary->cmp.value){
  auto& index=desc.dimensions?heightOverrides:strideOverrides;
  index[secondary->cmp.value].push_back(std::move(t));return;
 }
 if(!desc.dimensions&&desc.bindMask==0x8f&&desc.bindFlags){
  bufferBindOverrides[desc.bindFlags].push_back(std::move(t));return;
 }
 limitation(s.name,"无 hash 规则需要可索引的宽度、高度、格式、Buffer 字节数、已知结构步长或精确绑定用途");
}

inline void Engine::parsePool(const Section& s){
 ResourcePool entry;
 auto& definition=entry.definition;
 definition.name=lower(s.name);definition.ns=s.ns;definition.path=s.path;
 std::map<std::string,std::string> options;
 for(const auto& line:s.lines){
  if(!line.hasEquals)continue;
  const auto key=lower(line.key);
  auto& fields=startsWith(key,"pool_")?options:definition.values;
  fields.emplace(key,line.val);
 }
 const auto get=[&](const char* name,std::string fallback){
  const auto it=options.find(name);
  return it==options.end()?fallback:lower(trim(it->second));
 };
 const auto number=[&](const char* name,const char* fallback){
  const auto value=get(name,fallback);
  int out=-1;
  const auto parsed=std::from_chars(value.data(),value.data()+value.size(),out);
  return parsed.ec==std::errc{}&&parsed.ptr==value.data()+value.size()?out:-1;
 };
 const auto flag=[&](const char* name,bool fallback){
  const auto value=get(name,fallback?"1":"0");
  return value=="1"||value=="true"||value=="yes"||value=="on";
 };
 const auto size=number("pool_size","1");
 const auto mode=get("pool_index_type","ring");
 if(size<1||size>4096){limitation(s.name,"Vulkan Pool 大小需在 1 到 4096 之间");return;}
 if(mode=="static"){entry.mode=ResourcePool::Static;}
 else if(mode=="fifo"){entry.mode=ResourcePool::Fifo;}
 else if(mode=="spatial"){entry.mode=ResourcePool::Spatial;entry.radius=uint32_t(std::max(1,number("pool_spatial_radius","1")));}
 else if(mode!="ring"){limitation(s.name,"未支持的 Pool 索引类型 "+mode);return;}
 const auto expiration=number("pool_expiration_timeout_frames","-1");
 if(expiration>=0){entry.expiration=uint64_t(expiration);}
 entry.resetOnExpiration=flag("pool_expiration_reset_elements",true);
 entry.refreshOnRead=flag("pool_expiration_refresh_on_read",false);
 entry.allocateOnRead=flag("pool_allocate_slot_on_missing",false);
 entry.resetOnTypeChange=flag("pool_element_type_switch_reset",true);
 entry.persist=mode=="ring"&&flag("pool_persist_variables",false);
 entry.defaultValue=std::strtof(get("pool_variable_default_value","0").c_str(),nullptr);
 definition.buffer=bufferDeclaration(definition);
 definition.attachmentFormat=attachmentFormat(definition);
 if(!definition.values.empty()&&!definition.buffer&&definition.attachmentFormat.empty()){
  limitation(s.name,"Pool 资源模板需要 Vulkan Buffer 或附件声明");return;
 }
 entry.state.size=size_t(size);entry.state.elements.resize(entry.state.size);
 static std::atomic<uint32_t> nextIdentity{1};
 entry.identity=nextIdentity.fetch_add(1,std::memory_order_relaxed);
 const auto name=definition.name;
 pools.emplace(name,std::make_shared<ResourcePool>(std::move(entry)));
}

inline void Engine::parsePresetSettings(Preset& p,const Section& s,const std::string& condition,const std::string& run){
 const auto where="["+s.name+"]";
 if(!condition.empty()){
  // Reporting must not evaluate random(), resource lookups or commands a second time.
  // Only inspect plain variable comparisons and Boolean operators at the input boundary.
  p.inspectable=true;
  for(size_t i=0;i<condition.size();){
   const auto ch=condition[i++];
   if(ch=='$'){
    while(i<condition.size()&&(std::isalnum(static_cast<unsigned char>(condition[i]))||condition[i]=='_'||condition[i]=='\\'))++i;
   }else if(std::string_view(" \t0123456789.()!<>=&|+-").find(ch)==std::string_view::npos){p.inspectable=false;break;}
  }
  try{p.condition=expression(condition,s.ns,nullptr,false);p.conditional=true;}
  catch(const SyntaxError& e){warning(where,"无效的 condition = \""+condition+"\"："+e.what());}
 }
 if(run.empty())return;
 const auto name=lower(trim(run));
 auto* target=listSection(name,s.ns);
 if(!target){warning(where,"无效的 run=\""+run+"\"");return;}
 p.run=std::make_unique<ListSection>();p.run->name=s.name+" run";
 auto command=std::make_shared<RunList>();command->target=target;command->where=where+" run = "+name;
 add(command,nullptr,nullptr,p.run->pre,p.run->post);p.run->post.post=true;
}

inline void Engine::parsePreset(const Section& s,FramePreset& preset){
 auto& p=preset.settings;
 std::set<std::string> seen;
 std::string condition,run;
 const auto where="["+s.name+"]";
 for(const auto& line:s.lines){
  if(!line.hasEquals)continue;
  const auto key=lower(line.key),value=trim(line.val);
  if(!seen.insert(key).second)continue;
  if(key=="condition"){condition=value;continue;}
  if(key=="run"){run=value;continue;}
  if(key=="transition_type"){p.cosine=lower(value)=="cosine";continue;}
  if(key=="release_transition_type"){p.releaseCosine=lower(value)=="cosine";continue;}
  if(key=="transition"||key=="release_transition"||key=="unique_triggers_required"){
   int number=0;
   const auto parsed=std::from_chars(value.data(),value.data()+value.size(),number);
   if(parsed.ec!=std::errc{}||parsed.ptr!=value.data()+value.size()){
    bool ok;
    const double scalar=staticValue(value,s.ns,where+" "+key,ok);
    number=ok&&std::isfinite(scalar)&&scalar>=0&&scalar<=INT_MAX?int(scalar):-1;
   }
   if(number<0){warning(where,"无效的 "+key);continue;}
   if(key=="transition"){p.transition=number;}
   else if(key=="release_transition"){p.releaseTransition=number;}
   else{preset.required=unsigned(number);}
   continue;
  }
  int index;char lane;
  const bool param=iniParam(key,index,lane);
  if(!param&&(key.empty()||key[0]!='$'))continue;
  bool ok;
  const float scalar=staticValue(value,s.ns,where+" "+key,ok);
  if(!ok)continue;
  if(param){p.params[{index,lane}]=scalar;}
  else if(auto* var=global(key,s.ns);var&&!(var->flags&VarLocked)){p.vars[var]=scalar;}
  else{warning(where,"未知或已锁定的变量 "+key);}
 }
 parsePresetSettings(p,s,condition,run);
}

inline void Engine::parseKey(const Section& s){
 KeySection k;k.name=s.name;k.ns=s.ns;k.path=s.path;std::map<std::string,std::string> first;std::vector<std::pair<std::string,std::string>> vars;
 for(auto& l:s.lines){if(!l.hasEquals)continue;std::string key=lower(l.key);
  if(key=="key")k.keys.push_back(l.val);else if(key=="back")k.backs.push_back(l.val);
  else{int i;char c;bool var=!key.empty()&&key[0]=='$',param=iniParam(key,i,c);
   if(var||param){bool seen=false;for(auto& v:vars)seen=seen||v.first==key;if(seen)warning("["+s.name+"]","键重复："+key);else vars.push_back({key,l.val});}   // the first one counts
   else if(!first.count(key))first[key]=l.val;}}
 if(k.keys.empty()&&k.backs.empty()){warning("["+s.name+"]","缺少 Key=");return;}
 k.type=first.count("type")?lower(first["type"]):"activate";
 if(k.type!="activate"&&k.type!="hold"&&k.type!="toggle"&&k.type!="cycle"){warning("["+s.name+"]","未知的按键类型 "+k.type);k.type="activate";}
 k.delay=first.count("delay")?std::atoi(first["delay"].c_str()):0;k.releaseDelay=first.count("release_delay")?std::atoi(first["release_delay"].c_str()):0;
 k.forward.chords=keyChords(k.keys);k.back.chords=keyChords(k.backs);
 auto lookupVar=[&](const std::string& name,const std::string& ns)->Var*{Var* v=global(lower(name),ns);if(!v||(v->flags&VarLocked)){warning("["+s.name+"]","未知或已锁定的变量 "+name);return nullptr;}return v;};
 auto get=[&](const char* key){auto it=first.find(key);return it==first.end()?std::string():it->second;};
 if(k.type!="cycle"){Preset p;
  for(auto& v:vars){bool ok;float f=staticValue(lower(v.second),k.ns,"["+s.name+"] "+v.first,ok);if(!ok)continue;int i;char c;
   if(iniParam(v.first,i,c))p.params[{i,c}]=f;else if(Var* var=lookupVar(v.first,k.ns))p.vars[var]=f;}
  p.transition=std::atoi(get("transition").c_str());p.releaseTransition=std::atoi(get("release_transition").c_str());
  p.cosine=lower(get("transition_type"))=="cosine";p.releaseCosine=lower(get("release_transition_type"))=="cosine";
  parsePresetSettings(p,s,get("condition"),get("run"));k.presets.push_back(std::move(p));}
 else{k.wrap=get("wrap").empty()?true:(lower(get("wrap"))!="0"&&lower(get("wrap"))!="false"&&lower(get("wrap"))!="no"&&lower(get("wrap"))!="off");
  k.smart=get("smart").empty()?true:(lower(get("smart"))!="0"&&lower(get("smart"))!="false"&&lower(get("smart"))!="no"&&lower(get("smart"))!="off");
  auto split=[](const std::string& t){std::vector<std::string> out;if(t.empty())return out;size_t start=0;for(;;){size_t c=t.find(',',start);out.push_back(trim(t.substr(start,c==std::string::npos?std::string::npos:c-start)," "));if(c==std::string::npos)break;start=c+1;}return out;};
  std::vector<std::pair<std::string,std::vector<std::string>>> columns;for(auto& v:vars)columns.push_back({v.first,split(v.second)});
  auto tr=split(get("transition")),rtr=split(get("release_transition")),tt=split(get("transition_type")),rtt=split(get("release_transition_type")),cond=split(get("condition")),run=split(get("run"));
  k.singleGuard=cond.size()==1&&!cond.front().empty()&&run.empty();
  size_t n=0;for(auto& c:columns)n=std::max(n,c.second.size());for(auto* c:{&tr,&rtr,&tt,&rtt,&cond,&run})n=std::max(n,c->size());
  // XXMI KeyOverrideCycleParam::next retains its current cell when another column
  // advances past the end. An explicit empty cell still clears that column.
  auto at=[](const std::vector<std::string>& c,size_t i){return c.empty()?std::string():c[std::min(i,c.size()-1)];};
  for(size_t i=0;i<n;i++){Preset p;
   for(auto& c:columns){std::string cell=at(c.second,i);if(cell.empty())continue;char* end=nullptr;float f=std::strtof(cell.c_str(),&end);if(end==cell.c_str())continue;   // sscanf("%f"): a blank entry leaves it alone
    int pi;char pc;if(iniParam(c.first,pi,pc))p.params[{pi,pc}]=f;else if(Var* var=lookupVar(c.first,k.ns))p.vars[var]=f;}
   p.transition=std::atoi(at(tr,i).c_str());p.releaseTransition=std::atoi(at(rtr,i).c_str());p.cosine=lower(at(tt,i))=="cosine";p.releaseCosine=lower(at(rtt,i))=="cosine";
   parsePresetSettings(p,s,at(cond,i),at(run,i));k.presets.push_back(std::move(p));}}
 keys.push_back(std::move(k));}

inline void Engine::readSections(const std::vector<IniFile>& files){
 ini.diag=&diag;
 for(const auto& file:files){
  ini.add(file,[this](const std::string& cond,const std::string& ns){bool ok;float v=staticValue(lower(cond),ns,"include 条件",ok);return ok&&v!=0;});
 }
}
inline void Engine::load(const std::vector<IniFile>& files,LoadMode mode){
 const bool vulkanShaders=mode==LoadMode::Vulkan;
 executeShaderLists=mode!=LoadMode::Legacy;
 referenceOnly=vulkanShaders;
 readSections(files);
 std::set<std::string> libraryPaths,regexNamespaces,offsetPaths;
 for(const auto& file:files)if(file.library&&file.offsetLifecycle)offsetPaths.insert(file.path);
 if(vulkanShaders){for(const auto& file:files){if(file.library){libraryPaths.insert(file.path);}}}
 std::vector<Line> constants;parseConstantsGlobals(constants);
 const auto parseLimit=[&](FrameLimit& limit,const std::string& value){
  const auto count=descriptorNumber(trim(value));
  limit.invalid=!count;limit.maximum=count.value_or(0);
  hasFrameLimits|=limit.invalid||limit.maximum!=0;
 };
 // Every command list section exists before any is parsed, so a run may name one defined later.
 for(auto& kv:ini.sections){const Section& s=kv.second;if(!isCommandListSection(s.name)||
  (!vulkanShaders&&istarts(s.name,"ShaderOverride"))||(!executeShaderLists&&customShaderSection(s.name))||istarts(s.name,"ShaderRegex")||istarts(s.name,"Clear"))continue;
  auto ls=std::make_unique<ListSection>();ls->name=s.name;ls->ns=s.ns;
  if(customShaderSection(s.name))for(const auto& l:s.lines)if(l.hasEquals&&lower(l.key)=="max_executions_per_frame"){parseLimit(ls->limit,l.val);break;}
  lists[kv.first]=std::move(ls);}
 for(const auto& file:files)if(file.texFxLifecycle){
  const auto projected=[&](const char* name)->ListSection*{
   const auto* section=ini.find(name);
   return section&&section->path==file.path?listSection(name,""):nullptr;
  };
  texFxDrawLists={projected("CommandList\\TexFx\\GIBoxMaterialDraw"),projected("CommandList\\TexFx\\GIBoxOutlineDraw")};
  texFxDrawCleanup=projected("CommandList\\TexFx\\GIBoxEndDraw");
  if(auto* capture=projected("CommandList\\TexFx\\GIBoxCaptureTransparency")){capture->pre.captureTexFxDraw=true;}
  texFxOutlineOverride=global("$outline_mode_supercide","TexFx");
  texFxTransparency={global("$gibox_transparency","TexFx"),global("$back_render","TexFx"),
                     global("$back_render_supercide","TexFx")};
 }
 for(auto& kv:ini.sections){const Section& s=kv.second;
  if(istarts(s.name,"Resource")){ResourceDef r;r.name=s.name;r.ns=s.ns;r.path=s.path;const char* p=sectionPrefix(s.name);
   r.shortName=s.ns.empty()?s.name:std::string(p)+s.name.substr(std::string(p).size()+s.ns.size()+2);
   for(auto& l:s.lines)if(l.hasEquals&&!r.values.count(lower(l.key)))r.values[lower(l.key)]=l.val;
   if(auto it=r.values.find("max_copies_per_frame");it!=r.values.end()){parseLimit(r.limit,it->second);r.values.erase(it);}
   if(vulkanShaders){r.buffer=bufferDeclaration(r);r.attachmentFormat=attachmentFormat(r);hasRuntimeResources|=bool(r.buffer);}
   resources[kv.first]=std::move(r);}
  else if(istarts(s.name,"ShaderRegex")&&libraryPaths.count(s.path)){
   // Audited Offset lists use native VS patches. Their D3D patterns must
   // neither be parsed as expressions nor fall through to the legacy error.
   if(offsetPaths.count(s.path))continue;
   const auto name=lower(s.name);
   if(name.find(".pattern.replace")!=name.npos&&regexNamespaces.insert(lower(s.ns)).second){
    diag.add(Diagnostic::Notice,s.ns,"公共组件依赖 D3D ShaderRegex，当前没有等价 Vulkan 着色器修改");
   }
  }
  else if((!vulkanShaders&&istarts(s.name,"ShaderOverride"))||istarts(s.name,"ShaderRegex"))limitation("["+s.name+"]","着色器覆盖需要游戏的 D3D 着色器，Android 上不运行");
  else if(istarts(s.name,"Preset")){parsePreset(s,framePresets[kv.first]);}
  else if(istarts(s.name,"Pool")){parsePool(s);}}
 for(const auto& call:materialCalls)for(const auto& [field,source]:call.second){
  if(!startsWith(source,"resource"))continue;
  materialResources.insert(source);
  if(!resources.count(source)){ResourceDef r;r.name=source;resources.emplace(source,std::move(r));}
 }
 for(auto& kv:lists){ListSection& ls=*kv.second;const Section* s=ini.find(ls.name);
  const auto name=lower(ls.name);
  if(name=="constants"||name=="present"){
   const auto& lines=name=="constants"?constants:s->lines;
   if(regexNamespaces.empty()){parseList(ls,lines,{});}
   else{
    std::vector<Line> active;
    for(const auto& line:lines){
     if(!libraryPaths.count(line.file)||!regexNamespaces.count(lower(line.ns))){active.push_back(line);}
    }
    parseList(ls,active,{});
   }
   continue;
  }
  bool texture=istarts(ls.name,"TextureOverride"),shader=vulkanShaders&&istarts(ls.name,"ShaderOverride");
  const auto before=diag.list.size();
  parseList(ls,s->lines,texture||shader?overrideKeys():std::set<std::string>());
  if(texture)parseTextureOverride(*s,ls);
  if(executeShaderLists&&customShaderSection(s->name)&&diag.list.size()>before){
   const auto problem=std::find_if(diag.list.begin()+before,diag.list.end(),[](const auto& item){return item.level!=Diagnostic::Notice;});
   if(problem!=diag.list.end()){ls.pre.unavailable=ls.post.unavailable=problem->where+"："+problem->message;}
  }
  if(libraryPaths.count(s->path)){
   const auto problem=std::find_if(diag.list.begin()+before,diag.list.end(),[](const auto& item){return item.level!=Diagnostic::Notice;});
   if(problem!=diag.list.end()){
    const auto reason=problem->where+"："+problem->message;
    ls.pre.unavailable=ls.post.unavailable=reason;
    for(auto it=diag.list.begin()+before;it!=diag.list.end();++it){it->level=Diagnostic::Notice;}
   }
   if(regexNamespaces.count(lower(s->ns))){
    ls.pre.unavailable=ls.post.unavailable="["+s->name+"]：公共组件需要 D3D ShaderRegex";
   }
  }
 }
 // Packed material calls and the reflected GIMI API bypass the D3D shader
 // switch. Keep only the installed Clear list's two global zero assignments.
 materialResets.clear();
 if(const auto* clear=listSection("commandlist\\global\\orfix\\clear","")){
  for(const auto& op:clear->pre.commands){
   if(op->kind()!=Kind::Assign)continue;
   const auto& a=static_cast<const Assign&>(*op);
   if(!a.param&&a.var&&a.value.root&&a.value.root->kind==Node::Value&&a.value.root->value==0&&
      (a.var->name=="$\\global\\orfix\\gamingactive"||a.var->name=="$\\global\\orfix\\traveleractive"))materialResets.push_back(op);
  }
 }
 for(auto* rules:{&overrides,&sampledOverrides,&heightOverrides,&formatOverrides,&bufferOverrides,&strideOverrides,&bufferBindOverrides})for(auto& kv:*rules){
  std::stable_sort(kv.second.begin(),kv.second.end(),[](const TextureOverride& a,const TextureOverride& b){return std::tie(a.priority,a.name)<std::tie(b.priority,b.name);});
 }
 if(!libraryPaths.empty())if(const auto* present=ini.find("present")){
  // A library that only publishes observations can still update when another library's GPU work cannot be recorded.
  for(size_t start=0;start<present->lines.size();){
   const auto& first=present->lines[start];
   size_t end=start+1;
   while(end<present->lines.size()&&present->lines[end].file==first.file){++end;}
   if(libraryPaths.count(first.file)&&!regexNamespaces.count(lower(first.ns))){
    auto group=std::make_unique<ListSection>();
    group->name="Present";group->ns=first.ns;
    const auto diagnosticStart=diag.list.size();
    parseList(*group,{present->lines.begin()+start,present->lines.begin()+end},{});
    const bool parsed=std::none_of(diag.list.begin()+diagnosticStart,diag.list.end(),[](const auto& item){
     return item.level!=Diagnostic::Notice;
    });
    diag.list.resize(diagnosticStart);
    if(parsed&&observationCommands(*group)&&!group->pre.commands.empty()){publicCpuPresent.push_back(std::move(group));}
   }
   start=end;
  }
 }
 for(auto* section:ini.withPrefix("Key")){
  const auto first=diag.list.size(),keyCount=keys.size();
  parseKey(*section);
  if(!libraryPaths.count(section->path))continue;
  if(keys.size()!=keyCount)keys.back().library=true;
  // Public libraries can include PC-only hotkeys. Keep their unrelated commands and resources available.
  const auto diagnostics=diag.list.begin()+first;
  if(std::any_of(diagnostics,diag.list.end(),[](const auto& item){return item.level!=Diagnostic::Notice;})){
   keys.resize(keyCount);
   for(auto it=diagnostics;it!=diag.list.end();++it){it->level=Diagnostic::Notice;}
  }
 }}

inline void Engine::start(const std::map<std::string,float>& persisted){
 appSeq=0;sampleKeyGuards=false;traceKeyGuard=false;blockedGuard.clear();
 for(auto& key:keys)key.available=-1;
 if(hasFrameLimits){
  for(auto& row:lists)row.second->limit.used=0;
  for(auto& row:resources)row.second.limit.used=0;
 }
 releasePublicOverrides();
 for(auto& key:keys)for(auto& preset:key.presets){preset.active=false;}
 for(auto& kv:globals)kv.second.value=initial[kv.first];
 resetFramePresets();
 varTransitions.clear();paramTransitions.clear();globalSaves.clear();globalParamSaves.clear();
 auto it=lists.find("constants");RunState pre(*this);pre.bindings=&contextBindings;if(it!=lists.end())runList(it->second->pre,pre);
 for(auto& p:persisted){auto g=globals.find(p.first);if(g!=globals.end()&&(g->second.flags&VarPersist)){note(Event::Assign,"persisted",p.first,g->second.value,p.second);g->second.value=p.second;}}
 for(auto& [name,entry]:pools){auto& pool=*entry;if(!pool.persist)continue;
  for(size_t i=0;i<pool.state.size;++i){
   const auto found=persisted.find(pool.variableKey(i));
   if(found!=persisted.end()){
    auto& item=pool.state.elements[i];item.variable=found->second;item.variableWritten=item.saveVariable=true;
   }
  }
 }
 persistDirty=false;   // upstream: [Constants] pre does not make the user config dirty
 RunState post(*this);post.post=true;post.bindings=&contextBindings;if(it!=lists.end())runList(it->second->post,post);}

inline bool Engine::activate(const std::string& name,Preset& p,bool hold){
 if(p.conditional){RunState s(*this);s.bindings=&contextBindings;if(p.condition(s)==0){note(Event::Key,name,"condition not met");return false;}}
 note(Event::Key,name,hold?"activate (hold)":"activate");
 if(hold){p.active=true;for(auto& v:p.vars){float val=currentOrTarget(v.first);p.saved[v.first]=val;auto& g=variableScope(v.first).globalSaves[v.first];if(!g.refcount)g.save=val;g.refcount++;}
  for(auto& v:p.params){float val=currentOrTarget(v.first);p.savedParams[v.first]=val;auto& g=globalParamSaves[v.first];if(!g.refcount)g.save=val;g.refcount++;}}
 schedule(p.vars,p.params,p.transition,p.cosine);
 if(p.run){RunState s(*this);s.bindings=&contextBindings;runList(p.run->pre,s);if(!hold)pendingPost.push_back(&p.run->post);}
 return true;
}

inline void Engine::deactivate(Preset& p){
 if(!p.active)return;
 p.active=false;note(Event::Key,"","deactivate");
 for(const auto& v:p.vars){restoreVariable(p,v.first);}
 for(auto it=globalParamSaves.begin();it!=globalParamSaves.end();){if(p.params.count(it->first)){if(--it->second.refcount==0){p.savedParams[it->first]=it->second.save;it=globalParamSaves.erase(it);continue;}}++it;}
 schedule(p.saved,p.savedParams,p.releaseTransition,p.releaseCosine);
 if(p.run){RunState s(*this);s.post=true;s.bindings=&contextBindings;runList(p.run->post,s);}}

inline void Engine::releasePublicOverrides(){
 if(!publicScope)return;
 const auto release=[&](Preset& p){
  if(!p.active)return;
  p.active=false;
  for(const auto& [var,value]:p.vars){
   (void)value;
   if(&variableScope(var)!=publicScope.get())continue;
   restoreVariable(p,var);
   scheduleVariable(var,p.saved.at(var),p.releaseTransition,p.releaseCosine);
  }
 };
 for(auto& key:keys)for(auto& preset:key.presets){release(preset);}
 for(auto& [name,preset]:framePresets){(void)name;release(preset.settings);}
}

inline void Engine::frame(double seconds,bool preHandled){
 if(!preHandled){beginFrame(seconds);}
 advanceFrame();
 finishFrame();
}
inline void Engine::setFrameTime(double seconds){
 frameTime=float(seconds-nowSeconds);nowSeconds=seconds;if(frameTime>0)fps=1.0f/frameTime;
 if(publicScope&&publicScope->nowSeconds==seconds){
  frameTime=publicScope->frameTime;fps=publicScope->fps;frameNumber=publicScope->frameNumber;
 }
}
inline void Engine::beginFrame(double seconds){
 setFrameTime(seconds);
 auto present=lists.find("present");
 RunState s(*this);s.bindings=&contextBindings;if(present!=lists.end())runList(present->second->pre,s);
}
inline DrawResult Engine::planPresentPre(const DrawInfo& context,DrawUndo& undo){
 DrawResult result;
 const auto present=lists.find("present");
 if(present==lists.end())return result;
 undo.begin(*this);
 result.bindings=context.bindings;
 RunState state(*this);
 state.draw=&context;state.result=&result;state.bindings=&result.bindings;state.undo=&undo;
 runList(present->second->pre,state);
 result.preDraws=result.draws.size();
 return result;
}
inline DrawResult Engine::planPublicCpuPresent(const DrawInfo& context,DrawUndo& undo){
 DrawResult result;
 if(publicCpuPresent.empty())return result;
 undo.begin(*this);
 result.bindings=context.bindings;
 RunState state(*this);
 state.draw=&context;state.result=&result;state.bindings=&result.bindings;state.undo=&undo;
 for(auto& group:publicCpuPresent){runList(group->pre,state);}
 return result;
}
inline void Engine::advanceFrame(){
 auto events=queued;queued.clear();
 for(auto& in:events){KeySection& k=keys[in.key];if(k.presets.empty())continue;
  const auto result=[&](bool applied){
   if(!in.seq||in.seq!=appSeq||appResult==KeyResult::Applied)return;
   appResult=applied?KeyResult::Applied:KeyResult::Blocked;
   if(applied){blockedGuard.clear();}
   else if(traceKeyGuard&&blockedGuard.empty()){
    const int index=k.type!="cycle"?0:in.kind==Input::Select?in.index:k.current;
    if(index>=0&&size_t(index)<k.presets.size())describeBlockedGuard(k,k.presets[size_t(index)]);
   }
  };
  if(k.type=="cycle"){
   auto matchesCurrent=[&](Preset& p){for(auto& v:p.vars)if(v.second!=currentOrTarget(v.first))return false;for(auto& v:p.params)if(v.second!=currentOrTarget(v.first))return false;return true;};
   if(in.kind==Input::Up)continue;
   if(in.kind==Input::Select){if(in.index<0||size_t(in.index)>=k.presets.size())continue;
    // Each position carries its own guard, including a repeated single condition.
    note(Event::Key,k.name,"select -> "+std::to_string(in.index));
    const bool applied=activate(k.name,k.presets[size_t(in.index)],false);
    if(applied)k.current=in.index;
    result(applied);continue;}
   if(k.smart&&!(k.current>=0&&size_t(k.current)<k.presets.size()&&matchesCurrent(k.presets[size_t(k.current)])))
    for(size_t i=0;i<k.presets.size();i++)if(int(i)!=k.current&&matchesCurrent(k.presets[i])){k.current=int(i);break;}
   int n=int(k.presets.size());
   if(in.kind==Input::Down){if(k.current==-1)k.current=0;else if(k.wrap)k.current=(k.current+1)%n;else if(k.current<n-1)k.current++;else continue;}
   else{if(k.current==-1)k.current=n-1;else if(k.wrap)k.current=(k.current?k.current:n)-1;else if(k.current>0)k.current--;else continue;}
   note(Event::Key,k.name,"cycle -> "+std::to_string(k.current));result(activate(k.name,k.presets[size_t(k.current)],false));continue;}
  Preset& p=k.presets[0];
  if(in.kind==Input::Back)continue;
  if(in.kind==Input::Select)in.kind=Input::Down;   // one preset: selecting it is pressing it
  if(in.kind==Input::Down){
   if(k.type=="toggle"){if(p.conditional){RunState s(*this);s.bindings=&contextBindings;if(p.condition(s)==0){note(Event::Key,k.name,"toggle: condition not met");result(false);continue;}}
    if(p.active){deactivate(p);result(true);}else result(activate(k.name,p,true));}
   else if(k.type=="hold"){result(p.active||activate(k.name,p,true));}
   else result(activate(k.name,p,false));}
  else if(k.type=="hold"){deactivate(p);result(true);}}
 traceKeyGuard=false;
 // XXMI updates named presets in section order after input events and before stepping transitions.
 for(auto& [name,preset]:framePresets){
  const bool enabled=preset.triggers.triggered&&!preset.triggers.excluded;
  if(enabled&&!preset.settings.active){activate(name,preset.settings,true);}
  else if(!enabled&&preset.settings.active){deactivate(preset.settings);}
  preset.triggers={};
 }
 updateTransitions();
 // Report committed key/transition state, before Present post clears
 // per-draw flags. The input itself always uses its actual execution guard.
 if(sampleKeyGuards){
  sampleKeyGuards=false;
  for(auto& key:keys){
   key.available=-1;
   if(key.presets.empty())continue;
   auto& guard=key.presets.front();
   if(key.presets.size()>1&&!key.singleGuard&&std::any_of(key.presets.begin(),key.presets.end(),[](const auto& p){return p.conditional;}))continue;
   if(!guard.conditional){key.available=1;continue;}
   if(guard.inspectable){RunState s(*this);s.bindings=&contextBindings;key.available=guard.condition(s)!=0;}
  }
 }
 frameNumber++;   // G->frame_no++ at the end of RunFrameActions, before the game's Present
}
inline void Engine::finishFrame(){
 auto present=lists.find("present");
 RunState s(*this);s.post=true;s.bindings=&contextBindings;if(present!=lists.end())runList(present->second->post,s);
}

inline std::string Engine::observe(const std::string& name,const DrawInfo& info,bool post,CallerReplay* replay,std::vector<std::pair<std::string,float>>* changes){
 if(replay){*replay={};}
 auto* list=listSection(name,"");
 if(!list)return "找不到公共命令列表";
 DrawResult result;auto bindings=info.bindings;
 DrawUndo undo;undo.begin(*this);
 RunState state(*this);
 state.post=post;state.draw=&info;state.result=&result;state.bindings=&bindings;state.undo=&undo;state.observing=true;
 runList(post?list->post:list->pre,state);
 if(!result.unsupportedCommands.empty())return result.unsupportedCommands.front();
 if(result.unsupported)return "当前 Vulkan 观测未提供命令需要的资源或状态";
 const bool nativeOnly=replay&&std::all_of(result.draws.begin(),result.draws.end(),[&](const auto& draw){
  return draw.fromCaller&&draw.bindings==info.bindings&&draw.shaderStack.empty();
 });
 if((!nativeOnly&&(result.skip||!result.draws.empty()))||!result.shaderCalls.empty()||!result.customShaders.empty()||!result.clears.empty()||!result.copies.empty()||!result.outputs.empty()||
    !undo.params.empty()||!undo.resources.empty()||bindings!=info.bindings)return "命令需要可执行的 Vulkan GPU 计划";
 if(nativeOnly){replay->count=result.draws.size();replay->skip=result.skip&&!post;}
 if(changes)for(const auto& [var,before]:undo.vars){
  if((var->flags&VarGlobal)&&var->value!=before)changes->emplace_back(var->name,before);
 }
 undo.commit();
 return {};
}

// `auto` spans the bound index buffer. A paired draw has its own validated bounds,
// so only the common range can be sent to the native transparency pass.
inline std::optional<DrawArguments> texFxIndexedRange(const IssuedDraw& draw,const DrawInfo& caller){
 if(draw.fromCaller){return caller.callerGeometry;}
 if(!draw.automatic){return draw.explicitArguments();}
 if(draw.kind!="drawindexed"&&draw.kind!="drawindexedinstanced")return {};
 DrawArguments range{true,UINT32_MAX,1,0,0,0};
 if(draw.kind=="drawindexedinstanced"){
  if(!caller.callerGeometry)return {};
  range.instances=caller.callerGeometry->instances;
  range.firstInstance=caller.callerGeometry->firstInstance;
 }
 return range;
}

inline void pairTexFxTransparency(DrawResult& result,const DrawInfo& caller){
 if(result.texFxRequests.empty())return;
 const auto samePackedGeometry=[](const auto& left,const auto& right){
  const auto ib=left.find("ib");
  if(ib==left.end()||ib->second.kind!=Ref::Mod)return false;
  const auto same=[](const auto& a,const auto& b){
   return std::all_of(a.begin(),a.end(),[&](const auto& item){
    // The packed material application interprets these inputs before binding Vulkan descriptors.
    if(startsWith(item.first,"ps-t")||startsWith(item.first,"mat-"))return true;
    const auto at=b.find(item.first);
    return at!=b.end()&&at->second==item.second;
   });
  };
  return same(left,right)&&same(right,left);
 };
 const auto pair=[&](const IssuedDraw& draw,ShaderRegexInputs& input,size_t index,bool post){
  if(!input||input.transparency)return; // Component already owns this draw.
  const auto actual=texFxIndexedRange(draw,caller);
  if(!actual||!actual->indexed||!actual->count||!actual->instances)return;
  struct Match {DrawResult::TransparencyRequest* request=nullptr;uint32_t first=0;uint64_t end=0;bool confirm=false;};
  std::vector<Match> matches;
  std::vector<uint64_t> boundaries;
  for(auto it=result.texFxRequests.rbegin();it!=result.texFxRequests.rend();++it){
   auto& request=*it;
   const auto& layer=request.draw;
   if(request.afterCaller!=post||request.beforeDraw>index||layer.shaderStack!=draw.shaderStack||
      layer.shaderRegex.textures!=input.textures||layer.shaderRegex.params!=input.params||!(layer.shaderRegex.offset==input.offset))continue;
   const bool differs=layer.bindings!=draw.bindings;
   if(differs&&(!caller.packedMaterials||!samePackedGeometry(layer.bindings,draw.bindings)))continue;
   const auto wanted=texFxIndexedRange(layer,caller);
   if(!wanted||!wanted->indexed||wanted->baseVertex!=actual->baseVertex||wanted->instances!=actual->instances||
      wanted->firstInstance!=actual->firstInstance)continue;
   const auto first=std::max(wanted->first,actual->first);
   const auto end=std::min(uint64_t(wanted->first)+wanted->count,uint64_t(actual->first)+actual->count);
   if(end<=first)continue;
   matches.push_back({&request,first,end,differs});
   boundaries.push_back(first);
   boundaries.push_back(end);
  }
  if(matches.empty())return;
  // Exact bindings take precedence over tentative packed-material matches.
  // Within each group preserve the latest compatible INI call for each range.
  std::stable_partition(matches.begin(),matches.end(),[](const auto& match){return !match.confirm;});
  std::sort(boundaries.begin(),boundaries.end());
  boundaries.erase(std::unique(boundaries.begin(),boundaries.end()),boundaries.end());
  auto& paired=input.transparencyMatches;
  for(size_t i=1;i<boundaries.size();++i){
   const auto first=boundaries[i-1],end=boundaries[i];
   const auto match=std::find_if(matches.begin(),matches.end(),[&](const auto& item){return item.first<=first&&item.end>=end;});
   if(match==matches.end())continue;
   const size_t request=match->request-result.texFxRequests.data();
   const auto offset=uint32_t(first-actual->first),count=uint32_t(end-first);
   if(!paired.empty()&&paired.back().request==request&&paired.back().range.offset+paired.back().range.count==offset){
    paired.back().range.count+=count;
   }else{
    paired.push_back({{offset,count},request,match->confirm,match->request->draw.shaderRegex.backFace});
    ++match->request->pairedDraws;
   }
  }
  input.transparency=true;
  input.backFace=paired.front().backFace;
 };
 for(size_t i=0;i<result.draws.size();i++){
  auto& draw=result.draws[i];pair(draw,draw.shaderRegex,i,i>=result.preDraws);
 }
 if(!result.skip){
  IssuedDraw draw;draw.fromCaller=true;draw.bindings=result.bindings;
  pair(draw,result.shaderRegex,result.preDraws,false);
 }
 for(const auto& request:result.texFxRequests){
  if(!request.pairedDraws){result.texFxNotes.push_back(request.draw.where+"：TexFx T 的透明范围与后续绘制的几何、资源或参数未能配对，保留完整的不透明覆盖");}
 }
}

inline DrawResult Engine::draw(const DrawInfo& d,DrawUndo* undo,const PackedDrawPolicy* policy){
 DrawResult r;r.bindings=d.bindings;
 std::optional<DrawUndo> localUndo;
 if(!undo&&d.live&&(hasFrameLimits||hasRuntimeResources||hasStoreCommands||publicScope||!framePresets.empty())){undo=&localUndo.emplace();}
 if(undo){undo->begin(*this);}
 auto shaders=[&](RunState& s){
  for(const auto& name:d.shaderLists){
   if(!istarts(name,"ShaderOverride"))continue;
   if(auto* list=listSection(name,"")){runList(s.post?list->post:list->pre,s);}
  }
 };
 const auto& effects=publicScope&&publicScope->texFxDrawLists[d.shaderRegexOutline]?*publicScope:*this;
 auto* regex=d.shaderRegex?effects.texFxDrawLists[d.shaderRegexOutline]:nullptr;
 const float outlineOverride=regex&&effects.texFxOutlineOverride?effects.texFxOutlineOverride->value:0;
 // BeforeDraw: the host lists' checktextureoverride lines, pre. One state for the whole draw (the host's lists are
 // modelled as one list; upstream gives each shader stage's list its own state, which matters only for abort).
 RunState pre(*this);pre.packedPolicy=policy;pre.draw=&d;pre.result=&r;pre.undo=undo;pre.bindings=&r.bindings;
 if(regex){
  // These virtual TexFx slots start empty unless a public command or the MOD fills them.
  for(const auto* slot:{"ps-t69","ps-t70"}){r.bindings.try_emplace(slot,Ref{Ref::Null,0,{}});}
 }
 shaders(pre);
 if(regex){runList(regex->pre,pre);}
 for(auto& slot:d.checks)checkSlot(pre,slot,false,"draw "+slot);
 r.preDraws=r.draws.size();const bool skip=r.skip;
 if((d.shaderRegex||d.offsetRegex)&&!skip){r.shaderRegex=drawInputs(r.bindings,pre);}
 // AfterDraw: the post lists, looked up again by what each slot holds now.
 {
  RunState s(*this);s.material=std::move(pre.material);s.outputs=std::move(pre.outputs);
  s.pendingShapes=std::move(pre.pendingShapes);s.copyOccurrences=std::move(pre.copyOccurrences);
  s.bufferWrites=std::move(pre.bufferWrites);s.post=true;s.afterCaller=true;s.draw=&d;s.result=&r;s.undo=undo;
  ResourceBindings after;
  s.bindings=&r.bindings;s.postCopy=&after;
  for(auto& slot:d.checks)checkSlot(s,slot,false,"draw "+slot+" (post)");
  shaders(s);
  if(regex){
   s.aborted=false;
   runList(regex->post,s);
   if(effects.texFxOutlineOverride){effects.texFxOutlineOverride->value=outlineOverride;}
   if(effects.texFxDrawCleanup){runList(effects.texFxDrawCleanup->post,s);}
  }
  if(d.offsetRegex){
   // Offset 4.0.5: all 14 vertex groups post-run the same command list.
   // The list intentionally leaves faceOffset alone. Execute its real pre list.
   if(auto* clean=listSection("CommandList\\global\\offset\\Clean","")){
    s.post=false;s.aborted=false;runList(clean->pre,s);
   }
  }
 }
 r.skip=skip;
 pairTexFxTransparency(r,d);
 if(localUndo&&!r.unsupported){localUndo->commit();}
 return r;}

}  // namespace migoto
