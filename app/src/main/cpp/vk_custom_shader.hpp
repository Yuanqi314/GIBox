#pragma once
#include "model.hpp"
#include "migoto/engine.hpp"
#include "vk_attachments.hpp"
#include "vk_shader_regex.hpp"
#include "vk_offset.hpp"
#include <vulkan/vulkan_core.h>
#include <spirv_reflect.h>
#include <array>
#include <atomic>
#include <charconv>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <tuple>
#include <utility>

namespace ms::vkshader {
constexpr unsigned maxExtraDescriptors=32;
constexpr size_t maxModuleBytes=4u<<20;
struct Resource {
 VkDescriptorType type;
 unsigned count,bytes,dimension,depth,arrayed,multisampled,format;
 bool readOnly=false;
 unsigned structureStride=0;
 VkFormat sampledScalar=VK_FORMAT_UNDEFINED;
 bool compatible(const Resource& base)const{
  return type==base.type&&count==base.count&&bytes<=base.bytes&&
         (type!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER||readOnly||!base.readOnly)&&sampledScalar==base.sampledScalar&&
         std::tie(dimension,depth,arrayed,multisampled,format)==
         std::tie(base.dimension,base.depth,base.arrayed,base.multisampled,base.format);
 }
};
// A per-object Unity matrix may live in a combined Android uniform block.
// Keep the actual descriptor aligned. Shift the consumer member, never the
// descriptor offset (which may have a much larger minimum alignment).
struct WorldUniform {
 uint32_t set,binding,offset,offsetWord;
};
inline bool readsWorldColumns(const std::vector<uint32_t>& code,uint32_t variable){
 std::map<uint32_t,uint32_t> constants;
 unsigned columns=0;
 for(size_t i=5;i<code.size();){
  const auto* op=code.data()+i;
  const unsigned n=*op>>16,kind=*op&65535;
  if(!n||n>code.size()-i)return false;
  if(kind==SpvOpConstant&&n==4)constants.emplace(op[2],op[3]);
  if((kind==SpvOpAccessChain||kind==SpvOpInBoundsAccessChain)&&n>=4&&op[3]==variable){
   if(n!=6||!constants.count(op[4])||constants.at(op[4])||!constants.count(op[5])||constants.at(op[5])>=4)return false;
   columns|=1u<<constants.at(op[5]);
  }
  if((kind==SpvOpPtrAccessChain||kind==SpvOpInBoundsPtrAccessChain||kind==SpvOpLoad||kind==SpvOpCopyObject)
     &&n>=4&&op[3]==variable)return false;
  if(kind==SpvOpFunctionCall&&n>4&&std::find(op+4,op+n,variable)!=op+n)return false;
  i+=n;
 }
 return columns==15;
}
struct Interface {
 using Slot=std::pair<unsigned,unsigned>;
 std::map<Slot,VkFormat> input,output;
 std::map<Slot,Resource> resources;
 std::vector<std::pair<unsigned,unsigned>> constants;
 std::set<SpvCapability> capabilities;
 std::set<std::string> extensions;
 std::array<uint32_t,3> localSize{};
 std::optional<WorldUniform> world{};
};
inline Interface reflect(const std::vector<uint32_t>& code,const std::string& name,VkShaderStageFlagBits stage){
 require(code.size()>=5&&code.size()<=maxModuleBytes/4&&code[0]==0x07230203,"SPIR-V 文件无效");
 struct Reflection {
  SpvReflectShaderModule module{};
  explicit Reflection(const std::vector<uint32_t>& code){
   require(spvReflectCreateShaderModule2(SPV_REFLECT_MODULE_FLAG_NO_COPY,code.size()*4,code.data(),&module)==
           SPV_REFLECT_RESULT_SUCCESS,"无法解析 SPIR-V 反射信息");
  }
  ~Reflection(){spvReflectDestroyShaderModule(&module);}
 } source(code);
 const auto* entry=spvReflectGetEntryPoint(&source.module,name.c_str());
 require(entry&&unsigned(entry->shader_stage)==unsigned(stage),"SPIR-V 入口点或 Shader 阶段不匹配");
 Interface result;
 bool ambiguousWorld=false;
 if(stage==VK_SHADER_STAGE_COMPUTE_BIT){
  require(entry->execution_mode_count==1&&entry->execution_modes[0]==SpvExecutionModeLocalSize,
          "Compute Shader 需要固定工作组尺寸");
  result.localSize={entry->local_size.x,entry->local_size.y,entry->local_size.z};
 }
 for(unsigned i=0;i<source.module.capability_count;i++){
  result.capabilities.insert(source.module.capabilities[i].value);
 }
 for(size_t i=5;i<code.size();){
  const auto length=code[i]>>16;
  require(length&&length<=code.size()-i,"SPIR-V 指令长度无效");
  if((code[i]&0xffff)==SpvOpExtension){
   const auto* name=reinterpret_cast<const char*>(code.data()+i+1);
   const auto* nul=static_cast<const char*>(std::memchr(name,0,(length-1)*4));
   require(nul&&nul!=name,"SPIR-V 扩展名称无效");
   result.extensions.emplace(name,nul);
  }
  i+=length;
 }
 auto variables=[](auto& slots,uint32_t count,SpvReflectInterfaceVariable* const* rows){
  require(count<=128,"Shader 接口变量过多");
  for(uint32_t i=0;i<count;i++){
   const auto& row=*rows[i];
   if(row.decoration_flags&SPV_REFLECT_DECORATION_BUILT_IN)continue;
   require(row.format!=SPV_REFLECT_FORMAT_UNDEFINED&&!row.array.dims_count&&!row.member_count&&
           row.location<128&&row.numeric.matrix.column_count<=1,"Shader 接口包含无法验证的复合变量");
   const auto slot=Interface::Slot{row.location,row.component==UINT32_MAX?0:row.component};
   require(slots.emplace(slot,VkFormat(row.format)).second,"Shader 接口有重复位置");
  }
 };
 variables(result.input,entry->input_variable_count,entry->input_variables);
 variables(result.output,entry->output_variable_count,entry->output_variables);
 for(unsigned i=0;i<entry->descriptor_set_count;i++){
  const auto& set=entry->descriptor_sets[i];
  require(set.set<32&&set.binding_count<=128,"Shader 描述符超过上限");
  for(unsigned j=0;j<set.binding_count;j++){
   const auto& row=*set.bindings[j];
   const auto type=VkDescriptorType(row.descriptor_type);
   switch(type){
    case VK_DESCRIPTOR_TYPE_SAMPLER:case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:break;
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:break;
    case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
     require(stage==VK_SHADER_STAGE_COMPUTE_BIT,"该描述符类型仅支持 Compute Shader");
     break;
    default:throw std::runtime_error("Shader 需要暂不支持的描述符类型 "+std::to_string(type));
   }
   require(row.count&&row.count<=256,"不支持无固定长度的 Shader 描述符数组");
   if(type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER&&row.count==1&&!ambiguousWorld){
    const auto& block=row.block;
    for(unsigned k=0;k<block.member_count;k++){
     const auto& m=block.members[k];
     if(!m.type_description||!(m.type_description->type_flags&SPV_REFLECT_TYPE_FLAG_FLOAT)||
        m.numeric.scalar.width!=32||m.numeric.vector.component_count!=4||
        m.array.dims_count!=1||m.array.stride!=16||m.array.dims[0]<4||m.offset%16||
        m.offset>block.size||block.size-m.offset<64)continue;
     const std::string_view member=m.name?m.name:"";
     const bool sourceMatrix=stage==VK_SHADER_STAGE_VERTEX_BIT&&m.array.dims[0]==4&&
       (member=="hlslcc_mtx4x4unity_ObjectToWorld"||member=="unity_ObjectToWorld");
     const bool worldInput=stage==VK_SHADER_STAGE_COMPUTE_BIT&&set.set==0&&block.member_count==1&&
       block.type_description&&block.type_description->type_name&&
       std::string_view(block.type_description->type_name)=="WorldCB"&&m.offset==0&&
       readsWorldColumns(code,row.spirv_id);
     if(!sourceMatrix&&!worldInput)continue;
     if(result.world){result.world.reset();ambiguousWorld=true;break;}
     result.world=WorldUniform{set.set,row.binding,m.offset,m.word_offset.offset};
    }
   }
   const auto& image=row.image;
   const auto readOnly=SPV_REFLECT_DECORATION_NON_WRITABLE;
   Resource binding{type,row.count,row.block.size,unsigned(image.dim),image.depth,image.arrayed,image.ms,unsigned(image.image_format),
                    bool((row.decoration_flags|row.block.decoration_flags)&readOnly)||
                    (row.block.member_count&&std::all_of(row.block.members,row.block.members+row.block.member_count,
                     [=](const auto& member){return bool(member.decoration_flags&readOnly);} ))};
   if((type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER||type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE||
       type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)&&row.type_description){
    const auto& scalar=row.type_description->traits.numeric.scalar;
    const auto flags=row.type_description->type_flags;
    if(scalar.width==32){
     if(flags&SPV_REFLECT_TYPE_FLAG_INT){binding.sampledScalar=scalar.signedness?VK_FORMAT_R32_SINT:VK_FORMAT_R32_UINT;}
     if(flags&SPV_REFLECT_TYPE_FLAG_FLOAT){binding.sampledScalar=VK_FORMAT_R32_SFLOAT;}
    }
   }
   if(type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER&&row.block.member_count==1){
    const auto& member=row.block.members[0];
    if(!member.offset&&member.type_description){
     const auto& array=member.type_description->traits.array;
     if(array.dims_count==1&&array.dims[0]==SPV_REFLECT_ARRAY_DIM_RUNTIME){binding.structureStride=array.stride;}
    }
   }
   require(result.resources.emplace(Interface::Slot{set.set,row.binding},binding).second,
           "Shader 描述符重复，请显式指定 Vulkan set 和 binding");
  }
 }
 uint32_t count=0;
 require(spvReflectEnumerateEntryPointPushConstantBlocks(&source.module,name.c_str(),&count,nullptr)==SPV_REFLECT_RESULT_SUCCESS&&count<=4,
         "Shader push constant 无法校验");
 std::array<SpvReflectBlockVariable*,4> blocks{};
 if(count){
  require(spvReflectEnumerateEntryPointPushConstantBlocks(&source.module,name.c_str(),&count,blocks.data())==SPV_REFLECT_RESULT_SUCCESS,
          "Shader push constant 无法读取");
  for(unsigned i=0;i<count;i++){result.constants.emplace_back(blocks[i]->offset,blocks[i]->size);}
 }
 return result;
}
template<class Map>bool subset(const Map& want,const Map& have){
 return std::all_of(want.begin(),want.end(),[&](const auto& row){
  const auto it=have.find(row.first);return it!=have.end()&&it->second==row.second;
 });
}
struct ExtraBinding {
 unsigned binding;
 VkShaderStageFlags stages;
 Resource resource;
 uint32_t element=0;
};
// One Vulkan binding maps to consecutive D3D registers. Keep the Vulkan
// array index separate from the register used by the INI interpreter.
inline void appendDescriptors(const ExtraBinding& row,std::vector<VkDescriptorSetLayoutBinding>& bindings,
                              std::vector<ExtraBinding>& slots){
 const auto count=row.resource.count;
 require(count&&count<=maxExtraDescriptors&&slots.size()+count<=maxExtraDescriptors,"描述符数组超出独立资源槽上限");
 require(row.binding<1024&&row.binding%256+count<=256,"描述符数组跨越 HLSL 寄存器空间");
 bindings.push_back({row.binding,row.resource.type,count,row.stages,nullptr});
 for(uint32_t i=0;i<count;++i){
  for(const auto& prior:slots){
   require(prior.binding+prior.element!=row.binding+i||!(prior.stages&row.stages),
           "描述符数组与其他寄存器重叠");
  }
  slots.push_back({row.binding,row.stages,row.resource,i});
 }
}
inline bool supportedExtension(const std::string& extension){
 // Promoted to Vulkan 1.1, the minimum target of our offline compiler.
 return extension=="SPV_KHR_storage_buffer_storage_class";
}
inline bool iniParamsBinding(unsigned binding,const Resource& res){
 // The default XXMI Rendering.ini_params SRV at t120 is a Texture1D<float4>.
 return binding==120&&res.count==1&&res.type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE&&res.dimension==SpvDim1D&&
        res.sampledScalar==VK_FORMAT_R32_SFLOAT&&!res.depth&&!res.arrayed&&!res.multisampled;
}
inline bool dynamicIndexing(SpvCapability cap,const VkPhysicalDeviceFeatures& features){
 switch(cap){
  case SpvCapabilityUniformBufferArrayDynamicIndexing:return features.shaderUniformBufferArrayDynamicIndexing;
  case SpvCapabilityStorageBufferArrayDynamicIndexing:return features.shaderStorageBufferArrayDynamicIndexing;
  case SpvCapabilitySampledImageArrayDynamicIndexing:return features.shaderSampledImageArrayDynamicIndexing;
  case SpvCapabilityStorageImageArrayDynamicIndexing:return features.shaderStorageImageArrayDynamicIndexing;
  default:return false;
 }
}
inline void checkBindings(const Interface& shader,const Interface& game,VkShaderStageFlagBits stage,
                          unsigned appendSet,std::map<unsigned,ExtraBinding>& extra,const VkPhysicalDeviceFeatures& features={}){
 require(std::all_of(shader.capabilities.begin(),shader.capabilities.end(),[&](auto cap){
          return cap==SpvCapabilitySampledBuffer||cap==SpvCapabilitySampled1D||
                 cap==SpvCapabilityImageQuery||dynamicIndexing(cap,features)||game.capabilities.count(cap);
         })&&
         std::all_of(shader.extensions.begin(),shader.extensions.end(),[&](const auto& ext){
          return supportedExtension(ext)||game.extensions.count(ext);
         }),
         "Shader 需要原阶段未验证的 SPIR-V 能力或扩展");
 for(const auto& [slot,res]:shader.resources){
  const auto old=game.resources.find(slot);
  if(old==game.resources.end()&&slot.first==appendSet){
   require(res.count&&slot.second<1024,"新增描述符缺少固定长度或寄存器编号无效");
   if((res.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER&&!res.readOnly)||res.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE){
    require(stage==VK_SHADER_STAGE_FRAGMENT_BIT?features.fragmentStoresAndAtomics:features.vertexPipelineStoresAndAtomics,
            "设备未启用该图形阶段的存储写入");
   }
   const bool image=res.type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE||res.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
   require(!image||iniParamsBinding(slot.second,res)||((res.dimension==SpvDim2D||(res.dimension==SpvDimCube&&!res.arrayed))&&!res.depth&&!res.multisampled),
           "新增图像需要普通 2D 贴图或一维 IniParams");
   auto [entry,inserted]=extra.try_emplace(slot.second,ExtraBinding{slot.second,stage,res});
   require(inserted||(res.compatible(entry->second.resource)&&entry->second.resource.compatible(res)),
           "VS 和 PS 的新增描述符类型不同");
   entry->second.stages|=stage;
   continue;
  }
  require(old!=game.resources.end()&&res.compatible(old->second),
          "描述符 set="+std::to_string(slot.first)+" binding="+std::to_string(slot.second)+" 与游戏阶段不兼容");
 }
 require(shader.constants.empty()||shader.constants==game.constants,"Shader push constant 与游戏阶段不兼容");
}
struct Stage {
 std::vector<uint32_t> code;
 Interface bindings;
 bool positiveViewport=false;
 std::optional<int> quadRow{};
 std::optional<uint32_t> capturedHash{};
 std::shared_ptr<std::atomic<size_t>> capturedBytes;
 ~Stage(){if(capturedBytes){capturedBytes->fetch_sub(code.size()*4,std::memory_order_relaxed);}}
};
// Recognize procedural quads using offset.zw + uv * size.xy from the
// same IniParams texel. Only inspect imported VS modules at load time.
inline std::optional<int> quadParameterRow(const Stage& stage){
 if(!stage.positiveViewport||!stage.bindings.input.empty())return {};
 const auto binding=stage.bindings.resources.find({0,120});
 if(binding==stage.bindings.resources.end()||!iniParamsBinding(binding->first.second,binding->second))return {};
 try{
  const regex::Module m(stage.code,"main",SpvExecutionModelVertex);
  std::map<uint32_t,uint32_t> constants,loads,fetches,sizes,offsets,products;
  uint32_t params=0;
  bool vertexIndex=false;
  std::optional<int> result;
  for(const auto& x:m.instructions){
   if(x.is(SpvOpDecorate,4)){
    if(x[2]==SpvDecorationBuiltIn&&x[3]==SpvBuiltInVertexIndex)vertexIndex=true;
    if(x[2]==SpvDecorationBinding&&x[3]==binding->first.second)params=x[1];
   }else if(x.is(SpvOpConstant,4)){constants[x[2]]=x[3];}
   else if(x.is(SpvOpLoad,4)&&x[3]==params){loads[x[2]]=x[3];}
   else if((x[0]&65535)==SpvOpImageFetch&&loads.count(x[3])&&constants.count(x[4])){
    fetches[x[2]]=constants.at(x[4]);
   }else if(x.is(SpvOpVectorShuffle,7)&&x[3]==x[4]&&fetches.count(x[3])){
    if(x[5]==0&&x[6]==1)sizes[x[2]]=fetches.at(x[3]);
    if(x[5]==2&&x[6]==3)offsets[x[2]]=fetches.at(x[3]);
   }else if(x.is(SpvOpFMul,5)){
    for(unsigned k:{3u,4u})if(sizes.count(x[k]))products[x[2]]=sizes.at(x[k]);
   }else if(x.is(SpvOpFAdd,5)){
    for(unsigned k:{3u,4u}){
     const auto a=offsets.find(x[k]),b=products.find(x[7-k]);
     if(a==offsets.end()||b==products.end()||a->second!=b->second)continue;
     if(a->second>INT32_MAX||(result&&unsigned(*result)!=a->second))return {};
     result=int(a->second);
    }
   }
  }
  return vertexIndex?result:std::nullopt;
 }catch(const std::runtime_error&){return {};}
}
using StagePtr=std::shared_ptr<const Stage>;
inline void useTypedBufferViewFormats(std::vector<uint32_t>& code){
 for(size_t at=5;at<code.size();){
  const auto words=code[at]>>16;
  require(words&&words<=code.size()-at,"SPIR-V 指令长度无效");
  // HLSL Buffer<T> takes its texel encoding from the SRV. Some glslang versions
  // declare a 32-bit element format even when the INI binds packed R8 or R16.
  if((code[at]&0xffff)==SpvOpTypeImage&&words==9&&code[at+3]==SpvDimBuffer&&code[at+7]==1){
   code[at+8]=SpvImageFormatUnknown;
  }
  at+=words;
 }
}
// Some mobile compilers crash while lowering a by-value image argument.
// Keep the descriptor identity at the call site and load it in the callee.
// This runs on imported modules before reflection, including cached packages.
inline void normalizeShaderArguments(std::vector<uint32_t>& code,VkShaderStageFlagBits stage){
 std::set<uint32_t> opaque;
 bool needed=false;
 for(size_t i=5;i<code.size();){
  const unsigned n=code[i]>>16,op=code[i]&65535;
  require(n&&n<=code.size()-i,"SPIR-V 参数指令长度无效");
  if(n>=2&&(op==SpvOpTypeImage||op==SpvOpTypeSampler||op==SpvOpTypeSampledImage))opaque.insert(code[i+1]);
  if(op==SpvOpFunctionParameter&&n==3&&opaque.count(code[i+1])){needed=true;break;}
  i+=n;
 }
 if(!needed)return;
 const auto execution=stage==VK_SHADER_STAGE_VERTEX_BIT?SpvExecutionModelVertex:
                      stage==VK_SHADER_STAGE_FRAGMENT_BIT?SpvExecutionModelFragment:
                      stage==VK_SHADER_STAGE_GEOMETRY_BIT?SpvExecutionModelGeometry:SpvExecutionModelGLCompute;
 regex::Module module(code,"main",execution);
 const auto& ops=module.instructions;
 std::map<uint32_t,uint32_t> pointers,globals,origins;
 std::map<std::vector<uint32_t>,uint32_t> types;
 for(size_t i=module.types;i<module.function;++i){
  const auto& x=ops[i];
  if(x.is(SpvOpTypePointer,4)&&x[2]==SpvStorageClassUniformConstant&&opaque.count(x[3]))pointers[x[3]]=x[1];
  if(x.is(SpvOpVariable,4)&&x[3]==SpvStorageClassUniformConstant)globals[x[2]]=x[1];
  if((x[0]&65535)==SpvOpTypeFunction&&x.length>=3)types.emplace(std::vector<uint32_t>(x.words+2,x.words+x.length),x[1]);
 }
 regex::Module::Replacements edits;
 regex::Module::Insertions after;
 std::vector<uint32_t> declarations;
 std::map<uint32_t,std::vector<unsigned>> arguments;
 for(size_t i=module.function;i<ops.size();++i){
  const auto& fn=ops[i];
  if(!fn.is(SpvOpFunction,5))continue;
  std::vector<uint32_t> signature{fn[1]},loads;
  size_t j=i+1;
  for(;j<ops.size()&&ops[j].is(SpvOpFunctionParameter,3);++j){
   const auto& param=ops[j];
   if(!opaque.count(param[1])){signature.push_back(param[1]);continue;}
   const auto ptr=pointers.find(param[1]);
   require(ptr!=pointers.end(),"Shader 纹理参数缺少 UniformConstant 指针类型");
   arguments[fn[2]].push_back(unsigned(signature.size()+3));
   signature.push_back(ptr->second);
   const auto id=module.bounds++;
   edits[{j,1}]=ptr->second;edits[{j,2}]=id;
   origins[param[2]]=id;
   loads.insert(loads.end(),{(4u<<16)|SpvOpLoad,param[1],param[2],id});
  }
  if(loads.empty())continue;
  require(j<ops.size()&&ops[j].is(SpvOpLabel,2),"Shader 纹理参数缺少函数入口");
  while(j+1<ops.size()){
   const auto op=ops[j+1][0]&65535;
   if(op!=SpvOpVariable&&op!=SpvOpLine&&op!=SpvOpNoLine)break;
   ++j;
  }
  after.emplace(j,std::move(loads));
  const auto [type,added]=types.try_emplace(signature,module.bounds);
  if(added){
   ++module.bounds;
   declarations.insert(declarations.end(),{(uint32_t(signature.size()+2)<<16)|SpvOpTypeFunction,type->second});
   declarations.insert(declarations.end(),signature.begin(),signature.end());
  }
  edits[{i,4}]=type->second;
 }
 for(size_t i=module.function;i<ops.size();++i){
  const auto& x=ops[i];
  if(x.is(SpvOpLoad,4)&&opaque.count(x[1])){
   const auto global=globals.find(x[3]);
   const auto ptr=pointers.find(x[1]);
   if(global!=globals.end()&&ptr!=pointers.end()&&global->second==ptr->second)origins[x[2]]=x[3];
  }
  if(x.is(SpvOpCopyObject,4)&&origins.count(x[3]))origins[x[2]]=origins.at(x[3]);
  if((x[0]&65535)!=SpvOpFunctionCall)continue;
  const auto call=arguments.find(x[3]);
  if(call==arguments.end())continue;
  for(auto operand:call->second){
   const auto origin=origins.find(x[operand]);
   require(origin!=origins.end(),"Shader 纹理参数来源不确定，保留原版绘制");
   edits[{i,operand}]=origin->second;
  }
 }
 require(!arguments.empty(),"Shader 纹理参数布局无法验证");
 code=module.rewrite({},declarations,{},after,edits);
}
struct Blend {
 struct Factors {VkBlendOp op;VkBlendFactor src,dst;};
 std::optional<Factors> color,alpha;
 std::optional<VkColorComponentFlags> mask;
 bool disable=false;
 bool active()const{return color||alpha||mask||disable;}
};
struct State {
 std::array<Blend,8> blend{};
 std::array<std::optional<float>,4> blendFactors{};
 std::optional<VkBool32> coverage,depthEnable,depthWrite,stencilEnable;
 std::optional<VkCompareOp> depthCompare;
 std::optional<VkCullModeFlags> cull;
 std::optional<VkFrontFace> front;
 std::optional<VkPrimitiveTopology> topology;
 std::optional<VkStencilOpState> stencilFront,stencilBack;
 std::optional<uint32_t> stencilRead,stencilWrite,stencilRef;
 std::optional<VkSampleMask> sampleMask;
 bool blendTouched=false,depthTouched=false,rasterTouched=false,blendMerge=false,depthMerge=false,rasterMerge=false;
};
struct Shader {
 uint64_t version=0;
 StagePtr vertex,fragment;
 StagePtr compute{};
 StagePtr geometry{};
 VkShaderStageFlags disabledStages=0;
 State state;
 std::string reason;
 unsigned regexEffect=0;
 bool guardedCoverage=false;
 bool boundedTextLayout=false;
 bool cpuText=false;
 std::shared_ptr<const offset::Spec> offsetPatch{};
};
using ShaderPtr=std::shared_ptr<const Shader>;
inline bool boolValue(const std::string& value){
 if(value=="true"||value=="on"||value=="yes"||value=="1")return true;
 if(value=="false"||value=="off"||value=="no"||value=="0")return false;
 throw std::runtime_error("无效的布尔值 "+value);
}
inline uint32_t uintValue(const std::string& value,int base,uint32_t max){
 const auto offset=migoto::startsWith(value,"0x")?2:0;
 uint32_t out=0;
 const auto next=std::from_chars(value.data()+offset,value.data()+value.size(),out,base);
 require(next.ec==std::errc{}&&next.ptr==value.data()+value.size()&&out<=max,"无效的数值 "+value);
 return out;
}
template<class T>inline T named(const std::map<std::string,T>& values,std::string name,const char* prefix){
 if(migoto::startsWith(name,prefix)){name.erase(0,std::strlen(prefix));}
 const auto it=values.find(name);require(it!=values.end(),"未支持的渲染状态值 "+name);return it->second;
}
inline VkCompareOp compare(const std::string& value){
 static const std::map<std::string,VkCompareOp> values{
  {"never",VK_COMPARE_OP_NEVER},{"less",VK_COMPARE_OP_LESS},{"equal",VK_COMPARE_OP_EQUAL},
  {"less_equal",VK_COMPARE_OP_LESS_OR_EQUAL},{"greater",VK_COMPARE_OP_GREATER},{"not_equal",VK_COMPARE_OP_NOT_EQUAL},
  {"greater_equal",VK_COMPARE_OP_GREATER_OR_EQUAL},{"always",VK_COMPARE_OP_ALWAYS}
 };
 return named(values,value,"d3d11_comparison_");
}
inline VkStencilOpState stencil(const std::string& value){
 static const std::map<std::string,VkStencilOp> values{
  {"keep",VK_STENCIL_OP_KEEP},{"zero",VK_STENCIL_OP_ZERO},{"replace",VK_STENCIL_OP_REPLACE},
  {"incr_sat",VK_STENCIL_OP_INCREMENT_AND_CLAMP},{"decr_sat",VK_STENCIL_OP_DECREMENT_AND_CLAMP},
  {"invert",VK_STENCIL_OP_INVERT},{"incr",VK_STENCIL_OP_INCREMENT_AND_WRAP},{"decr",VK_STENCIL_OP_DECREMENT_AND_WRAP}
 };
 std::istringstream in(value);
 std::string func,pass,depth,fail,tail;
 require(bool(in>>func>>pass>>depth>>fail)&&!(in>>tail),"Stencil 需要比较、通过、深度失败和模板失败四项");
 const char* prefix="d3d11_stencil_op_";
 return {named(values,fail,prefix),named(values,pass,prefix),named(values,depth,prefix),compare(func),0,0,0};
}
inline Blend::Factors blendFactors(const std::string& value,bool alpha){
 static const std::map<std::string,VkBlendOp> operations{
  {"add",VK_BLEND_OP_ADD},{"subtract",VK_BLEND_OP_SUBTRACT},{"rev_subtract",VK_BLEND_OP_REVERSE_SUBTRACT},
  {"min",VK_BLEND_OP_MIN},{"max",VK_BLEND_OP_MAX}
 };
 static const std::map<std::string,VkBlendFactor> factors{
  {"zero",VK_BLEND_FACTOR_ZERO},{"one",VK_BLEND_FACTOR_ONE},
  {"src_color",VK_BLEND_FACTOR_SRC_COLOR},{"inv_src_color",VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR},
  {"dest_color",VK_BLEND_FACTOR_DST_COLOR},{"inv_dest_color",VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR},
  {"src_alpha",VK_BLEND_FACTOR_SRC_ALPHA},{"inv_src_alpha",VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA},
  {"dest_alpha",VK_BLEND_FACTOR_DST_ALPHA},{"inv_dest_alpha",VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA},
  {"src_alpha_sat",VK_BLEND_FACTOR_SRC_ALPHA_SATURATE},
  {"blend_factor",VK_BLEND_FACTOR_CONSTANT_COLOR},{"inv_blend_factor",VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR}
 };
 std::istringstream in(value);
 std::string op,src,dst,tail;
 require(bool(in>>op>>src>>dst)&&!(in>>tail),"Blend 需要操作、源和目标三个参数");
 auto factor=[&](const std::string& name){
  const auto n=named(factors,name,"d3d11_blend_");
  if(!alpha)return n;
  require(n!=VK_BLEND_FACTOR_SRC_COLOR&&n!=VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR&&n!=VK_BLEND_FACTOR_DST_COLOR&&
          n!=VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR&&n!=VK_BLEND_FACTOR_SRC_ALPHA_SATURATE,"Alpha 混合因子不兼容");
  if(n==VK_BLEND_FACTOR_CONSTANT_COLOR)return VK_BLEND_FACTOR_CONSTANT_ALPHA;
  if(n==VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR)return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
  return n;
 };
 return {named(operations,op,"d3d11_blend_op_"),factor(src),factor(dst)};
}
inline State parseState(const migoto::Section& section){
 State state;
 std::map<std::string,std::string> values;
 for(const auto& line:section.lines){
  const auto name=migoto::lower(line.key);
  if(migoto::customShaderSetting(name)){values.try_emplace(name,migoto::lower(migoto::trim(line.val)));}
 }
 for(const auto& [key,value]:values){
  if(key=="vs"||key=="ps"||key=="cs"||key=="gs")continue;
  if((key=="hs"||key=="ds")&&value=="null")continue;
  if(key=="max_executions_per_frame"&&migoto::descriptorNumber(value))continue;  // Enforced by CustomShaderRun.
  if(key=="blend_state_merge"){state.blendMerge=boolValue(value);}
  else if(key=="depth_stencil_state_merge"){state.depthMerge=boolValue(value);}
  else if(key=="rasterizer_state_merge"){state.rasterMerge=boolValue(value);}
  else if(key=="depth_enable"){state.depthEnable=boolValue(value);state.depthTouched=true;}
  else if(key=="depth_write_mask"){
   require(value=="all"||value=="zero"||value=="d3d11_depth_write_mask_all"||value=="d3d11_depth_write_mask_zero","无效的 depth_write_mask");
   state.depthWrite=value=="all"||value=="d3d11_depth_write_mask_all";state.depthTouched=true;
  }else if(key=="depth_func"){state.depthCompare=compare(value);state.depthTouched=true;}
  else if(key=="stencil_enable"){state.stencilEnable=boolValue(value);state.depthTouched=true;}
  else if(key=="stencil_front"){state.stencilFront=stencil(value);state.depthTouched=true;}
  else if(key=="stencil_back"){state.stencilBack=stencil(value);state.depthTouched=true;}
  else if(key=="stencil_read_mask"){state.stencilRead=uintValue(value,16,255);state.depthTouched=true;}
  else if(key=="stencil_write_mask"){state.stencilWrite=uintValue(value,16,255);state.depthTouched=true;}
  else if(key=="stencil_ref"){state.stencilRef=uintValue(value,10,255);state.depthTouched=true;}
  else if(key=="cull"){
   static const std::map<std::string,VkCullModeFlags> modes{{"none",VK_CULL_MODE_NONE},{"front",VK_CULL_MODE_FRONT_BIT},{"back",VK_CULL_MODE_BACK_BIT}};
   state.cull=named(modes,value,"d3d11_cull_");state.rasterTouched=true;
  }else if(key=="front"){
   require(value=="clockwise"||value=="counterclockwise","无效的 front");
   state.front=value=="clockwise"?VK_FRONT_FACE_CLOCKWISE:VK_FRONT_FACE_COUNTER_CLOCKWISE;state.rasterTouched=true;
  }else if(key=="topology"){
   static const std::map<std::string,VkPrimitiveTopology> modes{
    {"point_list",VK_PRIMITIVE_TOPOLOGY_POINT_LIST},{"pointlist",VK_PRIMITIVE_TOPOLOGY_POINT_LIST},
    {"line_list",VK_PRIMITIVE_TOPOLOGY_LINE_LIST},{"linelist",VK_PRIMITIVE_TOPOLOGY_LINE_LIST},
    {"line_strip",VK_PRIMITIVE_TOPOLOGY_LINE_STRIP},{"linestrip",VK_PRIMITIVE_TOPOLOGY_LINE_STRIP},
    {"triangle_list",VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST},{"trianglelist",VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST},
    {"triangle_strip",VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP},{"trianglestrip",VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP}};
   state.topology=named(modes,value,"d3d11_primitive_topology_");
  }else if(key=="scissor_enable"&&boolValue(value)){
   // The original Vulkan pipeline already clips to its scissor.
  }else if(key=="alpha_to_coverage"){state.coverage=boolValue(value);state.blendTouched=true;}
  else if(key=="sample_mask"){state.sampleMask=uintValue(value,16,UINT32_MAX);state.blendTouched=true;}
  else if(migoto::startsWith(key,"blend_factor[")&&key.back()==']'){
   const auto index=uintValue(key.substr(13,key.size()-14),10,3);
   std::istringstream in(value);
   float factor=0;
   std::string trailing;
   require(bool(in>>factor)&&std::isfinite(factor)&&!(in>>trailing),"无效的混合常量");
   state.blendFactors[index]=factor;state.blendTouched=true;
  }
  else{
   const auto bracket=key.find('[');
   const auto name=key.substr(0,bracket);
   require(name=="blend"||name=="alpha"||name=="mask","CustomShader 暂不支持 "+key+" = "+value);
   state.blendTouched=true;
   unsigned first=0,last=state.blend.size();
   if(bracket!=key.npos){
    require(key.back()==']',"无效的颜色附件索引");
    first=uintValue(key.substr(bracket+1,key.size()-bracket-2),10,7);last=first+1;
   }
   for(unsigned i=first;i<last;i++){
    auto& target=state.blend[i];
    if(name=="mask"){target.mask=uintValue(value,16,15);}
    else if(name=="alpha"){target.alpha=blendFactors(value,true);}
    else if(value=="disable"){target.disable=true;target.color.reset();}
    else{target.color=blendFactors(value,false);target.disable=false;}
   }
  }
 }
 return state;
}

struct Attachments {
 std::vector<VkFormat> color;
 VkFormat depth=VK_FORMAT_UNDEFINED,stencil=VK_FORMAT_UNDEFINED;
 bool legacyWithoutRateAttachment=false;
};
struct RenderTargetLayout {
 Attachments formats;
 VkSampleCountFlagBits samples=VK_SAMPLE_COUNT_1_BIT;
 bool detached=false;
 std::array<uint32_t,2> standaloneExtent{};
 VkImageAspectFlags readOnlyAspects=0;
 auto key()const{return std::tie(formats.color,formats.depth,formats.stencil,samples,detached,standaloneExtent,readOnlyAspects);}
 bool operator<(const RenderTargetLayout& other)const{return key()<other.key();}
};
struct RenderTarget {
 RenderTargetLayout layout;
 VkRenderPass pass{};
};
struct GraphicsStage {
 VkPipelineShaderStageCreateInfo state{};
 StagePtr module;
 std::string entry;
 std::vector<VkSpecializationMapEntry> entries;
 std::vector<uint8_t> specialization;
 mutable std::once_flag reflectionOnce;
 mutable Interface reflection;
 const Interface& bindings()const{
  std::call_once(reflectionOnce,[&]{reflection=reflect(module->code,entry,state.stage);});
  return reflection;
 }
};
struct SetLayout {
 VkDescriptorSetLayout handle{};
 std::vector<VkDescriptorSetLayoutBinding> bindings;
 std::atomic<bool> alive{true};
};
struct PipelineLayout {
 std::vector<std::shared_ptr<const SetLayout>> sets;
 std::vector<VkPushConstantRange> push;
 bool incompatibleSetZero(const PipelineLayout& other)const{
  if(this==&other||sets.empty()||other.sets.empty())return false;
  if(push.size()!=other.push.size())return true;
  for(const auto& range:push){
   if(std::none_of(other.push.begin(),other.push.end(),[&](const auto& r){
    return r.offset==range.offset&&r.size==range.size&&r.stageFlags==range.stageFlags;
   }))return true;
  }
  if(sets.front()==other.sets.front())return false;
  const auto& a=sets.front()->bindings;
  const auto& b=other.sets.front()->bindings;
  if(a.size()!=b.size())return true;
  // Bindings are ordered by number during capture. Immutable sampler identity is unknown.
  for(size_t i=0;i<a.size();++i){
   if(std::tie(a[i].binding,a[i].descriptorType,a[i].descriptorCount,a[i].stageFlags)!=
      std::tie(b[i].binding,b[i].descriptorType,b[i].descriptorCount,b[i].stageFlags))return true;
  }
  return false;
 }
};
struct Graphics {
 VkGraphicsPipelineCreateInfo state{};
 VkPipelineRenderingCreateInfo rendering{};
 bool dynamicRendering=false;
 bool reportedRegexAttachments=false; // accessed under the command tracker lock
 std::optional<bool> texFxOutline;
 std::optional<bool> readOnlySceneShaders;
 std::optional<bool> splitTriangleDraw;
 std::atomic<bool> alive{true};
 std::shared_ptr<const PipelineLayout> layout;
 Attachments attachments;
 std::array<GraphicsStage,2> stages;
 VkPipelineVertexInputStateCreateInfo vertex{};
 std::vector<VkVertexInputBindingDescription> bindings;
 std::vector<VkVertexInputAttributeDescription> attributes;
 VkPipelineInputAssemblyStateCreateInfo assembly{};
 VkPipelineViewportStateCreateInfo viewport{};
 std::vector<VkViewport> viewports;
 std::vector<VkRect2D> scissors;
 VkPipelineRasterizationStateCreateInfo raster{};
 VkPipelineMultisampleStateCreateInfo samples{};
 std::vector<VkSampleMask> sampleMask;
 VkPipelineDepthStencilStateCreateInfo depth{};
 bool depthPresent=false;
 VkPipelineColorBlendStateCreateInfo blend{};
 std::vector<VkPipelineColorBlendAttachmentState> blends;
 VkPipelineDynamicStateCreateInfo dynamic{};
 std::vector<VkDynamicState> dynamicStates;
 bool dynamicViewport=false,dynamicViewportCount=false;

 template<class T>static bool copy(std::vector<T>& out,const T* values,size_t count,size_t max){
  if(count>max)return false;
  if(values&&count){out.assign(values,values+count);}
  return values||!count;
 }
 static std::shared_ptr<Graphics> capture(const VkGraphicsPipelineCreateInfo& p,
                        const std::map<VkShaderModule,StagePtr>& modules,const Attachments* known){
  constexpr VkPipelineCreateFlags accepted=VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT|
    VK_PIPELINE_CREATE_ALLOW_DERIVATIVES_BIT|VK_PIPELINE_CREATE_DERIVATIVE_BIT|
    VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT|VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT;
  if(p.flags&~accepted||!p.pStages||p.stageCount!=2||!p.layout||p.pTessellationState||
     !p.pVertexInputState||!p.pInputAssemblyState||!p.pViewportState||!p.pRasterizationState||
     !p.pMultisampleState||!p.pColorBlendState||p.pRasterizationState->rasterizerDiscardEnable)return {};
  auto out=std::make_shared<Graphics>();
  if(p.pNext){
   const auto* extra=static_cast<const VkBaseInStructure*>(p.pNext);
   if(p.renderPass||extra->sType!=VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO||extra->pNext)return {};
   out->rendering=*static_cast<const VkPipelineRenderingCreateInfo*>(p.pNext);
   const auto& r=out->rendering;
   if(!copy(out->attachments.color,r.pColorAttachmentFormats,r.colorAttachmentCount,8))return {};
   out->attachments.depth=r.depthAttachmentFormat;out->attachments.stencil=r.stencilAttachmentFormat;
   out->rendering.pColorAttachmentFormats=nullptr;
   out->dynamicRendering=true;
  }else{
   if(!p.renderPass)return {};
   if(known){out->attachments=*known;}
  }
  for(unsigned i=0;i<2;i++){
   const auto& src=p.pStages[i];
   auto& stage=out->stages[src.stage==VK_SHADER_STAGE_VERTEX_BIT?0:1];
   if(stage.module||(src.stage!=VK_SHADER_STAGE_VERTEX_BIT&&src.stage!=VK_SHADER_STAGE_FRAGMENT_BIT)||
      src.pNext||src.flags||!src.pName)return {};
   const auto found=modules.find(src.module);
   if(found==modules.end())return {};
   stage.module=found->second;stage.entry=src.pName;
   stage.state=src;stage.state.module={};stage.state.pName=nullptr;stage.state.pSpecializationInfo=nullptr;
   if(const auto* s=src.pSpecializationInfo){
    if(!copy(stage.entries,s->pMapEntries,s->mapEntryCount,128)||
       !copy(stage.specialization,static_cast<const uint8_t*>(s->pData),s->dataSize,65536))return {};
   }
  }
  out->vertex=*p.pVertexInputState;out->assembly=*p.pInputAssemblyState;out->viewport=*p.pViewportState;
  out->raster=*p.pRasterizationState;out->samples=*p.pMultisampleState;out->blend=*p.pColorBlendState;
  if(p.pDepthStencilState){out->depth=*p.pDepthStencilState;out->depthPresent=true;}
  if(p.pDynamicState){out->dynamic=*p.pDynamicState;}
  if(out->vertex.pNext||out->assembly.pNext||out->viewport.pNext||out->raster.pNext||
     out->samples.pNext||out->depth.pNext||out->blend.pNext||out->dynamic.pNext||
     !copy(out->bindings,out->vertex.pVertexBindingDescriptions,out->vertex.vertexBindingDescriptionCount,32)||
     !copy(out->attributes,out->vertex.pVertexAttributeDescriptions,out->vertex.vertexAttributeDescriptionCount,64)||
     !copy(out->blends,out->blend.pAttachments,out->blend.attachmentCount,8)||
     !copy(out->dynamicStates,out->dynamic.pDynamicStates,out->dynamic.dynamicStateCount,64))return {};
  if(out->viewport.pViewports&&!copy(out->viewports,out->viewport.pViewports,out->viewport.viewportCount,32))return {};
  if(out->viewport.pScissors&&!copy(out->scissors,out->viewport.pScissors,out->viewport.scissorCount,32))return {};
  if(out->samples.pSampleMask&&!copy(out->sampleMask,out->samples.pSampleMask,(unsigned(out->samples.rasterizationSamples)+31)/32,2))return {};
  out->vertex.pVertexBindingDescriptions=nullptr;out->vertex.pVertexAttributeDescriptions=nullptr;
  out->dynamicViewportCount=std::find(out->dynamicStates.begin(),out->dynamicStates.end(),VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT)!=out->dynamicStates.end();
  out->dynamicViewport=out->dynamicViewportCount||std::find(out->dynamicStates.begin(),out->dynamicStates.end(),VK_DYNAMIC_STATE_VIEWPORT)!=out->dynamicStates.end();
  out->viewport.pViewports=nullptr;out->viewport.pScissors=nullptr;out->samples.pSampleMask=nullptr;
  out->blend.pAttachments=nullptr;out->dynamic.pDynamicStates=nullptr;
  out->state.sType=p.sType;out->state.layout=p.layout;out->state.renderPass=p.renderPass;out->state.subpass=p.subpass;
  out->state.flags=p.flags&VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT;
  out->state.basePipelineIndex=-1;
  return out;
 }
};
struct BuildApi {
 PFN_vkCreateShaderModule createModule=nullptr;
 PFN_vkDestroyShaderModule destroyModule=nullptr;
 PFN_vkCreateGraphicsPipelines createPipeline=nullptr;
 PFN_vkDestroyPipeline destroyPipeline=nullptr;
 PFN_vkGetPhysicalDeviceFormatProperties format=nullptr;
 PFN_vkCreateDescriptorSetLayout createSetLayout=nullptr;
 PFN_vkDestroyDescriptorSetLayout destroySetLayout=nullptr;
 PFN_vkCreatePipelineLayout createLayout=nullptr;
 PFN_vkDestroyPipelineLayout destroyLayout=nullptr;
 PFN_vkGetPhysicalDeviceProperties properties=nullptr;
 const char* descriptorGuard=nullptr;
 PFN_vkCreateComputePipelines createCompute=nullptr;
 VkPhysicalDeviceFeatures features{};
};
struct Variant {
 VkPipeline handle{};
 std::string reason;
 VkPipelineLayout layout{};
 VkDescriptorSetLayout setLayout{};
 unsigned set=0;
 std::vector<ExtraBinding> extra{};
 unsigned regexChannels=0;
 unsigned positiveViewports=0;
 bool viewportWithCount=false;
};
inline bool regexStageCandidate(const Shader& shader){
 // Extra descriptors on a replacement stage need a combined layout. Until
 // then only borrow the game's already-bound registers, confirmed by reflection.
 if(shader.geometry||shader.disabledStages&(VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT))return false;
 for(const auto& stage:{shader.vertex,shader.fragment}){
  if(stage)for(const auto& row:stage->bindings.resources){
   if(row.second.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE||
      (row.second.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER&&!row.second.readOnly))return false;
  }
 }
 return true;
}
inline void mergeRegex(unsigned& effect,bool& guarded,const Shader& shader){
 if(!shader.regexEffect)return;
 require(!effect||(effect==shader.regexEffect&&guarded==shader.guardedCoverage),
         "ShaderRegex 修改同一输出的数据流或覆盖率约束冲突");
 effect=shader.regexEffect;guarded=shader.guardedCoverage;
}
inline bool regexHdr(const std::vector<VkFormat>& color){
 return color.size()==1&&color[0]==VK_FORMAT_B10G11R11_UFLOAT_PACK32;
}
inline bool regexGbuffer(const std::vector<VkFormat>& color){
 return color.size()==3&&(color[1]==VK_FORMAT_R8G8B8A8_SRGB||color[1]==VK_FORMAT_B8G8R8A8_SRGB);
}
// ShaderRegex edits the game's output at its original location and encoding. Unbound locations discard their writes.
inline const char* regexTargetError(const Graphics& game,const RenderTargetLayout& target,bool layer=false){
 if(target.samples!=game.samples.rasterizationSamples)return "ShaderRegex 离屏采样数与原版不同";
 const auto count=game.attachments.color.size();
 if(layer){
  if(!target.detached||!regexGbuffer(game.attachments.color)||target.samples!=VK_SAMPLE_COUNT_1_BIT||
     target.formats.depth==VK_FORMAT_UNDEFINED||target.formats.depth!=game.attachments.depth||
     target.formats.color.size()!=count+1||target.formats.color[1]==VK_FORMAT_UNDEFINED){
   return "TexFx 透明层需要独立的原版颜色与深度附件及额外覆盖率输出";
  }
  const auto coverage=target.formats.color.back();
  if(coverage!=VK_FORMAT_R8G8B8A8_UNORM&&coverage!=VK_FORMAT_R16G16B16A16_SFLOAT){
   return "TexFx 透明层覆盖率附件需要线性 RGBA 格式";
  }
 }
 bool retained=false;
 for(size_t slot=0;slot<target.formats.color.size();++slot){
  if(layer&&slot==count)break;
  const auto format=target.formats.color[slot];
  if(format==VK_FORMAT_UNDEFINED)continue;
  if(slot>=game.attachments.color.size()||format!=game.attachments.color[slot])return "ShaderRegex 离屏颜色槽的格式或位置与原版不同";
  retained=true;
 }
 return retained?nullptr:"ShaderRegex 离屏绘制缺少可核对的颜色输出";
}
inline void release(VkDevice device,const BuildApi& api,const Variant& variant){
 if(variant.handle){api.destroyPipeline(device,variant.handle,nullptr);}
 if(variant.layout){api.destroyLayout(device,variant.layout,nullptr);}
 if(variant.setLayout){api.destroySetLayout(device,variant.setLayout,nullptr);}
}
inline void validateDescriptorLimits(const PipelineLayout& layout,const std::vector<VkDescriptorSetLayoutBinding>& extra,
                                     const VkPhysicalDeviceLimits& limits){
 using Counts=std::array<uint64_t,6>; // Samplers, UBOs, SSBOs, sampled images, all resources, storage images.
 std::array<Counts,5> counts{};
 auto add=[&](const auto& b){
  auto count=[&](Counts& total){
   const auto n=b.descriptorCount;
   switch(b.descriptorType){
    case VK_DESCRIPTOR_TYPE_SAMPLER:total[0]+=n;break;
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:total[1]+=n;break;
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:total[2]+=n;break;
    case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:total[0]+=n;[[fallthrough]];
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:total[3]+=n;break;
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:total[5]+=n;break;
    case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:break;
    default:throw std::runtime_error("原始描述符类型无法验证设备上限");
   }
   if(b.descriptorType!=VK_DESCRIPTOR_TYPE_SAMPLER){total[4]+=n;}
  };
  count(counts[0]);
  if(b.stageFlags&VK_SHADER_STAGE_VERTEX_BIT){count(counts[1]);}
  if(b.stageFlags&VK_SHADER_STAGE_FRAGMENT_BIT){count(counts[2]);}
  if(b.stageFlags&VK_SHADER_STAGE_COMPUTE_BIT){count(counts[3]);}
  if(b.stageFlags&VK_SHADER_STAGE_GEOMETRY_BIT){count(counts[4]);}
 };
 for(const auto& set:layout.sets){for(const auto& binding:set->bindings){add(binding);}}
 for(const auto& binding:extra){add(binding);}
 const Counts setMax{limits.maxDescriptorSetSamplers,limits.maxDescriptorSetUniformBuffers,
                     limits.maxDescriptorSetStorageBuffers,limits.maxDescriptorSetSampledImages,UINT64_MAX,
                     limits.maxDescriptorSetStorageImages};
 const Counts stageMax{limits.maxPerStageDescriptorSamplers,limits.maxPerStageDescriptorUniformBuffers,
                       limits.maxPerStageDescriptorStorageBuffers,limits.maxPerStageDescriptorSampledImages,limits.maxPerStageResources,
                       limits.maxPerStageDescriptorStorageImages};
 for(unsigned i=0;i<counts.size();i++){
  for(unsigned j=0;j<counts[i].size();j++){require(counts[i][j]<=(i?stageMax:setMax)[j],"新增描述符超过设备管线限制");}
 }
}
inline bool relocateWorld(const Stage& input,uint32_t offset,Stage& output){
 const auto& source=input.bindings.world;
 if(!source||offset%16||offset>16384-64||source->offsetWord>=input.code.size()||
    source->offsetWord<4||input.code[source->offsetWord]!=0)return false;
 const auto* op=input.code.data()+source->offsetWord-4;
 if(op[0]!=((5u<<16)|SpvOpMemberDecorate)||op[2]!=0||op[3]!=SpvDecorationOffset)return false;
 output.code=input.code;
 output.code[source->offsetWord]=offset;
 output.bindings=reflect(output.code,"main",VK_SHADER_STAGE_COMPUTE_BIT);
 const auto resource=output.bindings.resources.find({source->set,source->binding});
 return resource!=output.bindings.resources.end()&&resource->second.bytes>=offset+64;
}
inline Variant createCompute(VkDevice device,VkPhysicalDevice physical,const Stage& stage,const BuildApi& api){
 Variant out;
 VkShaderModule module{};
 try{
  require(physical&&api.properties&&api.createCompute&&api.createModule&&api.destroyModule&&
          api.createLayout&&api.destroyLayout&&api.destroyPipeline,"缺少 Vulkan Compute 管线入口");
  const auto& reflection=stage.bindings;
  require(reflection.constants.empty(),"Compute push constant 缺少可验证的参数来源");
  for(const auto& extension:reflection.extensions){
   require(supportedExtension(extension),"Compute 未验证的 SPIR-V 扩展 "+extension);
  }
  for(const auto cap:reflection.capabilities){
   require(cap==SpvCapabilityShader||cap==SpvCapabilityImageQuery||cap==SpvCapabilitySampledBuffer||cap==SpvCapabilityImageBuffer||
           cap==SpvCapabilitySampled1D||dynamicIndexing(cap,api.features),"Compute SPIR-V 能力未验证 "+std::to_string(cap));
  }
  VkPhysicalDeviceProperties props{};api.properties(physical,&props);
  uint64_t invocations=1;
  for(unsigned i=0;i<reflection.localSize.size();i++){
   const auto n=reflection.localSize[i];
   require(n&&n<=props.limits.maxComputeWorkGroupSize[i]&&
           invocations<=props.limits.maxComputeWorkGroupInvocations/n,"Compute 工作组尺寸超过设备限制");
   invocations*=n;
  }
  require(reflection.resources.size()<=maxExtraDescriptors,"Compute 描述符数量超过支持范围");
  std::vector<VkDescriptorSetLayoutBinding> bindings;
  for(const auto& [slot,resource]:reflection.resources){
   require(!slot.first,"Compute 需要 set 0 中的描述符");
   appendDescriptors({slot.second,VK_SHADER_STAGE_COMPUTE_BIT,resource},bindings,out.extra);
  }
  if(!bindings.empty()){
   require(!api.descriptorGuard,api.descriptorGuard?api.descriptorGuard:"");
   require(api.createSetLayout&&api.destroySetLayout,"缺少 Vulkan 描述符布局入口");
   validateDescriptorLimits(PipelineLayout{},bindings,props.limits);
   const VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,
                                              uint32_t(bindings.size()),bindings.data()};
   require(api.createSetLayout(device,&info,nullptr,&out.setLayout)==VK_SUCCESS,"无法创建 Compute 描述符布局");
  }
  const VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,out.setLayout?1u:0u,
                                           out.setLayout?&out.setLayout:nullptr,0,nullptr};
  require(api.createLayout(device,&layout,nullptr,&out.layout)==VK_SUCCESS,"无法创建 Compute 管线布局");
  const VkShaderModuleCreateInfo code{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,nullptr,0,stage.code.size()*4,stage.code.data()};
  require(api.createModule(device,&code,nullptr,&module)==VK_SUCCESS,"Vulkan 拒绝 Compute ShaderModule");
  const VkPipelineShaderStageCreateInfo entry{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,
                                              VK_SHADER_STAGE_COMPUTE_BIT,module,"main",nullptr};
  const VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,nullptr,0,entry,out.layout,{},-1};
  require(api.createCompute(device,{},1,&info,nullptr,&out.handle)==VK_SUCCESS&&out.handle,"Vulkan 拒绝创建 Compute 管线");
 }catch(const std::exception& ex){
  release(device,api,out);out=Variant{{},ex.what()};
 }
 if(module){api.destroyModule(device,module,nullptr);}
 return out;
}
struct ColorOutput {
 enum Kind { Unknown,Float,Unsigned,Signed } kind=Unknown;
 unsigned components=0;
};
inline ColorOutput attachmentColor(VkFormat format){
 struct Family {VkFormat first,last;unsigned components,unsignedOffset;};
 // Core format families with equal channel widths have adjacent UINT / SINT entries.
 constexpr Family families[]={
  {VK_FORMAT_R8_UNORM,VK_FORMAT_R8_SRGB,1,4},{VK_FORMAT_R8G8_UNORM,VK_FORMAT_R8G8_SRGB,2,4},
  {VK_FORMAT_R8G8B8_UNORM,VK_FORMAT_R8G8B8_SRGB,3,4},{VK_FORMAT_B8G8R8_UNORM,VK_FORMAT_B8G8R8_SRGB,3,4},
  {VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_SRGB,4,4},{VK_FORMAT_B8G8R8A8_UNORM,VK_FORMAT_B8G8R8A8_SRGB,4,4},
  {VK_FORMAT_A8B8G8R8_UNORM_PACK32,VK_FORMAT_A8B8G8R8_SRGB_PACK32,4,4},
  {VK_FORMAT_A2R10G10B10_UNORM_PACK32,VK_FORMAT_A2R10G10B10_SINT_PACK32,4,4},
  {VK_FORMAT_A2B10G10R10_UNORM_PACK32,VK_FORMAT_A2B10G10R10_SINT_PACK32,4,4},
  {VK_FORMAT_R16_UNORM,VK_FORMAT_R16_SFLOAT,1,4},{VK_FORMAT_R16G16_UNORM,VK_FORMAT_R16G16_SFLOAT,2,4},
  {VK_FORMAT_R16G16B16_UNORM,VK_FORMAT_R16G16B16_SFLOAT,3,4},{VK_FORMAT_R16G16B16A16_UNORM,VK_FORMAT_R16G16B16A16_SFLOAT,4,4},
  {VK_FORMAT_R32_UINT,VK_FORMAT_R32_SFLOAT,1,0},{VK_FORMAT_R32G32_UINT,VK_FORMAT_R32G32_SFLOAT,2,0},
  {VK_FORMAT_R32G32B32_UINT,VK_FORMAT_R32G32B32_SFLOAT,3,0},{VK_FORMAT_R32G32B32A32_UINT,VK_FORMAT_R32G32B32A32_SFLOAT,4,0}
 };
 for(const auto& family:families){
  if(format<family.first||format>family.last)continue;
  const auto offset=unsigned(format-family.first);
  const auto kind=offset==family.unsignedOffset?ColorOutput::Unsigned:
                  offset==family.unsignedOffset+1?ColorOutput::Signed:ColorOutput::Float;
  return {kind,family.components};
 }
 if(format==VK_FORMAT_B10G11R11_UFLOAT_PACK32||format==VK_FORMAT_E5B9G9R9_UFLOAT_PACK32)return {ColorOutput::Float,3};
 return {};
}
inline void validateIndependentColor(const RenderTargetLayout& target,const Interface& fragment,
                                     const std::vector<VkPipelineColorBlendAttachmentState>& blends,bool coverage,
                                     const Attachments* inherited=nullptr){
 std::array<unsigned,8> written{};
 for(const auto& [slot,type]:fragment.output){
  if(slot.first>=target.formats.color.size()||target.formats.color[slot.first]==VK_FORMAT_UNDEFINED)continue;
  const auto shader=attachmentColor(type);
  const auto attachment=attachmentColor(target.formats.color[slot.first]);
  require(shader.kind!=ColorOutput::Unknown&&shader.kind==attachment.kind&&slot.second<4&&slot.second+shader.components<=4,
          "CustomShader 片元数值类型与离屏颜色附件不兼容");
  const auto mask=((1u<<shader.components)-1)<<slot.second;
  require(!(written[slot.first]&mask),"CustomShader 片元输出分量重叠");
  written[slot.first]|=mask;
 }
 const auto srcAlpha=[](VkBlendFactor factor){
  return factor==VK_BLEND_FACTOR_SRC_ALPHA||factor==VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA||
         factor==VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
 };
 for(size_t i=0;i<target.formats.color.size();++i){
  if(target.formats.color[i]==VK_FORMAT_UNDEFINED)continue;
  // A native fragment shader can leave an MRT location entirely undeclared, in which case
  // Vulkan preserves that attachment. This is different from omitting components of a declared output.
  if(!written[i]&&inherited&&i<inherited->color.size()&&inherited->color[i]==target.formats.color[i])continue;
  const auto shape=attachmentColor(target.formats.color[i]);
  require(shape.kind!=ColorOutput::Unknown,"离屏颜色附件的数值类型未验证");
  const auto& blend=blends.at(i);
  auto mask=unsigned(blend.colorWriteMask)&((1u<<shape.components)-1);
  if(blend.blendEnable&&(srcAlpha(blend.srcColorBlendFactor)||srcAlpha(blend.dstColorBlendFactor))){
   mask|=VK_COLOR_COMPONENT_A_BIT;
  }
  require((mask&written[i])==mask,"CustomShader 未为离屏颜色附件写入所需分量");
 }
 if(coverage){
  const auto alpha=std::find_if(fragment.output.begin(),fragment.output.end(),[](const auto& output){
   const auto& [slot,type]=output;
   const auto shape=attachmentColor(type);
   return slot.first==0&&slot.second+shape.components==4&&shape.kind==ColorOutput::Float;
  });
  require(alpha!=fragment.output.end(),"离屏 alpha-to-coverage 需要位置 0 的 Alpha 输出");
 }
}
// The game can finish its VS with gl_Position.y = -gl_Position.y for Vulkan.
// An HLSL point GS reads the pre-conversion clip position as data and performs
// its own Y conversion on emission. Bypass only a proven final in-place flip
// in the private probe pipeline, leaving native draws and other outputs intact.
inline std::vector<uint32_t> pointProbeVertex(const std::vector<uint32_t>& code,std::string_view entry){
 std::optional<evidence::Flow> parsed;
 try{parsed.emplace(code,entry,SpvExecutionModelVertex);}
 catch(const std::runtime_error&){return {};}
 const auto& vs=*parsed;
 if(vs.exits.size()!=1||vs.end-vs.begin<7)return {};
 const auto& ops=vs.instructions;
 const auto& src=ops[vs.end-6];
 const auto& load=ops[vs.end-5];
 const auto& negate=ops[vs.end-4];
 const auto& dst=ops[vs.end-3];
 const auto& store=ops[vs.end-2];
 if(!ops[vs.end-1].is(SpvOpReturn,1)||!store.is(SpvOpStore,3)||
    !(src.is(SpvOpAccessChain,5)||src.is(SpvOpAccessChain,6))||!dst.is(SpvOpAccessChain,src.length)||
    !std::equal(src.words+3,src.words+src.length,dst.words+3)||
    !load.is(SpvOpLoad,4)||load[3]!=src[2]||!negate.is(SpvOpFNegate,4)||negate[3]!=load[2]||
    store[1]!=dst[2]||store[2]!=negate[2])return {};
 try{
  const auto& base=vs.def(src[3]);
  if(!base.is(SpvOpVariable,4)||base[3]!=SpvStorageClassOutput||vs.literal(src[src.length-1])!=1)return {};
  if(src.length==5){
   if(vs.decoration(src[3],SpvDecorationBuiltIn)!=SpvBuiltInPosition)return {};
  }else{
   const auto& ptr=vs.def(base[1]);
   const auto member=vs.members.find({ptr[3],vs.literal(src[4]),SpvDecorationBuiltIn});
   if(member==vs.members.end()||member->second!=SpvBuiltInPosition)return {};
  }
 }catch(const std::runtime_error&){return {};}
 return vs.rewrite({},{},{},{},{{{vs.end-2,2},load[2]}});
}
// Point-input probes observe the native VS clip position. Their HLSL
// register space is stage-local, even if the native VS already owns set 0.
inline Stage pointGeometry(const Stage& src,unsigned set,const VkPhysicalDeviceLimits& limits){
 require(set<8,"GS 缺少独立描述符集合");
 Stage result;result.code=src.code;result.positiveViewport=src.positiveViewport;
 bool points=false,strip=false;
 unsigned vertices=0;
 for(size_t i=5;i<result.code.size();){
  auto* op=result.code.data()+i;
  const unsigned n=op[0]>>16,kind=op[0]&65535;
  require(n&&n<=result.code.size()-i,"GS 指令长度无效");
  if(kind==SpvOpExecutionMode&&n>=3){
   switch(op[2]){
    case SpvExecutionModeInputPoints:points=true;break;
    case SpvExecutionModeOutputTriangleStrip:strip=true;break;
    case SpvExecutionModeInvocations:require(n==4&&op[3]==1,"GS 暂不支持多次调用");break;
    case SpvExecutionModeOutputVertices:require(n==4,"GS 未声明输出容量");vertices=op[3];break;
    default:throw std::runtime_error("GS 暂只支持点输入和三角带输出");
   }
  }
  if(kind==SpvOpDecorate&&n==4&&op[2]==SpvDecorationDescriptorSet){
   require(!op[3]||op[3]==set,"GS 描述符集合不兼容");op[3]=set;
  }
  i+=n;
 }
 require(points&&strip&&vertices&&vertices<=limits.maxGeometryOutputVertices,"GS 拓扑或输出顶点数不兼容");
 result.bindings=reflect(result.code,"main",VK_SHADER_STAGE_GEOMETRY_BIT);
 require(result.bindings.input.empty()&&result.bindings.constants.empty(),"GS 需要额外的顶点输入或推送常量");
 const size_t components=4*(1+result.bindings.output.size());
 require(components<=limits.maxGeometryOutputComponents&&components*vertices<=limits.maxGeometryTotalOutputComponents,
         "GS 输出超过设备分量限制");
 for(const auto& [slot,res]:result.bindings.resources){
  require(slot.first==set&&((res.type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER)||iniParamsBinding(slot.second,res)),
          "GS 暂只支持只读 Buffer 与 IniParams");
 }
 return result;
}
// A point probe keeps the native VS and emits positions from its custom GS.
// Use the same condition when starting viewport capture and building the variant.
inline bool needsPositiveViewport(const Stage* vertex,const Stage* geometry){
 return (vertex&&vertex->positiveViewport)||(geometry&&geometry->positiveViewport);
}
inline Variant create(VkDevice device,VkPhysicalDevice physical,bool independentBlend,const Graphics& game,
                      const std::vector<ShaderPtr>& stack,const BuildApi& api,const RenderTarget* target=nullptr,
                      bool standalone=false){
 try{
  require(api.createModule&&api.destroyModule&&api.createPipeline&&api.destroyPipeline,"缺少 Vulkan 管线入口");
  const Stage* geometry=nullptr;
  Stage remappedGeometry;
  const Stage* vertex=nullptr;
  const Stage* fragment=nullptr;
  const offset::Spec* move=nullptr;
  unsigned regexEffect=0;
  bool guardedCoverage=false;
  auto raster=game.raster;
  auto assembly=game.assembly;
  auto depth=game.depth;
  auto blends=game.blends;
  auto blend=game.blend;
  auto samples=game.samples;
  auto sampleMask=game.sampleMask;
  constexpr VkPipelineColorBlendAttachmentState defaultBlend{
   VK_FALSE,VK_BLEND_FACTOR_ONE,VK_BLEND_FACTOR_ZERO,VK_BLEND_OP_ADD,
   VK_BLEND_FACTOR_ONE,VK_BLEND_FACTOR_ZERO,VK_BLEND_OP_ADD,15
  };
  const auto& formats=target?target->layout.formats:game.attachments;
  const bool hasDepth=formats.depth!=VK_FORMAT_UNDEFINED,hasStencil=formats.stencil!=VK_FORMAT_UNDEFINED;
  const bool depthState=target?(hasDepth||hasStencil):game.depthPresent;
  bool blendOverride=false;
  bool depthOverride=false,explicitDepthOff=false;
  const auto dynamic=[&](std::initializer_list<VkDynamicState> states){
   for(const auto state:states)if(std::find(game.dynamicStates.begin(),game.dynamicStates.end(),state)!=game.dynamicStates.end())return true;
   return false;
  };
  const auto extendedDynamic=[&]{
   return std::any_of(game.dynamicStates.begin(),game.dynamicStates.end(),[](auto state){
    return state!=VK_DYNAMIC_STATE_VIEWPORT&&state!=VK_DYNAMIC_STATE_SCISSOR&&
           state!=VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT&&state!=VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT&&
           state!=VK_DYNAMIC_STATE_LINE_WIDTH&&state!=VK_DYNAMIC_STATE_DEPTH_BIAS&&
           state!=VK_DYNAMIC_STATE_DEPTH_BOUNDS&&state!=VK_DYNAMIC_STATE_BLEND_CONSTANTS&&
           state!=VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK&&state!=VK_DYNAMIC_STATE_STENCIL_WRITE_MASK&&
           state!=VK_DYNAMIC_STATE_STENCIL_REFERENCE&&state!=VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR;
   });
  };
  if(target){
   require(target->pass&&physical&&api.properties&&api.format&&!game.dynamicRendering&&!extendedDynamic(),
           "独立离屏管线无法验证设备能力或继承的动态状态");
   VkPhysicalDeviceProperties properties{};api.properties(physical,&properties);
   const auto& limit=properties.limits;
   require(formats.color.size()<=8&&formats.color.size()<=limit.maxColorAttachments&&
           formats.color.size()<=limit.maxFragmentOutputAttachments,"离屏颜色槽超过设备限制");
   const auto count=target->layout.samples;
   if(dynamic({VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR})){
    // Independent passes inherit the command's dynamic rate. Both passes must lack a rate attachment,
    // and the inherited rate must still be valid at the original rasterization sample count.
    require(!standalone&&game.attachments.legacyWithoutRateAttachment&&samples.rasterizationSamples==count,
            "离屏管线无法继承原版片段着色率");
   }
   require(count&&(!hasDepth||(limit.framebufferDepthSampleCounts&count))&&
           (!hasStencil||(limit.framebufferStencilSampleCounts&count)),"离屏深度或模板采样数不受支持");
   for(auto format:{formats.depth,formats.stencil}){
    if(format==VK_FORMAT_UNDEFINED)continue;
    VkFormatProperties support{};api.format(physical,format,&support);
    require(support.optimalTilingFeatures&VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT,"离屏格式不支持深度模板附件");
   }
   require(samples.rasterizationSamples==count||sampleMask.empty(),"原管线的采样遮罩不适用于离屏采样数");
   samples.rasterizationSamples=count;
   blends.resize(formats.color.size(),defaultBlend);
   depth.sType=VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
  }
  for(const auto& shader:stack){
   require(shader&&shader->reason.empty(),"CustomShader 资源不可用");
   if(shader->vertex){vertex=shader->vertex.get();}
   if(shader->fragment){fragment=shader->fragment.get();}
   if(shader->disabledStages&VK_SHADER_STAGE_GEOMETRY_BIT)geometry=nullptr;
   if(shader->geometry)geometry=shader->geometry.get();
   mergeRegex(regexEffect,guardedCoverage,*shader);
   if(shader->offsetPatch){
    require(!move,"不可叠加重复的 Offset 顶点修改");
    move=shader->offsetPatch.get();
   }
   const auto& s=shader->state;
   if(s.topology){
    require(!dynamic({VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE})&&
            (!assembly.primitiveRestartEnable||*s.topology==assembly.topology),"拓扑覆盖与原管线的动态拓扑或重启索引不兼容");
    const auto triangle=[](auto type){return type==VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST||type==VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;};
    require((geometry&&*s.topology==VK_PRIMITIVE_TOPOLOGY_POINT_LIST)||*s.topology==assembly.topology||(triangle(*s.topology)&&triangle(assembly.topology)),
            "CustomShader 无法切换图元类别");
    assembly.topology=*s.topology;
   }
   if(s.rasterTouched){
    require(!extendedDynamic(),"光栅覆盖与游戏扩展动态状态不兼容");
    if(!s.rasterMerge){
     require(!dynamic({VK_DYNAMIC_STATE_DEPTH_BIAS}),"替换光栅状态需要已知固定深度偏移");
     raster.polygonMode=VK_POLYGON_MODE_FILL;raster.cullMode=VK_CULL_MODE_BACK_BIT;
     raster.frontFace=VK_FRONT_FACE_CLOCKWISE;raster.depthClampEnable=VK_FALSE;raster.depthBiasEnable=VK_FALSE;
    }
    if(s.front){raster.frontFace=*s.front;}
    if(s.cull){raster.cullMode=*s.cull;}
   }
   if(s.depthTouched){
    depthOverride=true;
    require((target||game.depthPresent)&&!extendedDynamic(),"深度或模板覆盖与游戏管线不兼容");
    // A target without a stencil attachment cannot consume inherited dynamic stencil values.
    // Keep the dynamic declarations intact. The merged state below still rejects stencil tests.
    if(!target||hasStencil){
     if(!s.depthMerge||s.stencilRead)
      require(!dynamic({VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK}),"模板读取掩码覆盖与动态状态冲突");
     if(!s.depthMerge||s.stencilWrite)
      require(!dynamic({VK_DYNAMIC_STATE_STENCIL_WRITE_MASK}),"模板写入掩码覆盖与动态状态冲突");
     if(!s.depthMerge||s.stencilRef)
      require(!dynamic({VK_DYNAMIC_STATE_STENCIL_REFERENCE}),"模板参考值覆盖与动态状态冲突");
    }
    if(!s.depthMerge){
     explicitDepthOff=false;
     depth.depthTestEnable=VK_TRUE;depth.depthWriteEnable=VK_TRUE;depth.depthCompareOp=VK_COMPARE_OP_LESS;
     depth.stencilTestEnable=VK_FALSE;depth.depthBoundsTestEnable=VK_FALSE;
     depth.front=depth.back={VK_STENCIL_OP_KEEP,VK_STENCIL_OP_KEEP,VK_STENCIL_OP_KEEP,VK_COMPARE_OP_ALWAYS,255,255,0};
    }
    if(s.depthEnable){depth.depthTestEnable=*s.depthEnable;explicitDepthOff=!*s.depthEnable;}
    if(s.depthWrite){depth.depthWriteEnable=*s.depthWrite;}
    if(s.depthCompare){depth.depthCompareOp=*s.depthCompare;}
    if(s.stencilEnable){depth.stencilTestEnable=*s.stencilEnable;}
    auto setFace=[&](VkStencilOpState& dst,const std::optional<VkStencilOpState>& cfg){
     if(cfg){dst.failOp=cfg->failOp;dst.passOp=cfg->passOp;dst.depthFailOp=cfg->depthFailOp;dst.compareOp=cfg->compareOp;}
     if(s.stencilRead){dst.compareMask=*s.stencilRead;}
     if(s.stencilWrite){dst.writeMask=*s.stencilWrite;}
     if(s.stencilRef){dst.reference=*s.stencilRef;}
    };
    setFace(depth.front,s.stencilFront);setFace(depth.back,s.stencilBack);
   }
   if(s.blendTouched){
    require(!extendedDynamic(),"Blend 覆盖与游戏扩展动态状态不兼容");
    blendOverride=true;
    if(!s.blendMerge){
     require(!dynamic({VK_DYNAMIC_STATE_BLEND_CONSTANTS}),"替换 Blend 状态需要固定混合常量");
     std::fill(blends.begin(),blends.end(),defaultBlend);
     blend.logicOpEnable=VK_FALSE;
     std::fill_n(blend.blendConstants,4,0.0f);
     samples.alphaToCoverageEnable=VK_FALSE;
     sampleMask.clear();
    }
    if(s.coverage){samples.alphaToCoverageEnable=*s.coverage;}
    if(s.sampleMask){
     require(samples.rasterizationSamples<=VK_SAMPLE_COUNT_32_BIT,"D3D11 sample_mask 无法覆盖超过 32 个采样");
     sampleMask.assign(1,*s.sampleMask);
    }
    for(size_t i=0;i<s.blendFactors.size();i++){
     if(!s.blendFactors[i])continue;
     require(!dynamic({VK_DYNAMIC_STATE_BLEND_CONSTANTS}),"游戏动态混合常量无法安全覆盖");
     blend.blendConstants[i]=*s.blendFactors[i];
    }
    for(size_t i=0;i<blends.size();i++){
     auto& dst=blends[i];const auto& src=s.blend[i];
     if(!src.active())continue;
     if(src.disable){dst.blendEnable=VK_FALSE;}
     else if(src.color||src.alpha){
      if(!dst.blendEnable){
       const auto mask=dst.colorWriteMask;
       dst=defaultBlend;dst.colorWriteMask=mask;
      }
      dst.blendEnable=VK_TRUE;
     }
     if(src.color){dst.colorBlendOp=src.color->op;dst.srcColorBlendFactor=src.color->src;dst.dstColorBlendFactor=src.color->dst;}
     if(src.alpha){dst.alphaBlendOp=src.alpha->op;dst.srcAlphaBlendFactor=src.alpha->src;dst.dstAlphaBlendFactor=src.alpha->dst;}
     if(src.mask){dst.colorWriteMask=*src.mask;}
    }
   }
  }
  if(standalone){require(vertex&&fragment&&!regexEffect,"Present 需要完整的自定义 VS 和 PS");}
  if(regexEffect==regex::OutlineLayerDiscard){
   for(auto& entry:blends){entry=defaultBlend;entry.colorWriteMask=0;}
  }
  if(target&&!independentBlend){
   for(auto& entry:blends){
    if(entry.blendEnable)continue;
    const auto mask=entry.colorWriteMask;
    entry=defaultBlend;entry.colorWriteMask=mask;
   }
   // Unused color slots consume no blend state, but Vulkan still compares the entries without independentBlend.
   const auto first=std::find_if(formats.color.begin(),formats.color.end(),[](auto format){return format!=VK_FORMAT_UNDEFINED;});
   if(first!=formats.color.end()){
    const auto state=blends.at(size_t(first-formats.color.begin()));
    for(size_t i=0;i<blends.size();++i){if(formats.color[i]==VK_FORMAT_UNDEFINED){blends[i]=state;}}
   }
  }
  if(blendOverride||target){
   if(!independentBlend&&!blends.empty()){
    const auto& first=blends.front();
    require(std::all_of(blends.begin(),blends.end(),[&](const auto& other){
     return std::tie(first.blendEnable,first.srcColorBlendFactor,first.dstColorBlendFactor,first.colorBlendOp,
                     first.srcAlphaBlendFactor,first.dstAlphaBlendFactor,first.alphaBlendOp,first.colorWriteMask)==
            std::tie(other.blendEnable,other.srcColorBlendFactor,other.dstColorBlendFactor,other.colorBlendOp,
                     other.srcAlphaBlendFactor,other.dstAlphaBlendFactor,other.alphaBlendOp,other.colorWriteMask);
    }),"设备未启用 independentBlend");
   }
   for(unsigned i=0;i<blends.size();i++){
    if(target&&formats.color[i]==VK_FORMAT_UNDEFINED)continue;
    if(!target&&(!blends[i].blendEnable||game.blends[i].blendEnable))continue;
    require(physical&&api.format&&i<formats.color.size(),"无法验证附件是否支持 Blend");
    VkFormatProperties properties{};
    api.format(physical,formats.color[i],&properties);
    if(target)require(properties.optimalTilingFeatures&VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT,"离屏格式不支持颜色附件");
    if(blends[i].blendEnable)require(properties.optimalTilingFeatures&VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT,"附件格式不支持 Blend");
   }
  }
  if(target){
   const auto readOnly=target->layout.readOnlyAspects;
   // Evaluate the write mask after merging the full shader stack. A disabled test never writes depth.
   if(explicitDepthOff){depth.depthWriteEnable=VK_FALSE;}
   require(!(readOnly&VK_IMAGE_ASPECT_DEPTH_BIT)||!depth.depthWriteEnable,
           "离屏管线将写入只读深度附件");
   if((readOnly&VK_IMAGE_ASPECT_STENCIL_BIT)&&depth.stencilTestEnable){
    const auto preservesStencil=[&](const VkStencilOpState& face){
     return (!face.writeMask&&!dynamic({VK_DYNAMIC_STATE_STENCIL_WRITE_MASK}))||
            (face.failOp==VK_STENCIL_OP_KEEP&&face.passOp==VK_STENCIL_OP_KEEP&&face.depthFailOp==VK_STENCIL_OP_KEEP);
    };
    require(preservesStencil(depth.front)&&preservesStencil(depth.back),"离屏管线将写入只读模板附件");
   }
   if(!hasDepth){
    require(!depthOverride||(!depth.depthTestEnable&&!depth.depthWriteEnable&&!depth.depthBoundsTestEnable),"离屏深度操作缺少深度附件");
    depth.depthTestEnable=depth.depthWriteEnable=depth.depthBoundsTestEnable=VK_FALSE;
   }
   if(!hasStencil){
    require(!depthOverride||!depth.stencilTestEnable,"离屏模板操作缺少模板附件");
    depth.stencilTestEnable=VK_FALSE;
   }
  }else if(depthOverride){
   require(game.depth.depthTestEnable||!depth.depthTestEnable||game.attachments.depth!=VK_FORMAT_UNDEFINED,"深度附件无法确认");
   require(game.depth.stencilTestEnable||!depth.stencilTestEnable||game.attachments.stencil!=VK_FORMAT_UNDEFINED,"模板附件无法确认");
  }
  std::map<unsigned,ExtraBinding> extra;
  const unsigned appendSet=game.layout?unsigned(game.layout->sets.size()):UINT32_MAX;
  const bool customFragment=fragment!=nullptr;
  Stage patched,translated;
  if(move){
   require(!standalone&&!vertex&&game.stages[0].module&&appendSet<8,"Offset 缺少已验证的原生 VS 或附加资源槽");
   const auto& vs=game.stages[0];
   require(vs.module->capturedHash&&move->module.matches(vs.module->code,vs.entry,*vs.module->capturedHash)&&
           vs.entries.empty()&&vs.specialization.empty(),"Offset 原始顶点管线或特化常量不一致");
   translated.code=offset::Patch(vs.module->code,vs.entry).build(*move,appendSet);
   translated.bindings=reflect(translated.code,vs.entry,VK_SHADER_STAGE_VERTEX_BIT);
   vertex=&translated;
  }
  unsigned regexChannels=0;
  if(regexEffect){
   const bool layer=regex::layerEffect(regexEffect);
   require(!layer||target,"TexFx 透明层缺少离屏附件");
   if(target){if(const auto* why=regexTargetError(game,target->layout,layer)){throw std::runtime_error(why);}}
   const auto& color=game.attachments.color;
   const bool hdr=regex::materialEffect(regexEffect)&&regexHdr(color);
   for(auto* stage:{vertex,fragment})if(stage&&stage!=&translated){
    for(const auto& resource:stage->bindings.resources)
     require(resource.first.first<appendSet,"自定义阶段的独立资源与 ShaderRegex 需要联合描述符布局");
   }
   require(appendSet<8&&(regexGbuffer(color)||hdr),
           "ShaderRegex 附件或片元阶段不兼容");
   std::pair<float,float> coverageRange{0.f,1.f};
   if(layer&&regexEffect!=regex::OutlineLayerDiscard){
    const auto& coverage=blends.back();
    require(!blend.logicOpEnable&&!coverage.blendEnable&&coverage.colorWriteMask==15&&!samples.alphaToCoverageEnable&&
            depth.depthTestEnable&&depth.depthWriteEnable&&
            (depth.depthCompareOp==VK_COMPARE_OP_GREATER||depth.depthCompareOp==VK_COMPARE_OP_GREATER_OR_EQUAL),
            "TexFx 透明层需要直写覆盖率及可验证的反向深度写入");
    if(guardedCoverage){
     const auto format=target->layout.formats.color.back();
     coverageRange=format==VK_FORMAT_R8G8B8A8_UNORM?std::pair<float,float>{1.f/255.f,254.f/255.f}:
                                                     std::pair<float,float>{0x1p-14f,1.f-0x1p-11f};
    }
   }
   const auto& source=game.stages[1];
   const auto& code=fragment?fragment->code:source.module->code;
   const std::string entry=fragment?"main":source.entry;
   patched.code=regex::Patch(code,entry).build(regexEffect,appendSet,&regexChannels,hdr,
                                                                  layer?unsigned(color.size()):UINT32_MAX,guardedCoverage,coverageRange);
   require(!patched.code.empty(),"ShaderRegex 未找到可安全修改的材质或描边数据流");
   patched.bindings=reflect(patched.code,entry,VK_SHADER_STAGE_FRAGMENT_BIT);
   fragment=&patched;
  }
  if(geometry){
   require(api.features.geometryShader&&api.properties&&physical,"游戏 Vulkan 设备未启用 Geometry Shader");
   require(!standalone&&!vertex&&fragment&&!regexEffect&&assembly.topology==VK_PRIMITIVE_TOPOLOGY_POINT_LIST&&
           !dynamic({VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY})&&!assembly.primitiveRestartEnable,
           "GS 需要原版 VS、固定点列表及匹配的自定义 PS");
   VkPhysicalDeviceProperties props{};api.properties(physical,&props);
   remappedGeometry=pointGeometry(*geometry,appendSet,props.limits);
   geometry=&remappedGeometry;
   Interface allowed;allowed.capabilities={SpvCapabilityGeometry,SpvCapabilityShader};
   checkBindings(geometry->bindings,allowed,VK_SHADER_STAGE_GEOMETRY_BIT,appendSet,extra,api.features);
  }
  if(vertex||fragment||geometry||target){
   Interface standaloneInterface;
   if(standalone){standaloneInterface.capabilities.insert(SpvCapabilityShader);}
   const auto& oldVS=standalone?standaloneInterface:game.stages[0].bindings();
   const auto& oldPS=standalone?standaloneInterface:game.stages[1].bindings();
   if(vertex){
    require(subset(vertex->bindings.input,oldVS.input),"VS 输入与原始顶点布局不兼容");
    checkBindings(vertex->bindings,oldVS,VK_SHADER_STAGE_VERTEX_BIT,appendSet,extra,api.features);
   }
   if(fragment){
    if(!target)require(fragment->bindings.output==oldPS.output,"PS 输出与原始颜色附件不兼容");
    checkBindings(fragment->bindings,oldPS,VK_SHADER_STAGE_FRAGMENT_BIT,appendSet,extra,api.features);
   }
   const auto& vs=vertex?vertex->bindings:oldVS;
   const auto& ps=fragment?fragment->bindings:oldPS;
   require(subset(ps.input,geometry?geometry->bindings.output:vs.output),"VS / GS / PS 阶段接口不兼容");
   if(target)validateIndependentColor(target->layout,ps,blends,samples.alphaToCoverageEnable,fragment?nullptr:&game.attachments);
  }
  struct LayoutOwner {
   VkDevice device;
   const BuildApi& api;
   Variant setup{};
   ~LayoutOwner(){release(device,api,setup);}
  } added{device,api};
  if(standalone||!extra.empty()){
   if(api.descriptorGuard&&!extra.empty())throw std::runtime_error(api.descriptorGuard);
   require(game.layout&&physical&&api.properties&&api.createLayout&&api.destroyLayout&&
           (extra.empty()||(api.createSetLayout&&api.destroySetLayout)),
           "缺少可重建的原始 PipelineLayout");
   VkPhysicalDeviceProperties properties{};api.properties(physical,&properties);
   require(extra.empty()||(appendSet<8&&appendSet<properties.limits.maxBoundDescriptorSets&&extra.size()<=maxExtraDescriptors),
           "新增描述符数量超过支持范围");
   std::vector<VkDescriptorSetLayoutBinding> bindings;
   std::vector<VkDescriptorSetLayout> layouts;
   for(const auto& set:game.layout->sets){
    require(set->alive.load(std::memory_order_acquire),"原始 DescriptorSetLayout 已释放");
    layouts.push_back(set->handle);
   }
   for(const auto& [binding,desc]:extra){
    appendDescriptors(desc,bindings,added.setup.extra);
   }
   if(!bindings.empty()){
    validateDescriptorLimits(*game.layout,bindings,properties.limits);
    const VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,
                                                  uint32_t(bindings.size()),bindings.data()};
    require(api.createSetLayout(device,&setInfo,nullptr,&added.setup.setLayout)==VK_SUCCESS,"无法创建自定义 DescriptorSetLayout");
    layouts.push_back(added.setup.setLayout);
   }
   const VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,uint32_t(layouts.size()),layouts.data(),
                                                 uint32_t(game.layout->push.size()),game.layout->push.data()};
   require(api.createLayout(device,&layoutInfo,nullptr,&added.setup.layout)==VK_SUCCESS,"无法创建自定义 PipelineLayout");
   added.setup.set=appendSet;
  }
  // No shader modules, source buffers or Vulkan descriptions are borrowed from the game's create call.
  struct Modules {
   VkDevice device;
   const BuildApi& api;
   std::array<VkShaderModule,3> handles{};
   ~Modules(){for(auto handle:handles){if(handle){api.destroyModule(device,handle,nullptr);}}}
  } modules{device,api};
  std::array<VkPipelineShaderStageCreateInfo,3> stages{};
  std::array<VkSpecializationInfo,2> specialization{};
  for(unsigned i=0;i<2;i++){
   const auto& original=game.stages[i];
   const auto* replacement=i?fragment:vertex;
   const auto& source=(replacement?replacement:original.module.get())->code;
   std::vector<uint32_t> probe;
   if(!i&&geometry&&geometry->positiveViewport)probe=pointProbeVertex(source,original.entry);
   const auto& code=probe.empty()?source:probe;
   if(code.empty())throw std::runtime_error("缺少原版 SPIR-V");
   VkShaderModuleCreateInfo info{};
   info.sType=VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;info.codeSize=code.size()*4;info.pCode=code.data();
   require(api.createModule(device,&info,nullptr,&modules.handles[i])==VK_SUCCESS,"Vulkan 拒绝 ShaderModule");
   const bool inherited=!replacement||replacement==&translated||(replacement==&patched&&!customFragment);
   stages[i]=original.state;stages[i].module=modules.handles[i];stages[i].pName=inherited?original.entry.c_str():"main";
   if(inherited&&!original.entries.empty()){
    specialization[i]={uint32_t(original.entries.size()),original.entries.data(),original.specialization.size(),original.specialization.data()};
    stages[i].pSpecializationInfo=&specialization[i];
   }
  }
  if(geometry){
   VkShaderModuleCreateInfo info{};
   info.sType=VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;info.codeSize=geometry->code.size()*4;info.pCode=geometry->code.data();
   require(api.createModule(device,&info,nullptr,&modules.handles[2])==VK_SUCCESS,"Vulkan 拒绝几何着色器");
   stages[2].sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
   stages[2].stage=VK_SHADER_STAGE_GEOMETRY_BIT;stages[2].module=modules.handles[2];stages[2].pName="main";
  }
  auto state=game.state;
  if(added.setup.layout){state.layout=added.setup.layout;}
  if(target){state.renderPass=target->pass;state.subpass=0;}
  auto rendering=game.rendering;
  if(game.dynamicRendering){
   rendering.pColorAttachmentFormats=game.attachments.color.empty()?nullptr:game.attachments.color.data();
   state.pNext=&rendering;
  }
  auto input=game.vertex;input.pVertexBindingDescriptions=game.bindings.data();input.pVertexAttributeDescriptions=game.attributes.data();
  if(vertex&&vertex->bindings.input.empty()){
   input.vertexBindingDescriptionCount=0;input.pVertexBindingDescriptions=nullptr;
   input.vertexAttributeDescriptionCount=0;input.pVertexAttributeDescriptions=nullptr;
  }
  auto viewport=game.viewport;viewport.pViewports=game.viewports.empty()?nullptr:game.viewports.data();
  std::vector<VkViewport> corrected;
  if(needsPositiveViewport(vertex,geometry)){
   if(dynamic({VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT})){added.setup.viewportWithCount=true;}
   else if(dynamic({VK_DYNAMIC_STATE_VIEWPORT})){
    require(viewport.viewportCount&&viewport.viewportCount<=32,"动态视口数量超出支持范围");
    added.setup.positiveViewports=viewport.viewportCount;
   }else{
    require(game.viewports.size()==viewport.viewportCount&&viewport.viewportCount,"缺少原版静态视口");
    corrected=game.viewports;
    for(auto& value:corrected){if(value.height<0){value.y+=value.height;value.height=-value.height;}}
    viewport.pViewports=corrected.data();
   }
  }
  viewport.pScissors=game.scissors.empty()?nullptr:game.scissors.data();
  auto dyn=game.dynamic;dyn.pDynamicStates=game.dynamicStates.data();
  samples.pSampleMask=sampleMask.empty()?nullptr:sampleMask.data();
  blend.attachmentCount=uint32_t(blends.size());
  blend.pAttachments=blends.empty()?nullptr:blends.data();
  state.stageCount=geometry?3:2;state.pStages=stages.data();state.pVertexInputState=&input;state.pInputAssemblyState=&assembly;
  state.pViewportState=&viewport;state.pRasterizationState=&raster;state.pMultisampleState=&samples;
  state.pDepthStencilState=depthState?&depth:nullptr;state.pColorBlendState=&blend;
  state.pDynamicState=game.dynamicStates.empty()?nullptr:&dyn;
  VkPipeline result{};
  const auto status=api.createPipeline(device,{},1,&state,nullptr,&result);
  if(status==VK_SUCCESS&&result){
   auto ready=std::exchange(added.setup,Variant{});
   ready.handle=result;
   ready.regexChannels=regexChannels;
   return ready;
  }
  if(result){api.destroyPipeline(device,result,nullptr);}
  return {{}, "Vulkan 创建兼容管线失败 "+std::to_string(status)};
 }catch(const std::exception& ex){return {{},ex.what()};}
}
inline Variant createPresentGraphics(VkDevice device,VkPhysicalDevice physical,const std::vector<ShaderPtr>& stack,
                                     const BuildApi& api,const RenderTarget& target){
 const auto [width,height]=target.layout.standaloneExtent;
 if(!width||!height||target.layout.formats.color.size()!=1)return {{},"Present 缺少可验证的交换链视口"};
 Graphics graphics;
 graphics.state.sType=VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
 graphics.state.basePipelineIndex=-1;
 graphics.layout=std::make_shared<const PipelineLayout>();
 graphics.attachments=target.layout.formats;
 for(unsigned i=0;i<graphics.stages.size();++i){
  auto& stage=graphics.stages[i].state;
  stage.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stage.stage=i?VK_SHADER_STAGE_FRAGMENT_BIT:VK_SHADER_STAGE_VERTEX_BIT;
 }
 graphics.vertex.sType=VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
 graphics.assembly.sType=VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
 graphics.assembly.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
 graphics.viewport.sType=VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
 graphics.viewport.viewportCount=graphics.viewport.scissorCount=1;
 graphics.viewports={{0,0,float(width),float(height),0,1}};
 graphics.scissors={{{0,0},{width,height}}};
 graphics.raster.sType=VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
 graphics.raster.frontFace=VK_FRONT_FACE_CLOCKWISE;
 graphics.raster.lineWidth=1;
 graphics.samples.sType=VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
 graphics.samples.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
 graphics.blend.sType=VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
 return create(device,physical,false,graphics,stack,api,&target,true);
}
}
