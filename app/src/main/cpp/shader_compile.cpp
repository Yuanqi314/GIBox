#include <jni.h>
#include <glslang/Public/ShaderLang.h>
#include <glslang/Public/ResourceLimits.h>
#include <SPIRV/GlslangToSpv.h>
#include <SPIRV/spirv.hpp>
#include <spirv-tools/libspirv.hpp>
#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <map>
#include <set>
#include <regex>
#include <stdexcept>
#include <vector>

namespace {
namespace fs=std::filesystem;
constexpr size_t maxSource=2u<<20,maxCode=4u<<20;
std::string readShader(const fs::path& path,size_t limit){
 const auto bytes=fs::file_size(path);
 if(!bytes||bytes>limit)throw std::runtime_error("Shader 文件为空或超过大小上限");
 std::string contents(bytes,'\0');
 std::ifstream in(path,std::ios::binary);
 if(!in.read(contents.data(),contents.size()))throw std::runtime_error("Shader 文件不完整");
 return contents;
}
bool inside(const fs::path& root,const fs::path& file){
 const auto path=file.lexically_relative(root);
 return !path.empty()&&*path.begin()!=".."&&!path.is_absolute();
}
std::string normalizeHlslSystemValues(const std::string& contents){
 // D3D accepts the explicit zero index for SV_Position. glslang otherwise maps it to a user location.
 static const std::regex position("(:[ \\t\\r\\n]*)sv_position0\\b",std::regex::icase);
 return std::regex_replace(contents,position,"$1SV_Position");
}
class ModIncludes final : public glslang::TShader::Includer {
 const fs::path root;
 const std::array<fs::path,3> libraries;
 size_t total=0;
 struct Include {
  std::string text;
  IncludeResult result;
  Include(const fs::path& path,std::string contents):
   text(std::move(contents)),result(path.string(),text.data(),text.size(),this){}
 };
 IncludeResult* include(const char* name,const fs::path& dir,size_t depth){
  if(depth>24||total>=maxSource)return nullptr;
  try{
   std::string normalized=name;
   for(auto& ch:normalized){if(ch=='\\'){ch='/';}}
   if(fs::path(normalized).is_absolute())return nullptr;
   const fs::path entry(normalized);
   const auto first=entry.begin();
   fs::path asset;
   if(first!=entry.end()&&(*first=="Mods"||*first=="Libraries")){
    const auto relative=entry.lexically_relative(*first);
    const auto probe=[&](const fs::path& base,const fs::path& candidate){
     std::error_code error;
     auto file=fs::canonical(candidate,error);
     if(error||!inside(base,file)||!fs::is_regular_file(file))return;
     if(!asset.empty()&&asset!=file)throw std::runtime_error("Shader Include 路径有多个提供者");
     asset=std::move(file);
    };
    if(relative.empty()||std::any_of(relative.begin(),relative.end(),[](const auto& part){return part=="..";}))return nullptr;
    const auto find=[&](const fs::path& base,bool packages){
     probe(base,base/entry);
     if(asset.empty())probe(base,base/relative);
     if(!asset.empty()||!packages)return;
     for(const auto& package:fs::directory_iterator(base)){
      if(!package.is_directory())continue;
      probe(base,package.path()/entry);
      probe(base,package.path()/relative);
     }
    };
    if(*first=="Mods"){find(root,true);}
    for(size_t i=0;asset.empty()&&i<libraries.size();++i){
     if(!libraries[i].empty()){find(libraries[i],i==1);}
    }
    if(asset.empty()&&*first=="Libraries"){find(root,true);}
   }
   if(asset.empty()){
    auto candidate=fs::canonical(dir/entry);
    if(inside(root,candidate)||std::any_of(libraries.begin(),libraries.end(),[&](const auto& library){
     return !library.empty()&&inside(library,candidate);
    })){asset=std::move(candidate);}
   }
   if(asset.empty()||!fs::is_regular_file(asset))return nullptr;
   auto contents=readShader(asset,maxSource-total);
   total+=contents.size();
   return &(new Include(asset,normalizeHlslSystemValues(contents)))->result;
  }catch(const std::exception&){return nullptr;}
 }
public:
 explicit ModIncludes(fs::path dir,std::array<fs::path,3> shared):root(std::move(dir)),libraries(std::move(shared)){}
 IncludeResult* includeLocal(const char* name,const char* from,size_t depth)override{
  return include(name,fs::path(from).parent_path(),depth);
 }
 IncludeResult* includeSystem(const char* name,const char*,size_t depth)override{return include(name,root,depth);}
 void releaseInclude(IncludeResult* value)override{if(value){delete static_cast<Include*>(value->userData);}}
};
// glslang can lower a read-only HLSL image parameter to a function-local
// temporary. Vulkan forbids storing opaque resources. Pass the loaded SSA value
// directly, only for a single assignment and call in the same basic block.
void passOpaqueArguments(std::vector<uint32_t>& code){
 using namespace spv;
 std::set<uint32_t> opaque,params,temps,used;
 std::map<uint32_t,uint32_t> pointers;
 std::map<uint32_t,std::pair<uint32_t,uint32_t>> stores;
 std::map<size_t,uint32_t> edits;
 std::set<size_t> remove;
 uint32_t label=0;
 for(size_t i=5;i<code.size();){
  auto w=code.data()+i;const size_t n=w[0]>>16;
  if(!n||n>code.size()-i)throw std::runtime_error("SPIR-V 指令长度错误");
  const auto op=Op(w[0]&65535);
  if(op==OpTypeImage||op==OpTypeSampler||op==OpTypeSampledImage)opaque.insert(w[1]);
  if(op==OpTypePointer&&w[2]==StorageClassFunction&&opaque.count(w[3]))pointers[w[1]]=w[3];
  if(op==OpTypeFunction){
   for(size_t j=3;j<n;j++)if(pointers.count(w[j]))edits[i+j]=pointers.at(w[j]);
  }
  if(op==OpFunctionParameter&&pointers.count(w[1])){
   params.insert(w[2]);edits[i+1]=pointers.at(w[1]);
  }
  if(op==OpLabel)label=w[1];
  if(op==OpVariable&&pointers.count(w[1]))temps.insert(w[2]);
  if(op==OpLoad&&params.count(w[3])){
   if(n!=4)return;
   edits[i]=(4u<<16)|OpCopyObject;
  }
  if(op==OpStore&&temps.count(w[1])){
   if(n!=3||!stores.emplace(w[1],std::make_pair(label,w[2])).second)return;
   remove.insert(i);
  }
  if(op==OpFunctionCall){
   for(size_t j=4;j<n;j++)if(temps.count(w[j])){
    const auto found=stores.find(w[j]);
    if(found==stores.end()||found->second.first!=label||!used.insert(w[j]).second)return;
    edits[i+j]=found->second.second;
   }
  }
  i+=n;
 }
 if(used.empty()||used!=temps)return;
 std::vector<uint32_t> out(code.begin(),code.begin()+5);
 for(const auto& [index,value]:edits)code[index]=value;
 for(size_t i=5;i<code.size();){
  const size_t n=code[i]>>16;
  const auto op=Op(code[i]&65535);
  if(!remove.count(i)&&!(op==OpVariable&&temps.count(code[i+2]))&&!(op==OpName&&temps.count(code[i+1])))
   out.insert(out.end(),code.begin()+i,code.begin()+i+n);
  i+=n;
 }
 code.swap(out);
}
// glslang lays out storage blocks using std430. D3D structured records of
// 32-bit scalars and vectors instead use word alignment. Lower padded records
// to arrays of scalar lanes, keeping arithmetic in the original vector types.
// This requires neither scalarBlockLayout nor an extra conversion dispatch.
void packStructuredRecords(std::vector<uint32_t>& code){
 using Words=std::vector<uint32_t>;
 using namespace spv;
 struct Vector {uint32_t scalar,count;};
 std::map<uint32_t,Vector> vectors;
 std::map<uint32_t,Words> members;
 std::map<uint32_t,uint32_t> arrays,strides,pointers,variables;
 std::set<uint32_t> scalars;
 auto visit=[&](auto fn){
  for(size_t i=5;i<code.size();){
   const size_t n=code[i]>>16;
   if(!n||n>code.size()-i)throw std::runtime_error("SPIR-V 指令长度错误");
   fn(Op(code[i]&65535),code.data()+i,n);i+=n;
  }
 };
 visit([&](Op op,const uint32_t* w,size_t n){
  if((op==OpTypeFloat||op==OpTypeInt)&&w[2]==32)scalars.insert(w[1]);
  if(op==OpTypeVector&&scalars.count(w[2]))vectors[w[1]]={w[2],w[3]};
  if(op==OpTypeStruct)members[w[1]]=Words(w+2,w+n);
  if(op==OpTypeRuntimeArray)arrays[w[1]]=w[2];
  if(op==OpTypePointer&&w[2]==StorageClassStorageBuffer)pointers[w[1]]=w[3];
  if(op==OpVariable&&pointers.count(w[1]))variables[w[2]]=pointers.at(w[1]);
  if(op==OpDecorate&&n==4&&w[2]==DecorationArrayStride)strides[w[1]]=w[3];
 });
 std::map<uint32_t,Words> offsets;
 std::map<uint32_t,uint32_t> sizes,targets;
 for(auto [var,block]:variables){
  if(members[block].size()!=1)continue;
  const auto array=members[block][0];
  if(!arrays.count(array)||!strides.count(array))continue;
  const auto element=arrays.at(array);
  if(!members.count(element))continue;
  Words fields;uint32_t bytes=0;
  for(auto type:members.at(element)){
   if(!scalars.count(type)&&!vectors.count(type)){fields.clear();break;}
   fields.push_back(bytes);
   bytes+=4*(vectors.count(type)?vectors.at(type).count:1);
  }
  if(fields.empty()||bytes>=strides.at(array))continue;
  offsets[element]=fields;sizes[array]=bytes;targets[var]=element;
 }
 if(targets.empty())return;
 Words out(code.begin(),code.begin()+5),annotations;
 auto emit=[](Words& v,Op op,std::initializer_list<uint32_t> args){
  v.push_back(uint32_t((args.size()+1)<<16)|op);v.insert(v.end(),args);
 };
 auto id=[&](){return out[3]++;};
 std::map<uint32_t,uint32_t> laneTypes,scalarPointers;
 std::array<uint32_t,5> index{};
 // Emit constants after an integer declaration, before the first affected
 // struct. Reject records with no previously declared integer index type.
 uint32_t intType=0;
 for(const auto& pair:offsets)for(auto type:members.at(pair.first)){
  if(!vectors.count(type)||laneTypes.count(type))continue;
  auto lane=laneTypes[type]=id();
  emit(annotations,OpDecorate,{lane,DecorationArrayStride,4});
 }
 bool decorated=false;
 std::map<uint32_t,Words> access;
 std::map<uint32_t,uint32_t> loaded,records;
 std::set<uint32_t> declared;
 visit([&](Op op,const uint32_t* w,size_t n){
  if(!decorated&&op==OpTypeVoid){out.insert(out.end(),annotations.begin(),annotations.end());decorated=true;}
  if(op==OpTypeInt&&w[2]==32)intType=w[1];
  if(op==OpTypeStruct&&offsets.count(w[1])){
   if(!index[0]){
    if(!intType)throw std::runtime_error("StructuredBuffer 缺少 32 位索引类型");
    for(uint32_t i=0;i<index.size();i++){index[i]=id();emit(out,OpConstant,{intType,index[i],i});}
   }
   Words row(w,w+n);
   for(size_t k=2;k<n;k++)if(laneTypes.count(row[k])){
    const auto type=row[k];const auto v=vectors.at(type);
    if(declared.insert(type).second){
     emit(out,OpTypeArray,{laneTypes.at(type),v.scalar,index.at(v.count)});
     if(!scalarPointers.count(v.scalar)){
      const auto ptr=scalarPointers[v.scalar]=id();
      emit(out,OpTypePointer,{ptr,StorageClassStorageBuffer,v.scalar});
     }
    }
    row[k]=laneTypes.at(type);
   }
   out.insert(out.end(),row.begin(),row.end());return;
  }
  if(op==OpDecorate&&n==4&&w[2]==DecorationArrayStride&&sizes.count(w[1])){
   emit(out,op,{w[1],w[2],sizes.at(w[1])});return;
  }
  if(op==OpMemberDecorate&&n==5&&w[3]==DecorationOffset&&offsets.count(w[1])){
   emit(out,op,{w[1],w[2],w[3],offsets.at(w[1]).at(w[2])});return;
  }
  // A whole-record read is often followed by extracts into an unpacked
  // local struct. Reconstruct the original vector from the stored scalar lanes.
  if(op==OpLoad&&offsets.count(w[1]))loaded[w[2]]=w[1];
  if(op==OpCompositeExtract&&n==5&&loaded.count(w[3])&&laneTypes.count(w[1])){
   const auto& row=members.at(loaded.at(w[3]));
   if(w[4]>=row.size()||row[w[4]]!=w[1])throw std::runtime_error("StructuredBuffer 成员类型不符");
   const auto v=vectors.at(w[1]);Words parts;
   for(unsigned k=0;k<v.count;k++){
    const auto lane=id();emit(out,OpCompositeExtract,{v.scalar,lane,w[3],w[4],k});parts.push_back(lane);
   }
   out.insert(out.end(),{uint32_t((3+parts.size())<<16)|OpCompositeConstruct,w[1],w[2]});
   out.insert(out.end(),parts.begin(),parts.end());return;
  }
  const bool chain=op==OpAccessChain||op==OpInBoundsAccessChain;
  if(chain&&n==6&&targets.count(w[3])&&pointers.count(w[1])&&pointers.at(w[1])==targets.at(w[3]))
   records[w[2]]=targets.at(w[3]);
  if(chain&&((n==7&&targets.count(w[3]))||(n==5&&records.count(w[3])))&&
     pointers.count(w[1])&&laneTypes.count(pointers.at(w[1]))){
   access[w[2]]=Words(w,w+n);return;
  }
  if((op==OpLoad||op==OpStore)&&access.count(w[op==OpLoad?3:1])){
   const bool load=op==OpLoad;
   if(n!=(load?4u:3u))throw std::runtime_error("暂不支持带显式内存操作数的紧凑 Buffer 访问");
   const auto& chain=access.at(w[load?3:1]);
   const auto type=pointers.at(chain[1]);const auto v=vectors.at(type);
   Words parts;
   for(unsigned k=0;k<v.count;k++){
    const auto ptr=id(),value=id();
    if(chain.size()==5)emit(out,OpAccessChain,{scalarPointers.at(v.scalar),ptr,chain[3],chain[4],index[k]});
    else emit(out,OpAccessChain,{scalarPointers.at(v.scalar),ptr,chain[3],chain[4],chain[5],chain[6],index[k]});
    if(load){emit(out,OpLoad,{v.scalar,value,ptr});parts.push_back(value);}
    else{emit(out,OpCompositeExtract,{v.scalar,value,w[2],k});emit(out,OpStore,{ptr,value});}
   }
   if(load){
    out.insert(out.end(),{uint32_t((3+parts.size())<<16)|OpCompositeConstruct,type,w[2]});
    out.insert(out.end(),parts.begin(),parts.end());
   }
   return;
  }
  out.insert(out.end(),w,w+n);
 });
 // The normal validation pass rejects unsupported whole-record access or
 // aliased pointer shapes instead of emitting a shader with an unsafe stride.
 code.swap(out);
}

std::vector<uint32_t> shaderCode(const fs::path& root,const fs::path& entry,int stage,const std::array<fs::path,3>& libraries){
 if(!inside(root,entry)||!fs::is_regular_file(entry))throw std::runtime_error("Shader 路径超出 MOD 目录");
 if(stage<0||stage>3)throw std::runtime_error("只接受 VS、PS、CS 和 GS");
 auto contents=readShader(entry,maxCode);
 if(contents.compare(0,4,"DXBC")==0||contents.compare(0,4,"DXIL")==0)
  throw std::runtime_error("DXBC / DXIL 无法直接转换，请提供 HLSL 源码或 Vulkan SPIR-V");
 std::vector<uint32_t> code;
 constexpr char spvMagic[]={3,2,0x23,7};
 if(contents.size()%4==0&&contents.size()>=20&&!std::memcmp(contents.data(),spvMagic,4)){
  code.resize(contents.size()/4);
  std::memcpy(code.data(),contents.data(),contents.size());
 }else{
  if(contents.size()>maxSource||contents.find('\0')!=std::string::npos||entry.extension()==".spv")
   throw std::runtime_error("无效的 HLSL 或 SPIR-V 文件");
  static const bool initialized=glslang::InitializeProcess();
  if(!initialized)throw std::runtime_error("无法初始化 HLSL 编译器");
  contents=normalizeHlslSystemValues(contents);
  constexpr EShLanguage languages[]{EShLangVertex,EShLangFragment,EShLangCompute,EShLangGeometry};
  const auto language=languages[stage];
  glslang::TShader shader(language);
  const auto path=entry.string();
  const char* name=path.c_str();
  const char* data=contents.data();
  const int bytes=int(contents.size());
  shader.setStringsWithLengthsAndNames(&data,&bytes,&name,1);
  shader.setEntryPoint("main");
  shader.setSourceEntryPoint("main");
  constexpr const char* macros[]{"#define VERTEX_SHADER 1\n","#define PIXEL_SHADER 1\n","#define COMPUTE_SHADER 1\n","#define GEOMETRY_SHADER 1\n"};
  shader.setPreamble(macros[stage]);
  shader.setEnvInput(glslang::EShSourceHlsl,language,glslang::EShClientVulkan,100);
  shader.setEnvClient(glslang::EShClientVulkan,glslang::EShTargetVulkan_1_1);
  shader.setEnvTarget(glslang::EShTargetSpv,glslang::EShTargetSpv_1_3);
  shader.setAutoMapLocations(true);
  shader.setHlslIoMapping(true);
  if(stage==0||stage==3){shader.setInvertY(true);}
  if(stage==2){
   // D3D uses separate register spaces for SRV, UAV, constant buffers and samplers.
   shader.setShiftBinding(glslang::EResUav,256);
   shader.setShiftBinding(glslang::EResUbo,512);
   shader.setShiftBinding(glslang::EResSampler,768);
  }
  ModIncludes includes(root,libraries);
  const auto messages=EShMessages(EShMsgReadHlsl|EShMsgSpvRules|EShMsgVulkanRules);
  if(!shader.parse(GetDefaultResources(),100,false,messages,includes))throw std::runtime_error(shader.getInfoLog());
  glslang::TProgram program;
  program.addShader(&shader);
  if(!program.link(messages)||!program.mapIO())throw std::runtime_error(program.getInfoLog());
  glslang::GlslangToSpv(*program.getIntermediate(language),code);
  passOpaqueArguments(code);
  packStructuredRecords(code);
 }
 if(code.empty()||code.size()>maxCode/4)throw std::runtime_error("SPIR-V 超出大小上限");
 spvtools::SpirvTools validator(SPV_ENV_VULKAN_1_1);
 std::string error;
 validator.SetMessageConsumer([&](auto,const char*,const spv_position_t&,const char* message){if(error.empty()){error=message;}});
 if(!validator.Validate(code))throw std::runtime_error("SPIR-V 校验失败："+error);
 constexpr uint32_t models[]{spv::ExecutionModelVertex,spv::ExecutionModelFragment,spv::ExecutionModelGLCompute,spv::ExecutionModelGeometry};
 for(size_t i=5;i<code.size();i+=code[i]>>16){
  if((code[i]&0xffff)==spv::OpEntryPoint&&(code[i]>>16)>=5&&code[i+1]==models[stage]&&
     std::memcmp(code.data()+i+3,"main",5)==0)return code;
 }
 throw std::runtime_error("缺少对应 Shader 阶段的 main 入口点");
}
std::string stringOf(JNIEnv* env,jstring value){
 if(!value)throw std::runtime_error("Shader 路径缺失");
 const auto data=env->GetStringUTFChars(value,nullptr);
 if(!data)throw std::bad_alloc();
 const std::string out(data);
 env->ReleaseStringUTFChars(value,data);
 return out;
}
jbyteArray compile(JNIEnv* env,jstring root,jstring entry,jstring bundled,jstring managed,jstring libraries,jint stage){
 try{
  const auto dir=[&](jstring path){return path?fs::canonical(stringOf(env,path)):fs::path{};};
  const std::array<fs::path,3> shared{dir(bundled),dir(managed),dir(libraries)};
  const auto code=shaderCode(fs::canonical(stringOf(env,root)),fs::canonical(stringOf(env,entry)),stage,shared);
  const auto size=jsize(code.size()*sizeof(uint32_t));
  const auto result=env->NewByteArray(size);
  if(result){env->SetByteArrayRegion(result,0,size,reinterpret_cast<const jbyte*>(code.data()));}
  return result;
 }catch(const std::exception& ex){
  if(!env->ExceptionCheck()){
   if(const auto type=env->FindClass("java/lang/IllegalArgumentException"))env->ThrowNew(type,ex.what());
  }
  return nullptr;
 }
}
}
extern "C" JNIEXPORT jbyteArray JNICALL Java_com_gibox_tool_NativeBridge_compileGraphicsSpirv(
  JNIEnv* env,jclass,jstring root,jstring entry,jint stage){
 return compile(env,root,entry,nullptr,nullptr,nullptr,stage);
}
extern "C" JNIEXPORT jbyteArray JNICALL Java_com_gibox_tool_NativeBridge_compileSharedGraphicsSpirv(
  JNIEnv* env,jclass,jstring root,jstring entry,jstring bundled,jstring libraries,jint stage){
 return compile(env,root,entry,bundled,nullptr,libraries,stage);
}
extern "C" JNIEXPORT jbyteArray JNICALL Java_com_gibox_tool_NativeBridge_compileManagedGraphicsSpirv(
  JNIEnv* env,jclass,jstring root,jstring entry,jstring bundled,jstring managed,jstring libraries,jint stage){
 return compile(env,root,entry,bundled,managed,libraries,stage);
}
