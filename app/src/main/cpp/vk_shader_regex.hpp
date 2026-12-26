#pragma once
#include <spirv_reflect.h>
#ifdef GIBOX_VK_SPIRV_VALIDATION
#include <spirv-tools/libspirv.hpp>
#endif
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace ms::vkshader::regex {

enum Effect : unsigned { Bloom=1, ScalarCutout, Outline, OutlineFlipped, OutlineMask, OutlineMaskFlipped,
                         OutlineCutout, OutlineScalar, OutlineScalarFlipped, OutlineScalarCutout,
                         BackLayer, FrontLayer, BackScalarLayer, FrontScalarLayer, OutlineLayerDiscard, CompositionFallback };
inline bool outlineEffect(unsigned effect){return (effect>=Outline&&effect<=OutlineScalarCutout)||effect==OutlineLayerDiscard;}
inline bool outlineFlipped(unsigned effect){return effect==OutlineFlipped||effect==OutlineMaskFlipped||effect==OutlineScalarFlipped;}
inline bool layerEffect(unsigned effect){return effect>=BackLayer&&effect<=OutlineLayerDiscard;}
inline bool materialEffect(unsigned effect){return effect==Bloom||effect==ScalarCutout||effect==CompositionFallback||
                                                   (layerEffect(effect)&&!outlineEffect(effect));}
inline constexpr unsigned maskBinding=69,outlineBinding=70,paramsBinding=120;
inline constexpr unsigned compositionBinding=121;
inline constexpr unsigned emissiveChannel=1u<<1,bloomChannel=1u<<2,hsvChannel=1u<<3,cutoutChannel=1u<<4;

// Operands for GLSL.std.450. The import ID is read from the module.
constexpr unsigned absOp=4,fractOp=10,sqrtOp=31,minOp=37,maxOp=40,clampOp=43;
struct Instruction {
 const uint32_t* words;
 unsigned length;
 uint32_t operator[](size_t operand)const{return operand<length?words[operand]:0;}
 bool is(SpvOp op,unsigned count)const{return (words[0]&0xffff)==unsigned(op)&&length==count;}
 std::string_view name(size_t at)const{
  if(at>=length)return {};
  const auto* data=reinterpret_cast<const char*>(words+at);
  const auto* last=static_cast<const char*>(std::memchr(data,0,(length-at)*4));
  return last?std::string_view(data,size_t(last-data)):std::string_view{};
 }
};

// Shared reader and edit emitter for a single SPIR-V stage. Specific patches
// must prove their input/output semantics before choosing an instruction site.
struct Module {
 const std::vector<uint32_t>& source;
 std::vector<Instruction> instructions;
 uint32_t main=0,bounds=0;
 size_t types=0,function=0;
 unsigned entries=0;
 using Insertions=std::map<size_t,std::vector<uint32_t>>;
 using Replacements=std::map<std::pair<size_t,unsigned>,uint32_t>;
 Module(const std::vector<uint32_t>& code,std::string_view entry,SpvExecutionModel stage):source(code),bounds(code.size()>3?code[3]:0){
  if(code.size()<5||code[0]!=0x07230203u||code[1]>=0x00010400u||!bounds||bounds>1u<<21)
   throw std::runtime_error("ShaderRegex 需要可验证的 SPIR-V 1.0–1.3 模块");
  for(size_t at=5;at<code.size();){
   const auto count=code[at]>>16;
   if(!count||count>code.size()-at)throw std::runtime_error("ShaderRegex SPIR-V 指令长度无效");
   const Instruction x{code.data()+at,count};
   const auto op=x[0]&0xffff;
   if(op==SpvOpEntryPoint){
    ++entries;
    if(x[1]==unsigned(stage)&&x.name(3)==entry){
     if(main)throw std::runtime_error("ShaderRegex SPIR-V 入口重复");
     main=x[2];
    }
   }
   if(!types&&op>=SpvOpTypeVoid&&op<=SpvOpTypeForwardPointer){types=instructions.size();}
   if(!function&&x.is(SpvOpFunction,5)){function=instructions.size();}
   instructions.push_back(x);at+=count;
  }
  if(!main||main>=bounds||!types||!function){throw std::runtime_error("ShaderRegex 缺少可识别的阶段入口或类型");}
 }
 bool dominates(size_t definition,uint32_t target)const{
  std::map<uint32_t,size_t> blocks;
  uint32_t entry=0,current=0,excluded=0;
  const auto fn=std::find_if(instructions.begin()+function,instructions.end(),[&](const auto& op){
   return op.is(SpvOpFunction,5)&&op[2]==main;
  });
  if(fn==instructions.end())return false;
  for(auto it=std::next(fn);it!=instructions.end()&&!it->is(SpvOpFunctionEnd,1);++it){
   const auto i=size_t(it-instructions.begin());
   if(it->is(SpvOpLabel,2)){
    current=(*it)[1];
    if(!entry){entry=current;}
    blocks.emplace(current,i);
   }
   if(i==definition){excluded=current;}
  }
  const auto destination=blocks.find(target);
  if(!entry||!excluded||destination==blocks.end())return false;
  if(target==excluded)return false;
  blocks.erase(excluded);
  std::vector<uint32_t> successors{entry};
  while(!successors.empty()){
   const auto block=successors.back();successors.pop_back();
   if(block==target)return false;
   const auto begin=blocks.find(block);
   if(begin==blocks.end())continue;
   const auto first=begin->second+1;
   blocks.erase(begin);
   for(size_t i=first;i<instructions.size();++i){
    const auto& op=instructions[i];
    if(op.is(SpvOpLabel,2)||op.is(SpvOpFunctionEnd,1))break;
    if((op[0]&0xffff)==SpvOpSwitch){
     // A 64-bit selector has two-word literals. Decline mixed-width
     // modules unless the selector's width can be established.
     if(op.length<3||op.length%2==0||std::any_of(instructions.begin()+types,instructions.begin()+function,
        [](const auto& type){return type.is(SpvOpTypeInt,4)&&type[2]>32;}))return false;
     for(unsigned label=2;label<op.length;label+=2)successors.push_back(op[label]);
     break;
    }
    if(op.is(SpvOpBranch,2)){successors.push_back(op[1]);break;}
    if((op[0]&0xffff)==SpvOpBranchConditional){successors.push_back(op[2]);successors.push_back(op[3]);break;}
   }
  }
  return true;
 }
 std::vector<size_t> builtinStores(SpvBuiltIn builtin)const{
  std::map<uint32_t,uint32_t> outputPointers,variables,constants;
  std::vector<uint32_t> direct;
  std::map<std::pair<uint32_t,uint32_t>,uint32_t> members;
  for(const auto& op:instructions){
   if(op.is(SpvOpDecorate,4)&&op[2]==SpvDecorationBuiltIn&&op[3]==unsigned(builtin)){direct.push_back(op[1]);}
   if(op.is(SpvOpMemberDecorate,5)&&op[3]==SpvDecorationBuiltIn&&op[4]==unsigned(builtin)){members[{op[1],op[2]}]=op[4];}
   if(op.is(SpvOpTypePointer,4)&&op[2]==SpvStorageClassOutput){outputPointers[op[1]]=op[3];}
   if((op.is(SpvOpVariable,4)||op.is(SpvOpVariable,5))&&op[3]==SpvStorageClassOutput){variables[op[2]]=op[1];}
   if(op.is(SpvOpConstant,4)){constants[op[2]]=op[3];}
  }
  const auto entry=std::find_if(instructions.begin()+function,instructions.end(),[&](const auto& op){return op.is(SpvOpFunction,5)&&op[2]==main;});
  if(entry==instructions.end())return {};
  std::vector<size_t> stores;
  for(auto it=std::next(entry);it!=instructions.end()&&!it->is(SpvOpFunctionEnd,1);++it){
   const auto& op=*it;
   if(op.is(SpvOpAccessChain,5)||op.is(SpvOpInBoundsAccessChain,5)){
    const auto base=variables.find(op[3]),index=constants.find(op[4]);
    if(base!=variables.end()&&index!=constants.end()){
     const auto pointer=outputPointers.find(base->second);
     if(pointer!=outputPointers.end()&&members.count({pointer->second,index->second})){direct.push_back(op[2]);}
    }
   }
   if(op.is(SpvOpCopyObject,4)&&std::find(direct.begin(),direct.end(),op[3])!=direct.end()){
    direct.push_back(op[2]);
   }
   if(op.is(SpvOpStore,3)&&std::find(direct.begin(),direct.end(),op[1])!=direct.end()){
    stores.push_back(size_t(it-instructions.begin()));
   }
  }
  return stores;
 }
 std::vector<uint32_t> rewrite(const std::vector<uint32_t>& annotations,const std::vector<uint32_t>& declarations,
                               const std::vector<uint32_t>& functions,const Insertions& after,
                               const Replacements& replace,uint32_t output=0)const{
  std::vector<uint32_t> code(source.begin(),source.begin()+5);
  code[3]=bounds;
  for(size_t i=0;i<instructions.size();++i){
   if(i==types){code.insert(code.end(),annotations.begin(),annotations.end());}
   if(i==function){code.insert(code.end(),declarations.begin(),declarations.end());}
   const auto& x=instructions[i];const auto begin=code.size();
   code.insert(code.end(),x.words,x.words+x.length);
   if(output&&(x[0]&0xffff)==SpvOpEntryPoint&&x[2]==main){
    code[begin]+=1u<<16;code.push_back(output);
   }
   for(auto edit=replace.lower_bound({i,0});edit!=replace.end()&&edit->first.first==i;++edit){
    const auto operand=edit->first.second;
    if(!operand||operand>=x.length){throw std::runtime_error("ShaderRegex 修改的操作数越界");}
    code[begin+operand]=edit->second;
   }
   if(const auto tail=after.find(i);tail!=after.end()){code.insert(code.end(),tail->second.begin(),tail->second.end());}
  }
  code.insert(code.end(),functions.begin(),functions.end());
#ifdef GIBOX_VK_SPIRV_VALIDATION
  spvtools::SpirvTools validator(SPV_ENV_VULKAN_1_1);
  if(!validator.Validate(code))throw std::runtime_error("修改后的 ShaderRegex SPIR-V 未通过 Vulkan 校验");
#endif
  return code;
 }
};

struct Patch : Module {
 std::map<uint32_t,Instruction> variables,pointers,constants;
 std::map<uint32_t,std::map<unsigned,uint32_t>> decorations;
 std::map<std::pair<uint32_t,unsigned>,std::string_view> members;
 uint32_t glsl=0,voidType=0,floatType=0,boolType=0,vec4=0,vec3=0,vec2=0;
 uint32_t mainTex=0,output=0,colorOutput=0,integer=0,zero=0,one=0,zeroFloat=0,oneFloat=0;
 size_t sample=0;
 bool earlyTests=false;
 std::vector<uint32_t> annotations,declarations,functions;
 Insertions after;
 Replacements replace;
 void replaceAt(size_t instruction,unsigned operand,uint32_t value){
  const auto [at,inserted]=replace.emplace(std::make_pair(instruction,operand),value);
  if(!inserted&&at->second!=value){throw std::runtime_error("ShaderRegex 补丁修改同一操作数且结果冲突");}
 }

 explicit Patch(const std::vector<uint32_t>& code,std::string_view entry):Module(code,entry,SpvExecutionModelFragment){
  for(const auto& x:instructions){
   if(x.is(SpvOpExecutionMode,3)&&(x[2]==SpvExecutionModeEarlyFragmentTests||
                                 x[2]==SpvExecutionModeEarlyAndLateFragmentTestsAMD)){earlyTests=true;}
   if(x.is(SpvOpTypeVoid,2)){voidType=x[1];}
   if(x.is(SpvOpTypeFloat,3)&&x[2]==32)floatType=x[1];
   if(x.is(SpvOpTypeBool,2))boolType=x[1];
   if(x.is(SpvOpTypeInt,4)&&x[2]==32&&x[3]==1)integer=x[1];
   if((x[0]&0xffff)==SpvOpExtInstImport&&x.name(2)=="GLSL.std.450")glsl=x[1];
   if((x[0]&0xffff)==SpvOpName&&x.name(2)=="_MainTex"){
    if(mainTex&&mainTex!=x[1])throw std::runtime_error("ShaderRegex 主纹理标识不唯一");
    mainTex=x[1];
   }
   if((x[0]&0xffff)==SpvOpMemberName)members.emplace(std::make_pair(x[1],x[2]),x.name(3));
   if(x.is(SpvOpDecorate,4))decorations[x[1]].emplace(x[2],x[3]);
   if(x.is(SpvOpTypePointer,4))pointers.emplace(x[1],x);
   if(x.is(SpvOpConstant,4))constants.emplace(x[2],x);
   if(x.is(SpvOpVariable,4)||x.is(SpvOpVariable,5))variables.emplace(x[2],x);
  }
  if(entries!=1||!main||!types||!function||!glsl||!floatType||!integer||!mainTex)
   throw std::runtime_error("ShaderRegex 找不到唯一片元入口、纹理或标量类型");
  for(const auto& x:instructions)if(x.is(SpvOpTypeVector,4)&&x[2]==floatType){
   if(x[3]==2){vec2=x[1];}
   if(x[3]==3){vec3=x[1];}
   if(x[3]==4){vec4=x[1];}
  }
  for(const auto& [id,x]:constants)if(x[1]==integer){
   if(x[3]==0){zero=id;}
   if(x[3]==1){one=id;}
  }else if(x[1]==floatType){
   if(x[3]==0){zeroFloat=id;}
   if(x[3]==0x3f800000){oneFloat=id;}
  }
  for(const auto& [id,x]:variables){
   if(x[3]!=SpvStorageClassOutput||valueType(id,SpvStorageClassOutput)!=vec4)continue;
   if(decorated(id,SpvDecorationLocation)==0){colorOutput=id;}
   if(auto location=decorated(id,SpvDecorationLocation);location==1){output=id;}
  }
  const auto texType=valueType(mainTex,SpvStorageClassUniformConstant);
  if(!texType||!vec2||!vec3||!vec4||!zero||!one||!colorOutput||decorated(mainTex,SpvDecorationDescriptorSet)!=0)
   throw std::runtime_error("ShaderRegex 原始材质资源或输出接口不符");
  std::set<uint32_t> loaded;
  for(size_t i=function+1;i<instructions.size();i++){
   const auto& x=instructions[i];
   if(x.is(SpvOpFunctionEnd,1))break;
   const auto op=x[0]&0xffff;
   if(op==SpvOpLoad&&x.length>=4&&x[3]==mainTex&&x[1]==texType)loaded.insert(x[2]);
   // A merge keeps the same sampled resource only when every incoming
   // edge is proven. Unknown loop back edges cannot establish an alias.
   if(op==SpvOpPhi&&x.length>=5&&x.length%2&&x[1]==texType){
    bool same=true;
    for(unsigned j=3;j<x.length;j+=2)same&=loaded.count(x[j])!=0;
    if(same)loaded.insert(x[2]);
   }
   if(x.is(SpvOpSelect,6)&&x[1]==texType&&loaded.count(x[4])&&loaded.count(x[5]))loaded.insert(x[2]);
   if(x.is(SpvOpCopyObject,4)&&x[1]==texType&&loaded.count(x[3]))loaded.insert(x[2]);
   if((x[0]&0xffff)==SpvOpImageSampleImplicitLod&&x[1]==vec4&&loaded.count(x[3])){
    sample=i;break;
   }
  }
  if(!sample||instructions[function][2]!=main)
   throw std::runtime_error("ShaderRegex 找不到原版颜色图采样的 UV");
 }

 unsigned decorated(uint32_t id,unsigned tag)const{
  const auto record=decorations.find(id);
  if(record==decorations.end())return ~0u;
  const auto value=record->second.find(tag);
  return value==record->second.end()?~0u:value->second;
 }
 uint32_t valueType(uint32_t variable,SpvStorageClass storage)const{
  const auto v=variables.find(variable);if(v==variables.end()||v->second[3]!=unsigned(storage))return 0;
  const auto p=pointers.find(v->second[1]);return p==pointers.end()?0:p->second[3];
 }
 bool constant(uint32_t id,uint32_t bits,uint32_t type=0)const{
  const auto found=constants.find(id);
  return found!=constants.end()&&found->second[3]==bits&&(!type||found->second[1]==type);
 }
 bool member(const Instruction& x,std::string_view name,unsigned componentCount=0)const{
  if(!x.is(SpvOpAccessChain,5)||decorated(x[3],SpvDecorationDescriptorSet)!=1)return false;
  const auto field=constants.find(x[4]);
  const auto p=pointers.find(x[1]);
  if(field==constants.end()||p==pointers.end()||p->second[2]!=SpvStorageClassUniform||
     (componentCount==4&&p->second[3]!=vec4)||(componentCount==3&&p->second[3]!=vec3)||
     (componentCount==1&&p->second[3]!=floatType))return false;
  auto found=members.find({valueType(x[3],SpvStorageClassUniform),field->second[3]});
  return found!=members.end()&&found->second==name;
 }
 static void emit(std::vector<uint32_t>& out,SpvOp op,std::initializer_list<uint32_t> args){
  out.push_back(uint32_t((args.size()+1)<<16)|uint32_t(op));
  out.insert(out.end(),args);
 }
 uint32_t id(){return bounds++;}
 uint32_t floatLiteral(float value){
  uint32_t bits;
  std::memcpy(&bits,&value,sizeof bits);
  for(const auto& [key,word]:constants){if(word[1]==floatType&&word[3]==bits){return key;}}
  const auto literal=id();
  emit(declarations,SpvOpConstant,{floatType,literal,bits});
  return literal;
 }

 size_t enabledBranch(size_t field)const{
  if(field+10>=instructions.size())return 0;
  const auto* input=instructions.data()+field;
  if(!input[1].is(SpvOpLoad,4)||input[1][3]!=input[0][2]||
     !input[2].is(SpvOpFOrdLessThan,5)||!constant(input[2][3],0,floatType)||input[2][4]!=input[1][2])return 0;
  size_t next=3;
  uint32_t condition=input[2][2];
  if(input[next].is(SpvOpLoad,4)){
   const auto* test=input+next;
   if(!test[1].is(SpvOpCompositeInsert,6)||test[1][3]!=condition||test[1][4]!=test[0][2]||
      !test[2].is(SpvOpStore,3)||test[2][1]!=test[0][3]||test[2][2]!=test[1][2]||
      !test[3].is(SpvOpLoad,4)||test[3][3]!=test[2][1]||
      !test[4].is(SpvOpCompositeExtract,5)||test[4][3]!=test[3][2]||test[4][4]!=test[1][5])return 0;
   condition=test[4][2];next+=5;
  }else if(input[next].is(SpvOpStore,3)){
   const auto* test=input+next;
   if(test[0][2]!=condition||!test[1].is(SpvOpLoad,4)||test[1][3]!=test[0][1])return 0;
   condition=test[1][2];next+=2;
  }
  return input[next].is(SpvOpSelectionMerge,3)&&input[next+1].is(SpvOpBranchConditional,4)&&
         input[next+1][1]==condition?field+next+1:0;
 }

 // Trace location 1 alpha back to either a packed vector or the unquantized
 // arm of a material-dependent packing branch. Never patch the packed bits.
 struct EmissionTarget {
  uint32_t base=0,lane=0;
  size_t use=0;
  bool scalar=false;
 };
 bool preservesAlpha(size_t at,uint32_t variable)const{
  if(at<2)return false;
  const auto& v=instructions[at-2];const auto& shuffle=instructions[at-1];
  return load(v,vec4,variable)&&shuffle.is(SpvOpVectorShuffle,9)&&shuffle[1]==vec4&&
         shuffle[3]==v[2]&&shuffle[8]==3&&store(instructions[at],variable,shuffle[2]);
 }
 EmissionTarget emissionTarget()const{
  size_t final=0,alpha=0;
  for(size_t i=function+1;i<instructions.size();++i){
   const auto& x=instructions[i];
   if(x.is(SpvOpFunctionEnd,1))break;
   if(x.is(SpvOpAccessChain,5)&&x[3]==output){
    if(!constant(x[4],3)||alpha)return {};
    alpha=i;
   }
   if(alpha&&i!=alpha+1&&x.is(SpvOpStore,3)&&x[1]==instructions[alpha][2])return {};
   if(!x.is(SpvOpStore,3)||x[1]!=output)continue;
   if(final)return {};
   final=i;
  }
  if(!final)return {};
  const auto& v=instructions[final-1];
  if(!alpha&&v.is(SpvOpLoad,4)&&v[1]==vec4&&v[2]==instructions[final][2]&&valueType(v[3],SpvStorageClassPrivate)==vec4)
   return {v[3],3,final-1,false};
  if(!preservesAlpha(final,output))return {};
  // The true arm supplies the game's alternate packing. The false arm
  // forwards the same scalar written by both native emission branches.
  if(alpha<14||alpha+1>=final-2)return {};
  const auto* a=instructions.data()+alpha;
  if(!a[-1].is(SpvOpLoad,4)||a[-1][1]!=floatType||!store(a[1],a[0][2],a[-1][2])||
     !a[-2].is(SpvOpLabel,2)||!a[-3].is(SpvOpBranch,2)||a[-3][1]!=a[-2][1]||
     !a[-5].is(SpvOpLoad,4)||a[-5][1]!=floatType||!store(a[-4],a[-1][3],a[-5][2]))return {};
  const bool scalar=valueType(a[-5][3],SpvStorageClassPrivate)==floatType;
  const auto* alt=a-(scalar?6:7);
  if(!alt[0].is(SpvOpLabel,2)||!alt[-1].is(SpvOpBranch,2)||alt[-1][1]!=a[-2][1]||
     !alt[-4].is(SpvOpAccessChain,5)||!load(alt[-3],floatType,alt[-4][2])||
     !store(alt[-2],a[-1][3],alt[-3][2])||
     !alt[-5].is(SpvOpLabel,2)||!alt[-6].is(SpvOpBranchConditional,4)||
     alt[-6][2]!=alt[-5][1]||alt[-6][3]!=alt[0][1]||
     !alt[-7].is(SpvOpSelectionMerge,3)||alt[-7][1]!=a[-2][1])return {};
  if(scalar)return {a[-5][3],0,alpha-5,true};
  if(!a[-6].is(SpvOpAccessChain,5)||a[-6][2]!=a[-5][3]||!constant(a[-6][4],0))return {};
  const auto type=valueType(a[-6][3],SpvStorageClassPrivate);
  if(type!=vec4&&type!=vec3&&type!=vec2)return {};
  return {a[-6][3],0,alpha-5,false};
 }

 struct DeferredSite {size_t clamp,save,root,write;};
 std::vector<DeferredSite> deferredEmissionSites(uint32_t& normalization)const{
  if(!output)return {};
  const auto target=emissionTarget();
  if(!target.base)return {};
  const size_t final=target.use;
  size_t enabled=0,scale=0;
  std::vector<DeferredSite> sites;
  std::set<uint32_t> aliases;
  if(target.scalar)aliases.insert(target.base);
  for(size_t i=function+1;i<final;i++){
   const auto& x=instructions[i];
   if(x.is(SpvOpAccessChain,5)&&x[3]==target.base){
    if(!constants.count(x[4]))return {};
    if(constant(x[4],target.lane))aliases.insert(x[2]);
   }
   if(i<=sample)continue;
   if(member(x,"_EnableEmissionBloom",1)){if(enabled)return {};enabled=i;}
   if(member(x,"_EmissionBloomScale",1)){if(scale)return {};scale=i;}
  }
  if(!enabled||scale<=enabled||final-scale>350)return {};
  const auto branch=enabledBranch(enabled);
  if(!branch||branch+2!=scale||!instructions[branch+1].is(SpvOpLabel,2)||instructions[branch+1][1]!=instructions[branch][2])return {};
  size_t split=0;
  for(size_t i=scale+1;i<final;i++)if(instructions[i].is(SpvOpLabel,2)&&instructions[i][1]==instructions[branch][3]){
   split=i;break;
  }
  if(!split)return {};
  for(size_t i=scale+1;i+7<final;i++){
   const auto& clamp=instructions[i];
   if(!clamp.is(SpvOpExtInst,8)||clamp[1]!=floatType||clamp[3]!=glsl||clamp[4]!=clampOp||
      !constant(clamp[6],0,floatType)||!constant(clamp[7],0x3f800000,floatType))continue;
   size_t next=i+1;
   if(instructions[next].is(SpvOpAccessChain,5))++next;
   const size_t saveAt=next;
   const auto& save=instructions[next++];
   if(!save.is(SpvOpStore,3)||save[2]!=clamp[2])continue;
   const auto& base=instructions[i-1];
   if(!base.is(SpvOpLoad,4)||base[2]!=clamp[5]||base[3]!=save[1]){
    // The native compiler may build separate access chains for the same scalar in a vector.
    if(i<2||next!=i+3||!base.is(SpvOpLoad,4)||base[2]!=clamp[5])continue;
    const auto& ptr=instructions[i-2];const auto& dest=instructions[i+1];
    if(!ptr.is(SpvOpAccessChain,5)||base[3]!=ptr[2]||save[1]!=dest[2]||ptr[3]!=dest[3]||ptr[4]!=dest[4])continue;
   }
   if(instructions[next].is(SpvOpAccessChain,5))++next;
   const auto& load=instructions[next++];const auto& sqrt=instructions[next++];
   const size_t root=next-1;
   if(!target.scalar){
    if(!instructions[next].is(SpvOpAccessChain,5)||instructions[next][2]!=instructions[next+1][1])continue;
    ++next;
   }
   const auto& store=instructions[next];
   if(!load.is(SpvOpLoad,4)||!sqrt.is(SpvOpExtInst,6)||sqrt[3]!=glsl||sqrt[4]!=sqrtOp||sqrt[5]!=load[2]||
      !store.is(SpvOpStore,3)||!aliases.count(store[1])||store[2]!=sqrt[2])continue;
   if(load[3]!=save[1]){
    const auto& from=instructions[root-2];const auto& dest=instructions[i+1];
    if(!dest.is(SpvOpAccessChain,5)||!from.is(SpvOpAccessChain,5)||from[2]!=load[3]||
       from[3]!=dest[3]||from[4]!=dest[4])continue;
   }
   const size_t beforeLoad=instructions[i-2].is(SpvOpAccessChain,5)?i-2:i-1;
   if(beforeLoad<scale+4)continue;
   auto previous=beforeLoad-1;
   if(!instructions[previous].is(SpvOpStore,3)||previous<2)continue;
   const auto saveBase=instructions[previous--];
   if(instructions[previous].is(SpvOpAccessChain,5)){
    const auto& dest=instructions[previous--];
    const auto& from=instructions[beforeLoad];
    if(saveBase[1]!=dest[2]||!from.is(SpvOpAccessChain,5)||from[3]!=dest[3]||from[4]!=dest[4])continue;
   }else if(saveBase[1]!=base[3])continue;
   const auto& normalize=instructions[previous];
   if(!normalize.is(SpvOpFMul,5)||normalize[2]!=saveBase[2]||!constant(normalize[4],0x3d4ccccd,floatType))continue;
   if(i<split&&(previous!=scale+2||!instructions[scale+1].is(SpvOpLoad,4)||
      instructions[scale+1][3]!=instructions[scale][2]||normalize[3]!=instructions[scale+1][2]))continue;
   normalization=normalize[4];
   sites.push_back({i,saveAt,root,next});
  }
  if(sites.size()!=2||sites[0].write>=split||sites[1].clamp<=split)return {};
  const auto merge=instructions[branch-1][1];
  for(const auto& site:sites){
   size_t end=site.write+1;
   while(end<final&&!instructions[end].is(SpvOpBranch,2)){
    if(instructions[end].is(SpvOpLabel,2))return {};
    ++end;
   }
   if(end>=final||instructions[end][1]!=merge)return {};
  }
  // Ignore dead uses of a recycled register before each assignment, but
  // reject overwrites through any pointer, including ones made earlier.
  for(size_t i=sites[0].write+1;i<final;++i){
   if(i>=split&&i<=sites[1].write)continue;
   const auto& x=instructions[i];
   if((x[0]&0xffff)!=SpvOpStore)continue;
   if(aliases.count(x[1]))return {};
   if(x[1]==target.base&&(target.lane!=3||!preservesAlpha(i,target.base)))return {};
  }
  return sites;
 }

 bool binary(const Instruction& x,SpvOp op,uint32_t type,uint32_t a,uint32_t b)const{
  return x.is(op,5)&&x[1]==type&&((x[3]==a&&x[4]==b)||(x[3]==b&&x[4]==a));
 }
 bool load(const Instruction& x,uint32_t type,uint32_t pointer)const{
  return x.is(SpvOpLoad,4)&&x[1]==type&&x[3]==pointer;
 }
 static bool store(const Instruction& x,uint32_t pointer,uint32_t value){
  return x.is(SpvOpStore,3)&&x[1]==pointer&&x[2]==value;
 }
 bool extractRgb(const Instruction& x,uint32_t value)const{
  return x.is(SpvOpVectorShuffle,8)&&x[1]==vec3&&x[3]==value&&x[4]==value&&
         x[5]<x[6]&&x[6]<x[7]&&x[7]<4;
 }
 static bool sameLanes(const Instruction& x,const Instruction& y){
  return x[5]==y[5]&&x[6]==y[6]&&x[7]==y[7];
 }
 struct EmissionSite {
  size_t selected=0,outputWrite=0;
  uint32_t factor=0,guard=0,lit=0,nativeDifference=0;
  unsigned operand=4;
 };

 struct ColorRead {
  uint32_t value=0,pointer=0;
  const Instruction* lanes=nullptr;
  bool same(const ColorRead& other)const{
   if(!value||!other.value||pointer!=other.pointer)return false;
   return lanes?other.lanes&&sameLanes(*lanes,*other.lanes):!other.lanes;
  }
 };
 ColorRead readColor(size_t& at)const{
  const auto& read=instructions[at++];
  if(!read.is(SpvOpLoad,4))return {};
  if(read[1]==vec3)return {read[2],read[3],nullptr};
  if(read[1]!=vec4||at==instructions.size()||!extractRgb(instructions[at],read[2]))return {};
  const auto& lanes=instructions[at++];
  return {lanes[2],read[3],&lanes};
 }
 // In the single-target HDR pass the same native blend feeds RGB along with an independent
 // Fresnel term. Prove the path from the material emission uniforms to that output.
 EmissionSite forwardEmissionSite() {
  if(output||!zeroFloat||!oneFloat)return {};
  for(size_t i=sample+2;i+42<instructions.size();i++){
   const auto* p=instructions.data()+i;
   if(!member(p[0],"_EmissionColor_MHY",3)||!load(p[1],vec3,p[0][2])||
      !member(p[5],"_EmissionScaler",1)||!load(p[6],floatType,p[5][2])||
      !p[7].is(SpvOpCompositeConstruct,6)||p[7][1]!=vec3||
      p[7][3]!=p[6][2]||p[7][4]!=p[6][2]||p[7][5]!=p[6][2])continue;
   const auto previous=instructions[i-1].is(SpvOpVectorShuffle,8)?i-2:i-1;
   auto read=previous;
   const auto base=readColor(read);
   const auto tinted=p[3][1];
   if(!base.value||read!=i||!binary(p[2],SpvOpFMul,vec3,base.value,p[1][2])||
      !store(p[3],tinted,p[2][2])||!load(p[4],vec3,tinted)||
      !binary(p[8],SpvOpFMul,vec3,p[4][2],p[7][2]))continue;
   auto at=i+9;
   if(!base.same(readColor(at)))continue;
   const auto& negate=instructions[at++];
   const auto differenceBase=instructions[at-2][2];
   if(!negate.is(SpvOpFNegate,4)||negate[1]!=vec3||negate[3]!=differenceBase)continue;
   const auto& diff=instructions[at++];
   if(!binary(diff,SpvOpFAdd,vec3,p[8][2],negate[2])||!store(instructions[at++],tinted,diff[2]))continue;
   const auto factorAt=at;
   const auto& nativeFactor=instructions[at++];
   const auto& spread=instructions[at++];
   if(!nativeFactor.is(SpvOpLoad,4)||spread[1]!=vec3||spread[3]!=nativeFactor[2]||spread[4]!=nativeFactor[2])continue;
   const bool scalar=nativeFactor[1]==floatType&&spread.is(SpvOpCompositeConstruct,6)&&spread[5]==nativeFactor[2];
   const bool packed=nativeFactor[1]==vec3&&spread.is(SpvOpVectorShuffle,8)&&spread[5]==0&&spread[6]==0&&spread[7]==0;
   if((!scalar&&!packed)||!load(instructions[at],vec3,tinted)||
      !binary(instructions[at+1],SpvOpFMul,vec3,spread[2],instructions[at][2]))continue;
   const auto weighted=instructions[at+1][2];at+=2;
   const auto lit=readColor(at);
   if(!base.same(lit)||!binary(instructions[at],SpvOpFAdd,vec3,weighted,lit.value))continue;
   const auto color=instructions[at++][2],mixed=instructions[at][1];
   if(!store(instructions[at++],mixed,color))continue;
   const auto* q=instructions.data()+at;
   if(!load(q[0],boolType,q[0][3])||!q[1].is(SpvOpSelectionMerge,3)||!q[2].is(SpvOpBranchConditional,4)||
      q[2][1]!=q[0][2]||!q[3].is(SpvOpLabel,2)||q[3][1]!=q[2][2]||!load(q[4],vec3,mixed)||
      !store(q[5],q[5][1],q[4][2])||!q[6].is(SpvOpBranch,2)||q[6][1]!=q[1][1]||
      !q[7].is(SpvOpLabel,2)||q[7][1]!=q[2][3])continue;
   at+=8;
   if(!base.same(readColor(at))||!store(instructions[at],q[5][1],instructions[at-1][2])||
      !instructions[at+1].is(SpvOpBranch,2)||instructions[at+1][1]!=q[1][1]||
      !instructions[at+2].is(SpvOpLabel,2)||instructions[at+2][1]!=q[1][1]||
      !load(instructions[at+3],vec3,q[5][1]))continue;
   const auto selected=at+3;
   auto write=selected+1;
   if(lit.lanes){
    const auto& packedColor=instructions[write+1];
    if(!load(instructions[write],vec4,lit.pointer)||!packedColor.is(SpvOpVectorShuffle,9)||packedColor[1]!=vec4||
       packedColor[3]!=instructions[write][2]||packedColor[4]!=instructions[selected][2]||
       packedColor[5]!=4||packedColor[6]!=5||packedColor[7]!=6||packedColor[8]!=3||
       !store(instructions[write+2],lit.pointer,packedColor[2]))continue;
    write+=2;
   }else if(!store(instructions[write],lit.pointer,instructions[selected][2]))continue;
   bool reachesOutput=false;
   for(size_t end=write+1;end+4<instructions.size();end++){
    const auto& x=instructions[end];
    if(x.is(SpvOpLabel,2)||(x.is(SpvOpStore,3)&&x[1]==lit.pointer))break;
    auto readAt=end;
    const auto rgb=readColor(readAt);
    if(!rgb.value||rgb.pointer!=lit.pointer||readAt+3>=instructions.size())continue;
    const auto* tail=instructions.data()+readAt;
    if(tail[0].is(SpvOpFAdd,5)&&tail[0][1]==vec3&&(tail[0][3]==rgb.value||tail[0][4]==rgb.value)&&
       load(tail[1],vec4,colorOutput)&&tail[2].is(SpvOpVectorShuffle,9)&&tail[2][3]==tail[1][2]&&tail[2][4]==tail[0][2]&&
       tail[2][5]==4&&tail[2][6]==5&&tail[2][7]==6&&tail[2][8]==3&&store(tail[3],colorOutput,tail[2][2])){
     reachesOutput=true;break;
    }
   }
   if(!reachesOutput)continue;
   auto factor=nativeFactor[2];
   if(packed){
    factor=id();
    emit(after[factorAt],SpvOpCompositeExtract,{floatType,factor,nativeFactor[2],0});
   }
   return {selected,lit.lanes?write-1:write,factor,q[0][2],lit.value,diff[2],lit.lanes?4u:2u};
  }
  return {};
 }

 void patchForwardEmission(const EmissionSite& site,uint32_t pixel,uint32_t params,uint32_t coverageScale){
  auto& code=after[site.selected];
  const auto mask=id(),strength=id(),scaled=id(),original=id(),sum=id(),clamped=id(),active=id(),adjusted=id();
  auto& sampling=after[sample];
  emit(sampling,SpvOpCompositeExtract,{floatType,mask,pixel,1});
  emit(sampling,SpvOpCompositeExtract,{floatType,strength,params,1});
  emit(sampling,SpvOpFMul,{floatType,scaled,mask,strength});
  const auto amount=applyCoverage(sampling,scaled,coverageScale);
  emit(sampling,SpvOpFOrdNotEqual,{boolType,active,amount,zeroFloat});
  emit(code,SpvOpSelect,{floatType,original,site.guard,site.factor,zeroFloat});
  emit(code,SpvOpFAdd,{floatType,sum,original,amount});
  emit(code,SpvOpExtInst,{floatType,clamped,glsl,clampOp,sum,zeroFloat,oneFloat});
  emit(code,SpvOpSelect,{floatType,adjusted,active,clamped,original});

  // Forward color is already lit, so add emissive radiance directly.
  const auto delta=id(),increase=id(),decrease=id(),added=id(),removed=id(),change=id(),color=id();
  emit(code,SpvOpFSub,{floatType,delta,adjusted,original});
  emit(code,SpvOpExtInst,{floatType,increase,glsl,maxOp,delta,zeroFloat});
  emit(code,SpvOpExtInst,{floatType,decrease,glsl,minOp,delta,zeroFloat});
  emit(code,SpvOpVectorTimesScalar,{vec3,added,site.lit,increase});
  emit(code,SpvOpVectorTimesScalar,{vec3,removed,site.nativeDifference,decrease});
  emit(code,SpvOpFAdd,{vec3,change,added,removed});
  emit(code,SpvOpFAdd,{vec3,color,instructions[site.selected][2],change});
  replaceAt(site.outputWrite,site.operand,color);
 }

 bool materialCutoutSample()const{
  const auto& textureSample=instructions[sample];
  if(sample+1>=instructions.size()||
     (textureSample.length!=5&&!(textureSample.length==7&&textureSample[5]==SpvImageOperandsBiasMask)))return false;
  const auto sampledType=valueType(mainTex,SpvStorageClassUniformConstant);
  uint32_t imageType=0;
  for(size_t i=types;i<function;i++){
   const auto& x=instructions[i];
   if(x.is(SpvOpTypeSampledImage,3)&&x[1]==sampledType){imageType=x[2];break;}
  }
  bool colorImage=false;
  for(size_t i=types;i<function;i++){
   const auto& x=instructions[i];
   if(x.is(SpvOpTypeImage,9)&&x[1]==imageType){
    colorImage=x[2]==floatType&&x[3]==SpvDim2D&&!x[4]&&!x[5]&&!x[6]&&x[7]==1;
    break;
   }
  }
  const auto& saved=instructions[sample+1];
  if(!colorImage||!saved.is(SpvOpStore,3)||saved[2]!=textureSample[2]||
     valueType(saved[1],SpvStorageClassPrivate)!=vec4)return false;

  // The character material tests the sampled alpha against its native cutoff. The
  // lightmap AO field distinguishes this material family from the outline pass.
  bool alphaUse=false,alphaTest=false,lightmapAO=false;
  for(size_t i=function+1;i<instructions.size();i++){
   const auto& x=instructions[i];
   if(x.is(SpvOpFunctionEnd,1))break;
   if(member(x,"_OutlineColor",4))return false;
   if(member(x,"_MainTexAlphaUse",1)){alphaUse=true;}
   if(member(x,"_UseLightMapColorAO",1)){lightmapAO=true;}
   if(i<sample+4||i+3>=instructions.size()||!member(x,"_MainTexAlphaCutoff",1))continue;
   const auto& alphaPointer=instructions[i-2];
   const auto& alpha=instructions[i-1];
   const auto& cutoff=instructions[i+1];
   const auto& op=instructions[i+2];
   const auto& add=instructions[i+3];
   if(!alphaPointer.is(SpvOpAccessChain,5)||alphaPointer[3]!=saved[1]||!constant(alphaPointer[4],3)||
      !alpha.is(SpvOpLoad,4)||alpha[1]!=floatType||alpha[3]!=alphaPointer[2]||
      !cutoff.is(SpvOpLoad,4)||cutoff[1]!=floatType||cutoff[3]!=x[2])continue;
   if((op.is(SpvOpFSub,5)&&op[3]==alpha[2]&&op[4]==cutoff[2])||
      (op.is(SpvOpFNegate,4)&&op[3]==cutoff[2]&&add.is(SpvOpFAdd,5)&&add[3]==alpha[2]&&add[4]==op[2])){
    alphaTest=true;
   }
  }
  return alphaUse&&alphaTest&&lightmapAO;
 }

 std::vector<size_t> cutoutSites()const{
  if(earlyTests||!voidType||!boolType||!zeroFloat||!oneFloat)return {};
  std::vector<size_t> sites;
  uint32_t block=0,sampledBlock=0;
  for(size_t i=function+1;i<instructions.size();i++){
   const auto& x=instructions[i];
   if(x.is(SpvOpFunctionEnd,1))break;
   if(x.is(SpvOpLabel,2)){block=x[1];}
   if(i==sample){sampledBlock=block;}
   if(x.is(SpvOpReturn,1)){
    if(!sampledBlock||(block!=sampledBlock&&!sampleDominates(block)))return {};
    sites.push_back(i-1);
   }
  }
  return sites;
 }

 uint32_t effectiveOpacity(std::vector<uint32_t>& code,uint32_t mask,uint32_t params){
  const auto fallback=id();
  emit(code,SpvOpCompositeExtract,{floatType,fallback,params,3});
  if(!mask)return fallback;
  const auto red=id(),missing=id(),effective=id();
  emit(code,SpvOpCompositeExtract,{floatType,red,mask,0});
  emit(code,SpvOpFOrdEqual,{boolType,missing,red,zeroFloat});
  emit(code,SpvOpSelect,{floatType,effective,missing,fallback,red});
  return effective;
 }
 uint32_t fractionalOpacity(std::vector<uint32_t>& code,uint32_t opacity){
  const auto positive=id(),belowOne=id(),fractional=id();
  emit(code,SpvOpFOrdGreaterThan,{boolType,positive,opacity,zeroFloat});
  emit(code,SpvOpFOrdLessThan,{boolType,belowOne,opacity,oneFloat});
  emit(code,SpvOpLogicalAnd,{boolType,fractional,positive,belowOne});
  return fractional;
 }
 uint32_t materialCoverage(std::vector<uint32_t>& code,uint32_t opacity,uint32_t flags){
  // DebugShaderOutput blends with SRC_ALPHA = 1 - rt6.w. Approximate
  // only the visible emission when the ordinary Component draw survives.
  // Committed compositions discard these pixels in patchCutout instead.
  const auto fractional=fractionalOpacity(code,opacity);
  const auto enabled=id(),visible=id(),scale=id(),result=id();
  emit(code,SpvOpCompositeExtract,{floatType,enabled,flags,0});
  emit(code,SpvOpFSub,{floatType,visible,oneFloat,opacity});
  emit(code,SpvOpFMul,{floatType,scale,enabled,visible});
  emit(code,SpvOpSelect,{floatType,result,fractional,scale,oneFloat});
  return result;
 }
 uint32_t applyCoverage(std::vector<uint32_t>& code,uint32_t amount,uint32_t scale){
  if(!scale)return amount;
  const auto value=id();
  emit(code,SpvOpFMul,{floatType,value,scale,amount});
  return value;
 }
 // An outline follows TexFx's bit 3 independently of the material coverage.
 void patchCutout(uint32_t mask,uint32_t tune,bool outline,const std::vector<size_t>& sites,
                  uint32_t coverageOutput,bool front,uint32_t compositionReady,std::pair<float,float> coverageRange,
                  bool hideWhenComposed){
  const auto type=id(),procedure=id(),pixel=id(),params=id(),entry=id(),discard=id(),done=id();
  const auto hidden=id();
  if(hideWhenComposed){emit(declarations,SpvOpTypeFunction,{type,voidType,floatType});}
  else if(compositionReady){emit(declarations,SpvOpTypeFunction,{type,voidType,vec4,vec4,floatType});}
  else{emit(declarations,SpvOpTypeFunction,{type,voidType,vec4,vec4});}
  emit(functions,SpvOpFunction,{voidType,procedure,SpvFunctionControlMaskNone,type});
  if(!hideWhenComposed){
   emit(functions,SpvOpFunctionParameter,{vec4,pixel});
   emit(functions,SpvOpFunctionParameter,{vec4,params});
  }
  const auto composed=compositionReady?id():0;
  if(composed){emit(functions,SpvOpFunctionParameter,{floatType,composed});}
  emit(functions,SpvOpLabel,{entry});
  const auto effective=hideWhenComposed?0:effectiveOpacity(functions,mask?pixel:0,params);
  uint32_t fractionalComposed=0;
  if(composed&&!hideWhenComposed){
   const auto present=id(),fractional=fractionalOpacity(functions,effective);
   fractionalComposed=id();
   emit(functions,SpvOpFOrdGreaterThan,{boolType,present,composed,zeroFloat});
   emit(functions,SpvOpLogicalAnd,{boolType,fractionalComposed,present,fractional});
  }
  if(hideWhenComposed){
   // This is the unmodified caller's coverage, needed until the entire independent replacement can be composited.
   emit(functions,SpvOpFOrdGreaterThan,{boolType,hidden,composed,zeroFloat});
  }else if(coverageOutput&&fractionalComposed){
   // The compositor discards empty coverage. Leave it empty until the matching
   // material draw and all required composite work can be enabled together.
   emit(functions,SpvOpLogicalNot,{boolType,hidden,fractionalComposed});
  }else if(coverageOutput){
   const auto zeroCoverage=id(),fullCoverage=id();
   emit(functions,SpvOpFOrdEqual,{boolType,zeroCoverage,effective,zeroFloat});
   emit(functions,SpvOpFOrdEqual,{boolType,fullCoverage,effective,oneFloat});
   emit(functions,SpvOpLogicalOr,{boolType,hidden,zeroCoverage,fullCoverage});
  }else if(outline){
   const auto flags=id(),bits=id(),eight=id(),sixteen=id(),opaqueOutline=id(),nonzero=id(),full=id();
   emit(declarations,SpvOpConstant,{floatType,eight,0x41000000});
   emit(declarations,SpvOpConstant,{floatType,sixteen,0x41800000});
   emit(functions,SpvOpCompositeExtract,{floatType,flags,params,0});
   emit(functions,SpvOpFMod,{floatType,bits,flags,sixteen});
   emit(functions,SpvOpFOrdLessThan,{boolType,opaqueOutline,bits,eight});
   emit(functions,SpvOpFOrdNotEqual,{boolType,nonzero,effective,zeroFloat});
   emit(functions,SpvOpFOrdEqual,{boolType,full,effective,oneFloat});
   emit(functions,SpvOpSelect,{boolType,hidden,opaqueOutline,nonzero,full});
  }else if(fractionalComposed){
   const auto full=id();
   emit(functions,SpvOpFOrdEqual,{boolType,full,effective,oneFloat});
   emit(functions,SpvOpLogicalOr,{boolType,hidden,full,fractionalComposed});
  }else{
   emit(functions,SpvOpFOrdEqual,{boolType,hidden,effective,oneFloat});
  }
  emit(functions,SpvOpSelectionMerge,{done,SpvSelectionControlMaskNone});
  emit(functions,SpvOpBranchConditional,{hidden,discard,done});
  emit(functions,SpvOpLabel,{discard});
  emit(functions,SpvOpKill,{});
  emit(functions,SpvOpLabel,{done});
  if(coverageOutput){
   auto stored=effective;
   if(coverageRange.first>0.f&&coverageRange.second<1.f){
    // Attachment conversion must not round fractional coverage to TexFx's 0/1 discard sentinels.
    stored=id();
    emit(functions,SpvOpExtInst,{floatType,stored,glsl,clampOp,effective,
                                floatLiteral(coverageRange.first),floatLiteral(coverageRange.second)});
   }
   // TexFx's compositor distinguishes front and back in G and R, respectively.
   const auto coverage=id();
   emit(functions,SpvOpCompositeConstruct,{vec4,coverage,front?zeroFloat:stored,front?stored:zeroFloat,zeroFloat,stored});
   emit(functions,SpvOpStore,{coverageOutput,coverage});
  }
  emit(functions,SpvOpReturn,{});
  emit(functions,SpvOpFunctionEnd,{});
  for(const auto site:sites){
   if(hideWhenComposed){emit(after[site],SpvOpFunctionCall,{voidType,id(),procedure,compositionReady});}
   else if(compositionReady){emit(after[site],SpvOpFunctionCall,{voidType,id(),procedure,mask?mask:tune,tune,compositionReady});}
   else{emit(after[site],SpvOpFunctionCall,{voidType,id(),procedure,mask?mask:tune,tune});}
  }
 }

 // Upstream only recolors mask alpha in [8/256, 64/256). Filtered samples
 // follow those same boundaries. The caller zeros disabled HSV parameters.
 void patchHsv(uint32_t pixel,uint32_t tune){
  auto number=[&](float value){
   uint32_t bits;
   std::memcpy(&bits,&value,sizeof(bits));
   for(const auto& [key,word]:constants)if(word[1]==floatType&&word[3]==bits)return key;
   const auto key=id();
   emit(declarations,SpvOpConstant,{floatType,key,bits});
   return key;
  };
  const auto three=number(3.f),six=number(6.f),oneThird=number(1.f/3),twoThirds=number(2.f/3);
  const auto alphaMin=number(0.03125f),alphaEnd=number(0.25f);
  const auto type=id(),transform=id(),color=id(),mask=id(),params=id(),entry=id(),recolor=id(),done=id();
  emit(declarations,SpvOpTypeFunction,{type,vec4,vec4,vec4,vec4});
  emit(functions,SpvOpFunction,{vec4,transform,SpvFunctionControlMaskNone,type});
  for(auto arg:{color,mask,params})emit(functions,SpvOpFunctionParameter,{vec4,arg});
  emit(functions,SpvOpLabel,{entry});

  auto op=[&](SpvOp command,uint32_t type,std::initializer_list<uint32_t> args){
   const auto result=id();
   functions.push_back(uint32_t((args.size()+3)<<16)|unsigned(command));
   functions.push_back(type);
   functions.push_back(result);
   functions.insert(functions.end(),args.begin(),args.end());
   return result;
  };
  const auto alpha=op(SpvOpCompositeExtract,floatType,{mask,3});
  const auto inRange=op(SpvOpLogicalAnd,boolType,{
   op(SpvOpFOrdGreaterThanEqual,boolType,{alpha,alphaMin}),
   op(SpvOpFOrdLessThan,boolType,{alpha,alphaEnd})});
  const auto hue=op(SpvOpCompositeExtract,floatType,{params,1});
  const auto saturation=op(SpvOpCompositeExtract,floatType,{params,2});
  const auto value=op(SpvOpCompositeExtract,floatType,{params,3});
  auto nonzero=[&](uint32_t field){return op(SpvOpFOrdNotEqual,boolType,{field,zeroFloat});};
  const auto changed=op(SpvOpLogicalOr,boolType,{
   nonzero(hue),op(SpvOpLogicalOr,boolType,{nonzero(saturation),nonzero(value)})});
  const auto enabled=op(SpvOpLogicalAnd,boolType,{inRange,changed});
  emit(functions,SpvOpSelectionMerge,{done,SpvSelectionControlMaskNone});
  emit(functions,SpvOpBranchConditional,{enabled,recolor,done});
  emit(functions,SpvOpLabel,{recolor});

  const auto red=op(SpvOpCompositeExtract,floatType,{color,0});
  const auto green=op(SpvOpCompositeExtract,floatType,{color,1});
  const auto blue=op(SpvOpCompositeExtract,floatType,{color,2});
  const auto high=op(SpvOpExtInst,floatType,{glsl,maxOp,red,op(SpvOpExtInst,floatType,{glsl,maxOp,green,blue})});
  const auto low=op(SpvOpExtInst,floatType,{glsl,minOp,red,op(SpvOpExtInst,floatType,{glsl,minOp,green,blue})});
  const auto chroma=op(SpvOpFSub,floatType,{high,low});
  auto divisor=[&](uint32_t field){return op(SpvOpSelect,floatType,{nonzero(field),field,oneFloat});};
  const auto hueDivisor=op(SpvOpFMul,floatType,{divisor(chroma),six});
  // RGB-to-HSV, then apply the INI offsets in turns, saturation and value.
  auto sector=[&](uint32_t left,uint32_t right,uint32_t offset){
   const auto diff=op(SpvOpFSub,floatType,{left,right});
   const auto angle=op(SpvOpFDiv,floatType,{diff,hueDivisor});
   return op(SpvOpFAdd,floatType,{angle,offset});
  };
  const auto redHue=sector(green,blue,zeroFloat);
  const auto greenHue=sector(blue,red,oneThird);
  const auto blueHue=sector(red,green,twoThirds);
  const auto isRed=op(SpvOpFOrdEqual,boolType,{red,high});
  const auto isGreen=op(SpvOpFOrdEqual,boolType,{green,high});
  const auto baseHue=op(SpvOpSelect,floatType,{isRed,redHue,op(SpvOpSelect,floatType,{isGreen,greenHue,blueHue})});
  const auto shiftedHue=op(SpvOpFAdd,floatType,{baseHue,hue});
  const auto shiftedSat=op(SpvOpFAdd,floatType,{op(SpvOpFDiv,floatType,{chroma,divisor(high)}),saturation});
  const auto shiftedVal=op(SpvOpFAdd,floatType,{high,value});

  // Hue turns select the three RGB sectors. Saturation and value offsets stay
  // additive as in TexFx, including negative offsets.
  auto component=[&](uint32_t offset){
   const auto turn=op(SpvOpFAdd,floatType,{shiftedHue,offset});
   const auto phase=op(SpvOpExtInst,floatType,{glsl,fractOp,turn});
   const auto wave=op(SpvOpFSub,floatType,{op(SpvOpFMul,floatType,{phase,six}),three});
   const auto positive=op(SpvOpExtInst,floatType,{glsl,absOp,wave});
   const auto unit=op(SpvOpFSub,floatType,{positive,oneFloat});
   const auto clamped=op(SpvOpExtInst,floatType,{glsl,clampOp,unit,zeroFloat,oneFloat});
   const auto fraction=op(SpvOpFSub,floatType,{clamped,oneFloat});
   const auto mixed=op(SpvOpFAdd,floatType,{op(SpvOpFMul,floatType,{shiftedSat,fraction}),oneFloat});
   return op(SpvOpFMul,floatType,{shiftedVal,mixed});
  };
  const auto rgba=op(SpvOpCompositeConstruct,vec4,{
   component(zeroFloat),component(twoThirds),component(oneThird),op(SpvOpCompositeExtract,floatType,{color,3})});
  emit(functions,SpvOpBranch,{done});
  emit(functions,SpvOpLabel,{done});
  const auto result=op(SpvOpPhi,vec4,{color,entry,rgba,recolor});
  emit(functions,SpvOpReturnValue,{result});
  emit(functions,SpvOpFunctionEnd,{});

  // Keep the original result ID (including its precision decorations) on the
  // selected RGBA value, so every material consumer reads it with the same layout.
  const auto original=id();
  replaceAt(sample,2,original);
  emit(after[sample],SpvOpFunctionCall,{vec4,instructions[sample][2],transform,original,pixel,tune});
 }

 // Shader compiler's two-branch material selection: both branches fill a vec3 temporary.
 std::pair<size_t,uint32_t> colorJoin(size_t start,uint32_t fallback)const{
  const auto end=std::min(start+64,instructions.size());
  for(size_t i=start;i+11<end;i++){
   const auto* p=instructions.data()+i;
   if(!p[0].is(SpvOpLabel,2)||!p[1].is(SpvOpLoad,4)||p[1][1]!=vec3||!p[2].is(SpvOpStore,3)||p[2][2]!=p[1][2]||
      !p[3].is(SpvOpBranch,2)||!p[4].is(SpvOpLabel,2)||!p[5].is(SpvOpLoad,4)||p[5][1]!=vec3||
      !p[6].is(SpvOpStore,3)||p[6][1]!=p[2][1]||p[6][2]!=p[5][2]||(p[1][3]!=fallback&&p[5][3]!=fallback)||
      !p[7].is(SpvOpBranch,2)||p[7][1]!=p[3][1]||!p[8].is(SpvOpLabel,2)||p[8][1]!=p[3][1]||
      !p[9].is(SpvOpLoad,4)||p[9][1]!=vec3||p[9][3]!=p[2][1]||!p[10].is(SpvOpStore,3)||p[10][2]!=p[9][2]||
      valueType(p[10][1],SpvStorageClassPrivate)!=vec3)continue;
   return {i+10,p[10][1]};
  }
  return {};
 }
 // A branch outside the material color selection can take the outline from
 // the vertex color. Override after both branches join, as TexFx does on PC.
 size_t outlineAfterVertexColor(size_t storeAt,uint32_t color)const{
  const size_t end=std::min(storeAt+48,instructions.size());
  for(size_t fallback=storeAt+2;fallback+4<end;fallback++){
   const auto& edge=instructions[fallback-1];
   const auto* p=instructions.data()+fallback;
   if(!edge.is(SpvOpBranch,2)||!p[0].is(SpvOpLabel,2)||!p[1].is(SpvOpLoad,4)||p[1][1]!=vec4||
      valueType(p[1][3],SpvStorageClassInput)!=vec4||!extractRgb(p[2],p[1][2])||
      p[2][5]!=0||p[2][6]!=1||p[2][7]!=2||!store(p[3],color,p[2][2]))continue;
   for(size_t tail=fallback+4;tail+1<end;tail++){
    const auto& next=instructions[tail];
    const auto& join=instructions[tail+1];
    if(next.is(SpvOpLabel,2))break;
    if(!next.is(SpvOpBranch,2))continue;
    if(next[1]!=edge[1]||!join.is(SpvOpLabel,2)||join[1]!=edge[1])break;
    for(size_t split=sample+1;split+1<storeAt;split++){
     const auto& merge=instructions[split];
     const auto& choose=instructions[split+1];
     if(!merge.is(SpvOpSelectionMerge,3)||merge[1]!=join[1]||!choose.is(SpvOpBranchConditional,4)||choose[3]!=p[0][1])continue;
     if(!sampleDominates(join[1]))return 0;
     size_t at=tail+1;
     while(at+1<instructions.size()&&(instructions[at+1][0]&0xffff)==SpvOpPhi)++at;
     return at;
    }
    break;
   }
  }
  return 0;
 }
 bool sampleDominates(uint32_t target)const{return dominates(sample,target);}

 struct OutlineSite {size_t at=0;uint32_t mergedColor=0;};
 OutlineSite outlineSite()const{
  OutlineSite found;
  for(size_t i=sample+1;i+8<instructions.size();i++){
   const auto* p=instructions.data()+i;
   if(!member(p[0],"_OutlineColor",4)||!p[1].is(SpvOpLoad,4)||p[1][3]!=p[0][2]||
      !p[2].is(SpvOpVectorShuffle,8)||p[2][1]!=vec3||p[2][3]!=p[1][2]||p[2][4]!=p[1][2]||
      p[2][5]!=0||p[2][6]!=1||p[2][7]!=2||!p[6].is(SpvOpFMul,5)||p[6][3]!=p[2][2]||
      !p[7].is(SpvOpStore,3)||p[7][2]!=p[6][2]||valueType(p[7][1],SpvStorageClassPrivate)!=vec3)continue;
   const auto first=colorJoin(i+8,p[7][1]);if(!first.first)continue;
   const auto last=colorJoin(first.first+1,first.second);if(!last.first)continue;
   if(found.at)return {};
   found={last.first,0};
   auto selected=last;
   for(unsigned step=0;step<4&&selected.first;step++){
    const auto merged=outlineAfterVertexColor(selected.first,selected.second);
    if(merged){found={merged,selected.second};break;}
    selected=colorJoin(selected.first+1,selected.second);
   }
  }
  return found;
 }

 void discardOutlineFragments(){
  // Call a terminating helper before executing the original fragment body. This keeps
  // the entry block's label, predecessors and shader interfaces intact.
  size_t at=function+1; // The fragment entry has no parameters.
  while(at+1<instructions.size()){
   const auto op=instructions[at+1][0]&0xffff;
   if(op!=SpvOpVariable&&op!=SpvOpLine&&op!=SpvOpNoLine)break;
   ++at;
  }
  const auto procedure=id(),entry=id(),call=id();
  emit(after[at],SpvOpFunctionCall,{voidType,call,procedure});
  emit(functions,SpvOpFunction,{voidType,procedure,SpvFunctionControlMaskNone,instructions[function][4]});
  emit(functions,SpvOpLabel,{entry});
  emit(functions,SpvOpKill,{});
  emit(functions,SpvOpFunctionEnd,{});
 }

 std::vector<uint32_t> build(unsigned effect,unsigned set,unsigned* channels=nullptr,bool hdr=false,
                             unsigned coverageLocation=UINT32_MAX,bool guardedCoverage=false,
                             std::pair<float,float> coverageRange={0.f,1.f}){
  const bool layer=layerEffect(effect);
  const bool discardOutline=effect==OutlineLayerDiscard;
  const bool fallback=effect==CompositionFallback;
  if(layer&&(coverageLocation>=8||hdr))return {};
  if(guardedCoverage&&(hdr||!materialEffect(effect)))return {};
  if(fallback&&!guardedCoverage)return {};
  const bool materialMask=effect==Bloom||effect==BackLayer||effect==FrontLayer;
  uint32_t normalization=0;
  const auto deferred=materialEffect(effect)&&!hdr?deferredEmissionSites(normalization):std::vector<DeferredSite>{};
  const auto emission=materialEffect(effect)&&hdr?forwardEmissionSite():EmissionSite{};
  const bool hsv=materialMask&&(!deferred.empty()||emission.selected)&&boolType&&zeroFloat&&oneFloat&&
                 sample+1<instructions.size()&&instructions[sample+1].is(SpvOpStore,3)&&
                 instructions[sample+1][2]==instructions[sample][2]&&
                 valueType(instructions[sample+1][1],SpvStorageClassPrivate)==vec4;
  const auto outline=outlineEffect(effect)?outlineSite():OutlineSite{};
  if(discardOutline&&(!outline.at||earlyTests||!voidType))return {};
  const bool material=!deferred.empty()||emission.selected;
  const bool outlineMask=outline.at&&(effect==OutlineMask||effect==OutlineMaskFlipped||effect==OutlineCutout);
  const bool coverage=(materialEffect(effect)&&(material||materialCutoutSample()))||outlineMask||
                      (outline.at&&effect>=OutlineScalar&&!discardOutline);
  const auto sites=coverage?cutoutSites():std::vector<size_t>{};
  const bool cutout=!sites.empty();
  if((guardedCoverage||(layer&&!discardOutline))&&!cutout)return {};
  uint32_t layerOutput=0;
  if(layer&&!discardOutline){
   for(const auto& [variable,info]:variables){
    if(info[3]==SpvStorageClassOutput&&decorated(variable,SpvDecorationLocation)==coverageLocation)return {};
   }
   const auto pointer=variables.at(colorOutput)[1];
   layerOutput=id();
   emit(annotations,SpvOpDecorate,{layerOutput,SpvDecorationLocation,coverageLocation});
   emit(declarations,SpvOpVariable,{pointer,layerOutput,SpvStorageClassOutput});
  }
  const bool palette=outline.at&&effect!=OutlineCutout&&effect!=OutlineScalarCutout&&!discardOutline;
  const bool lighting=material&&materialMask;
  const bool mask=lighting||(cutout&&(materialMask||outlineMask));
  if(!lighting&&!palette&&!cutout&&!discardOutline)return {};
  if(discardOutline){discardOutlineFragments();}
  const auto imageType=valueType(mainTex,SpvStorageClassUniformConstant);
  auto& sampling=after[sample];
  auto sampleTexture=[&](unsigned binding,uint32_t constOffset=0){
   const auto texture=id(),image=id(),pixel=id();
   emit(annotations,SpvOpDecorate,{texture,SpvDecorationDescriptorSet,set});
   emit(annotations,SpvOpDecorate,{texture,SpvDecorationBinding,binding});
   emit(declarations,SpvOpVariable,{variables.at(mainTex)[1],texture,SpvStorageClassUniformConstant});
   emit(sampling,SpvOpLoad,{imageType,image,texture});
   const auto uv=instructions[sample][4];
   if(constOffset){
    emit(sampling,SpvOpImageSampleImplicitLod,{vec4,pixel,image,uv,SpvImageOperandsConstOffsetMask,constOffset});
   }else{
    emit(sampling,SpvOpImageSampleImplicitLod,{vec4,pixel,image,uv});
   }
   return pixel;
  };
  if(palette){
   uint32_t type=0;
   for(const auto& x:instructions)if(x.is(SpvOpTypeVector,4)&&x[2]==integer&&x[3]==2){type=x[1];break;}
   if(!type){type=id();emit(declarations,SpvOpTypeVector,{type,integer,2});}
   const auto offset=id(),color=id();
   uint32_t vertical=one;
   if(outlineFlipped(effect)){
    for(const auto& [key,value]:constants)if(value[1]==integer&&value[3]==UINT32_MAX){vertical=key;break;}
    if(vertical==one){vertical=id();emit(declarations,SpvOpConstant,{integer,vertical,UINT32_MAX});}
   }
   emit(declarations,SpvOpConstantComposite,{type,offset,one,vertical});
   const auto pixel=sampleTexture(outlineBinding,offset);
   emit(sampling,SpvOpVectorShuffle,{vec3,color,pixel,pixel,0,1,2});
   if(outline.mergedColor){emit(after[outline.at],SpvOpStore,{outline.mergedColor,color});}
   else{replaceAt(outline.at,2,color);}
  }
  if(lighting||cutout){
   const auto pixel=mask?sampleTexture(maskBinding):0;
   const auto structure=id(),blockPointer=id();
   uint32_t vecPointer=0;
   for(const auto& [key,item]:pointers)if(item[2]==SpvStorageClassUniform&&item[3]==vec4){vecPointer=key;break;}
   if(!vecPointer){vecPointer=id();emit(declarations,SpvOpTypePointer,{vecPointer,SpvStorageClassUniform,vec4});}
   emit(annotations,SpvOpDecorate,{structure,SpvDecorationBlock});
   emit(annotations,SpvOpMemberDecorate,{structure,0,SpvDecorationOffset,0});
   emit(annotations,SpvOpMemberDecorate,{structure,1,SpvDecorationOffset,16});
   emit(declarations,SpvOpTypeStruct,{structure,vec4,vec4});
   emit(declarations,SpvOpTypePointer,{blockPointer,SpvStorageClassUniform,structure});
   const auto block=[&](unsigned binding){
    const auto variable=id();
    emit(annotations,SpvOpDecorate,{variable,SpvDecorationDescriptorSet,set});
    emit(annotations,SpvOpDecorate,{variable,SpvDecorationBinding,binding});
    emit(declarations,SpvOpVariable,{blockPointer,variable,SpvStorageClassUniform});
    return variable;
   };
   const auto params=fallback?0:block(paramsBinding);
   const auto ptr=params?id():0,tune=params?id():0;
   if(params){
    emit(sampling,SpvOpAccessChain,{vecPointer,ptr,params,zero});
    emit(sampling,SpvOpLoad,{vec4,tune,ptr});
   }
   uint32_t coverageScale=0,opacity=0;
   const bool covered=lighting&&!layer&&cutout;
   if(hsv||covered){
    const auto hsvPtr=id(),hsvTune=id();
    emit(sampling,SpvOpAccessChain,{vecPointer,hsvPtr,params,one});
    emit(sampling,SpvOpLoad,{vec4,hsvTune,hsvPtr});
    if(hsv){patchHsv(pixel,hsvTune);}
    if(covered){
     opacity=effectiveOpacity(sampling,pixel,tune);
     coverageScale=materialCoverage(sampling,opacity,hsvTune);
    }
   }
   if(lighting&&emission.selected){patchForwardEmission(emission,pixel,tune,coverageScale);}
   uint32_t compositionReady=0;
   if(guardedCoverage){
    const auto flags=block(compositionBinding),flagPtr=id(),flagVec=id();
    // The separate block can be finalized before submission without modifying cached INI parameter data.
    emit(sampling,SpvOpAccessChain,{vecPointer,flagPtr,flags,zero});
    emit(sampling,SpvOpLoad,{vec4,flagVec,flagPtr});
    compositionReady=id();
    emit(sampling,SpvOpCompositeExtract,{floatType,compositionReady,flagVec,0});
   }
   if(cutout){patchCutout(pixel,tune,bool(outline.at),sites,layerOutput,effect==FrontLayer||effect==FrontScalarLayer,
                          compositionReady,coverageRange,fallback);}
   uint32_t delta=0,outputGlow=0;
   if(lighting&&!deferred.empty()){
    // TexFx applies green to the encoded o1.w. Mobile has no separate
    // o4.x, so keep blue in the native linear bloom path. Fractional
    // coverage and transparency layers retain their linear blend units.
    // PC mad_sat saturates two independent outputs. Each can change by
    // at most one unit in either direction. Bound the weighted contribution
    // before folding it into the shared mobile channel, not the INI strength
    // (a faint mask with gain > 1 is valid).
    const auto minusOne=id();
    emit(sampling,SpvOpFNegate,{floatType,minusOne,oneFloat});
    const auto contribution=[&](uint32_t lane){
     const auto value=id(),gain=id(),scaled=id(),bounded=id();
     emit(sampling,SpvOpCompositeExtract,{floatType,value,pixel,lane});
     emit(sampling,SpvOpCompositeExtract,{floatType,gain,tune,lane});
     emit(sampling,SpvOpFMul,{floatType,scaled,value,gain});
     emit(sampling,SpvOpExtInst,{floatType,bounded,glsl,clampOp,scaled,minusOne,oneFloat});
     return bounded;
    };
    const auto glowDelta=contribution(1),bloomDelta=contribution(2);
    const auto combined=id();
    uint32_t linearGlow=glowDelta;
    if(opacity){
     const auto opaque=id();
     outputGlow=id();linearGlow=id();
     emit(sampling,SpvOpFOrdEqual,{boolType,opaque,opacity,zeroFloat});
     emit(sampling,SpvOpSelect,{floatType,outputGlow,opaque,glowDelta,zeroFloat});
     emit(sampling,SpvOpSelect,{floatType,linearGlow,opaque,zeroFloat,glowDelta});
    }
    emit(sampling,SpvOpFAdd,{floatType,combined,linearGlow,bloomDelta});
    const auto visible=applyCoverage(sampling,combined,coverageScale);
    delta=id();
    emit(sampling,SpvOpFMul,{floatType,delta,visible,normalization});
   }
   for(const auto& site:deferred)if(lighting){
    const auto clamp=site.clamp,store=site.save;
    const auto sum=id(),clamped=id();
    const auto& original=instructions[clamp];
    emit(after[clamp],SpvOpFAdd,{floatType,sum,original[2],delta});
    emit(after[clamp],SpvOpExtInst,{floatType,clamped,glsl,clampOp,sum,original[6],original[7]});
    replaceAt(store,2,clamped);
    if(outputGlow){
     const auto lit=id(),saturated=id();
     emit(after[site.root],SpvOpFAdd,{floatType,lit,instructions[site.root][2],outputGlow});
     emit(after[site.root],SpvOpExtInst,{floatType,saturated,glsl,clampOp,lit,original[6],original[7]});
     replaceAt(site.write,2,saturated);
    }
   }
  }
  auto code=rewrite(annotations,declarations,functions,after,replace,layerOutput);
  if(channels){*channels=lighting&&emission.selected?emissiveChannel:0;}
  if(channels&&lighting&&!deferred.empty()){*channels=emissiveChannel|bloomChannel;}
  if(channels&&hsv){*channels|=hsvChannel;}
  if(channels&&cutout){*channels|=cutoutChannel;}
  return code;
 }
};

// Only called for the already verified skin kernel. Retain its arithmetic and
// count guards verbatim. A vertex can feed both outputs only if all 18 source
// words match at GPU execution time, including normal, tangent and Blend.
inline std::vector<uint32_t> pairedSkin(const std::vector<uint32_t>& code,bool compact=false){
 Module m(code,"main",SpvExecutionModelGLCompute);
 const auto& ops=m.instructions;
 const auto check=[](bool ok){if(!ok)throw std::runtime_error("蒙皮输入、输出或控制流无法验证");};
 const auto id=[&](){return m.bounds++;};
 const auto emit=Patch::emit;
 std::map<uint32_t,uint32_t> sets,slots,types,constants,rebase;
 uint32_t invocation=0,word=0,boolean=0,none=0;
 bool local=false;
 for(size_t i=0;i<m.function;++i){
  const auto& x=ops[i];
  if(x.is(SpvOpExecutionMode,6)&&x[1]==m.main&&x[2]==SpvExecutionModeLocalSize)
   local=x[3]==64&&x[4]==1&&x[5]==1;
  if(x.is(SpvOpTypeBool,2))boolean=x[1];
  if(x.is(SpvOpTypeVoid,2))none=x[1];
  if(x.is(SpvOpTypeInt,4)&&x[2]==32&&!x[3])word=x[1];
  if(x.is(SpvOpConstant,4))constants[x[2]]=x[3];
  if(x.is(SpvOpVariable,4))types[x[2]]=x[1];
  if(!x.is(SpvOpDecorate,4))continue;
  if(x[2]==SpvDecorationDescriptorSet)sets[x[1]]=x[3];
  if(x[2]==SpvDecorationBinding)slots[x[1]]=x[3];
  if(x[2]==SpvDecorationBuiltIn&&x[3]==SpvBuiltInGlobalInvocationId)invocation=x[1];
 }
 check(m.entries==1&&local&&invocation&&word&&boolean&&none&&sets.size()==5&&slots.size()==5);
 std::vector<uint32_t> annotations,declarations,clone;
 uint32_t position=0,blend=0,palette=0,out=0,count=0;
 for(auto [var,set]:sets){
  const auto slot=slots.at(var);
  check(set==0?slot<4:set==1&&slot==0);
  if(set==1)count=var;
  else if(slot==0)position=var;
  else if(slot==1)blend=var;
  else if(slot==2){palette=var;continue;} // both use the original matrix view
  else out=var;
  const auto copy=id();rebase[var]=copy;
  emit(annotations,SpvOpDecorate,{copy,SpvDecorationDescriptorSet,set+2});
  emit(annotations,SpvOpDecorate,{copy,SpvDecorationBinding,slot});
  if(compact&&set==1){
   // Only the private set 3 changes. The stock set 1 and unsplit shader
   // still take their original one-word count.
   const auto block=id(),pointer=id();
   emit(annotations,SpvOpDecorate,{block,SpvDecorationBlock});
   for(uint32_t member=0;member<3;member++)
    emit(annotations,SpvOpMemberDecorate,{block,member,SpvDecorationOffset,member*4});
   emit(declarations,SpvOpTypeStruct,{block,word,word,word});
   emit(declarations,SpvOpTypePointer,{pointer,SpvStorageClassUniform,block});
   emit(declarations,SpvOpVariable,{pointer,copy,SpvStorageClassUniform});
  }else emit(declarations,SpvOpVariable,{types.at(var),copy,SpvStorageClassUniform});
 }
 check(position&&blend&&palette&&out&&count);
 // Clone the straight-line body for unmatched vertices. Only function-local
 // IDs are renamed. Shuffle masks, extraction indices and control flags are literals.
 std::set<uint32_t> axis,indices;
 std::map<uint32_t,Instruction> access;
 std::map<std::pair<uint32_t,uint32_t>,std::pair<Instruction,uint32_t>> inputs,outputs;
 uint32_t index=0,countPtr=0,zero=0,limit=0;
 size_t early=0,last=0,guard=0;
 for(size_t i=m.function;i<ops.size();++i){
  const auto& x=ops[i];uint32_t result=0;
  switch(SpvOp(x[0]&65535)){
   case SpvOpFunction:check(i==m.function&&x[2]==m.main&&x[1]==none);result=x[2];break;
   case SpvOpFunctionEnd:check(i+1==ops.size());break;
   case SpvOpLabel:result=x[1];break;
   case SpvOpBranchConditional:check(x.length==4&&!early);break;
   case SpvOpSelectionMerge:check(x.length==3);break;
   case SpvOpReturn:check(!last);if(!early)early=i;else last=i;break;
   case SpvOpAccessChain:
    access.emplace(x[2],x);result=x[2];
    if(x[3]==invocation){check(x.length==5&&!constants.at(x[4]));axis.insert(x[2]);}
    if(x[3]==count){check(x.length==5&&!constants.at(x[4]));countPtr=x[1];zero=x[4];}
    break;
   case SpvOpLoad:{
    check(x.length==4);result=x[2];
    if(axis.count(x[3])){indices.insert(result);if(!index)index=result;}
    const auto at=access.find(x[3]);
    if(at!=access.end()){
     const auto& a=at->second;
     if(a[3]==count)limit=result;
     if(a[3]==position||a[3]==blend){
      check(early&&x[1]==word&&a.length==8&&indices.count(a[5])&&!constants.at(a[4])&&!constants.at(a[6]));
      const auto field=constants.at(a[7]);check(field<(a[3]==position?10u:8u));
      inputs.emplace(std::make_pair(a[3],field),std::make_pair(a,result));
     }
    }
    break;
   }
   case SpvOpStore:{
    check(x.length==3);
    const auto at=access.find(x[1]);
    if(at!=access.end()&&at->second[3]==out){
     const auto& a=at->second;
     check(early&&a.length==8&&indices.count(a[5])&&!constants.at(a[4])&&!constants.at(a[6])&&constants.at(a[7])<10);
     outputs.emplace(std::make_pair(out,constants.at(a[7])),std::make_pair(a,x[2]));
    }
    break;
   }
   case SpvOpUGreaterThanEqual:check(!guard&&x[3]==index&&x[4]==limit);guard=i;result=x[2];break;
   case SpvOpBitcast:case SpvOpCompositeConstruct:case SpvOpCompositeExtract:case SpvOpVectorShuffle:
   case SpvOpFAdd:case SpvOpFMul:case SpvOpDot:result=x[2];break;
   default:check(false);
  }
  if(result)rebase.emplace(result,id());
 }
 check(index&&limit&&countPtr&&zero&&guard&&early&&last&&inputs.size()==18&&outputs.size()==10);
 // Compact invocation x refers to x in the first span and x + gap in
 // the second. The original count checks use logical x. Rebase only the
 // MOD's Position, Blend and Output accesses, never the palette or game.
 uint32_t leftMember=0,gapMember=0;
 if(compact){
  leftMember=id();gapMember=id();
  emit(declarations,SpvOpConstant,{word,leftMember,1});
  emit(declarations,SpvOpConstant,{word,gapMember,2});
 }
 const auto physical=[&](std::vector<uint32_t>& dst,uint32_t logical){
  if(!compact)return logical;
  const auto member=[&](uint32_t n){
   const auto pointer=id(),value=id();
   emit(dst,SpvOpAccessChain,{countPtr,pointer,rebase.at(count),n});
   emit(dst,SpvOpLoad,{word,value,pointer});
   return value;
  };
  const auto left=member(leftMember),gap=member(gapMember);
  const auto first=id(),right=id(),translated=id();
  emit(dst,SpvOpULessThan,{boolean,first,logical,left});
  emit(dst,SpvOpIAdd,{word,right,logical,gap});
  emit(dst,SpvOpSelect,{word,translated,first,logical,right});
  return translated;
 };
 uint32_t mapped=0;
 for(size_t i=m.function;i<ops.size();++i){
  const auto& x=ops[i];const auto op=SpvOp(x[0]&65535);
  const bool stream=compact&&op==SpvOpAccessChain&&(x[3]==position||x[3]==blend||x[3]==out);
  if(stream)check(mapped&&x.length==8&&indices.count(x[5]));
  clone.push_back(x[0]);
  for(unsigned j=1;j<x.length;++j){
   if(stream&&j==5){clone.push_back(mapped);continue;}
   const bool literal=(op==SpvOpVectorShuffle&&j>=5)||(op==SpvOpCompositeExtract&&j>=4)||
                      (op==SpvOpFunction&&j==3)||(op==SpvOpSelectionMerge&&j==2);
   const auto at=rebase.find(x[j]);clone.push_back(!literal&&at!=rebase.end()?at->second:x[j]);
  }
  if(i==guard)mapped=physical(clone,rebase.at(index));
 }
 Module::Insertions after;
 // A larger MOD can introduce workgroups the original dispatch never had.
 // The descriptor length is an independent upper bound on all native streams.
 const auto capacity=id(),shorter=id(),bounded=id();
 emit(after[guard-1],SpvOpArrayLength,{word,capacity,position,0});
 emit(after[guard-1],SpvOpULessThan,{boolean,shorter,limit,capacity});
 emit(after[guard-1],SpvOpSelect,{word,bounded,shorter,limit,capacity});
 // An invocation beyond the original count can still be inside the MOD.
 emit(after[early-1],SpvOpFunctionCall,{none,id(),rebase.at(m.main)});
 auto& body=after[last-1];
 const auto ptr=id(),size=id(),inside=id(),compare=id(),done=id();
 emit(body,SpvOpAccessChain,{countPtr,ptr,rebase.at(count),zero});
 emit(body,SpvOpLoad,{word,size,ptr});
 emit(body,SpvOpULessThan,{boolean,inside,index,size});
 emit(body,SpvOpSelectionMerge,{done,0});
 emit(body,SpvOpBranchConditional,{inside,compare,done});
 emit(body,SpvOpLabel,{compare});
 const auto modIndex=physical(body,index);
 const auto address=[&](const Instruction& a){
  const auto p=id();
  emit(body,SpvOpAccessChain,{a[1],p,rebase.at(a[3]),a[4],modIndex,a[6],a[7]});
  return p;
 };
 uint32_t same=0;
 for(const auto& pair:inputs){
  const auto& [a,value]=pair.second;
  const auto loaded=id(),equal=id();
  emit(body,SpvOpLoad,{word,loaded,address(a)});
  emit(body,SpvOpIEqual,{boolean,equal,value,loaded});
  if(same){const auto both=id();emit(body,SpvOpLogicalAnd,{boolean,both,same,equal});same=both;}
  else same=equal;
 }
 const auto copy=id(),different=id(),join=id();
 emit(body,SpvOpSelectionMerge,{join,0});
 emit(body,SpvOpBranchConditional,{same,copy,different});
 emit(body,SpvOpLabel,{copy});
 for(const auto& pair:outputs)emit(body,SpvOpStore,{address(pair.second.first),pair.second.second});
 emit(body,SpvOpBranch,{join});
 emit(body,SpvOpLabel,{different});
 emit(body,SpvOpFunctionCall,{none,id(),rebase.at(m.main)});
 emit(body,SpvOpBranch,{join});
 emit(body,SpvOpLabel,{join});
 emit(body,SpvOpBranch,{done});
 emit(body,SpvOpLabel,{done});
 return m.rewrite(annotations,declarations,clone,after,{{{guard,4},bounded}});
}
} // namespace ms::vkshader::regex
