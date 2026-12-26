// The one-instruction redirect of vk_hook.cpp, checked as bytes and on ARM64 with private test functions:
// a [bti c] + b stub keeps its landing pad, its b goes to our page, our page goes on to the hook and back to the target;
// both entries are ready before either stub is written.
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>
static int patches=0,failPatchAt=-1;
extern "C" int DobbyCodePatch(void* address,uint8_t* buffer,uint32_t size){
 if(patches==failPatchAt)return -7;
 std::memcpy(address,buffer,size);patches++;return 0;
}
#include "../app/src/main/cpp/vk_hook.cpp"
#include "../app/src/main/cpp/logfmt.hpp"
#include <cassert>
#include <iostream>
static uintptr_t target(uint32_t w,uintptr_t at){int64_t imm=int64_t(w&0x03FFFFFFu);if(imm&0x02000000)imm-=0x04000000;return uintptr_t(int64_t(at)+imm*4);}
#ifdef GIBOX_VK_TINT
template<class H>static H fake(uintptr_t id){return reinterpret_cast<H>(id);}
static void blendOrderTrial(){
 migoto::Section section;
 for(const auto& line:std::vector<std::pair<std::string,std::string>>{
    {"blend","ADD BLEND_FACTOR INV_BLEND_FACTOR"},{"blend_factor[0]","0.42"},
    {"blend_factor[1]","0.42"},{"blend_factor[2]","0.42"},{"blend_factor[3]","1"}}){
  section.lines.push_back({line.first,line.second,"","","",0,true});
 }
 customShader::Shader shader;
 shader.state=customShader::parseState(section);
 assert(constantSourceOver(shader));
 shader.state.depthTouched=true;assert(!constantSourceOver(shader));
 shader.state.depthTouched=false;shader.state.blendFactors[0]=1.f;assert(!constantSourceOver(shader));
 const auto device=fake<VkDevice>(75201);
 const auto cmd=fake<VkCommandBuffer>(75202);
 auto& state=tintState();auto& dev=state.devices[device];
 auto& bind=state.commands.try_emplace(cmd,device,TintCmd{}).first->second.second;
 auto& tracker=T();
 const uint64_t sets[2]{75203,75204};
 tracker.descriptorLayout(75205,{},{{0,1}});
 tracker.descriptorLayout(75206,{{0,0},{3,0}},{{0,1},{3,1}});
 tracker.descriptorAllocated(sets[0],75207,75205);tracker.descriptorAllocated(sets[1],75207,75206);
 auto uniforms=[&](uint32_t first){
  const uint32_t values[2]{first,first+256};
  tracker.bindDescriptors(gpuHandle(cmd),false,75208,0,sets,2,values,2);
 };
 const auto old=gpuCmdDrawIndexedIndirect.exchange(+[](VkCommandBuffer,VkBuffer,VkDeviceSize,uint32_t,uint32_t){});
 TintDraw plan;plan.layout=fake<VkPipelineLayout>(75208);
 plan.original=fake<VkDescriptorSet>(sets[0]);plan.originalPipeline=fake<VkPipeline>(75209);
 plan.newVertex[0]=fake<VkBuffer>(75210);plan.newIndex=fake<VkBuffer>(75211);
 plan.bindings=1;plan.skinUse={71,11};bind.vertex[0]=fake<VkBuffer>(75212);
 auto& recipe=dev.shaders.originals[plan.originalPipeline];
 recipe=std::make_shared<customShader::Graphics>();
 auto layout=std::make_shared<customShader::PipelineLayout>();layout->sets.resize(2);
 recipe->layout=layout;recipe->blends.resize(1);recipe->depthPresent=true;
 recipe->depth.depthTestEnable=recipe->depth.depthWriteEnable=VK_TRUE;recipe->readOnlySceneShaders=true;
 auto& pass=plan.draws.emplace_back();pass.range.count=12;pass.range.start=7;
 const auto blend=fake<VkPipeline>(75213);
 std::array<SkinGateSlot,16> args{};
 auto page=std::make_shared<SkinGatePage>();page->gpu.buffer=fake<VkBuffer>(75214);page->mapped=args.data();
 auto& recording=bind.skinGates;
 auto reset=[&]{
  args={};recording=std::make_unique<SkinGateRecording>();recording->catalog=dev.skinVersion;recording->page=page;
 };
 auto emit=[&](bool outer,bool gated){
  pass.material=fake<VkDescriptorSet>(outer?75215:75216);
  plan.constantBlend=outer;pass.shader.pipeline=outer?blend:VkPipeline{};
  uniforms(outer?512:2048);
  if(gated){
   auto& gate=recording->gates.emplace_back();
   gate.first=recording->entries;gate.instances={1,1};gate.revision=71;
   args[gate.first]={3,1,0,0,0};args[gate.first+1]={12,0,7,0,0};
   plan.gateBuffer=page->gpu.buffer;plan.gateOffset=gate.first*sizeof(SkinGateSlot);recording->entries+=2;
  }
  return planBlendOrder(cmd,plan,{15,outer?3u:1u},std::exchange(adjacentBlend,0));
 };
 reset();
 assert(emit(true,false).indirect&&args[0][1]==1);
 auto replay=emit(false,false);
 assert(replay.replay==blend&&replay.before.offsets[0]==512&&replay.after.offsets[0]==2048);
 assert(replay.before.offsets[1]==768&&replay.after.offsets[1]==2304);
 assert(args[0][1]==0&&args[1]==(SkinGateSlot{12,1,7,0,0}));
 reset();emit(true,false);plan.newOffsets[0]=4;
 assert(!emit(false,false).replay&&args[0][1]==1);plan.newOffsets[0]=0;
 reset();emit(true,false);tracker.descriptorAllocated(sets[1],75207,75206);
 assert(!emit(false,false).replay&&args[0][1]==1);
 reset();emit(true,false);pass.writesStorage=true;
 assert(!emit(false,false).replay&&args[0][1]==1);pass.writesStorage=false;
 reset();emit(true,true);assert(emit(false,true).replay==blend&&recording->pairs.size()==1);
 for(unsigned mask=0;mask<4;++mask){
  applySkinGate(*page,recording->gates[0],mask&1);applySkinGate(*page,recording->gates[1],mask&2);
  resolveBlendPairs(*recording);
  assert(args[0][1]==!(mask&1)&&args[2][1]==!(mask&2)&&args[3][1]==bool(mask&2));
  assert(args[1][1]==(mask==1)&&args[4][1]==(mask==3));
 }
 recording->gates[1].revision++;resolveBlendPairs(*recording);
 assert(args[1][1]&&!args[4][1]);
 restoreSkinGate(cmd);assert(args[0][1]&&args[2][1]&&!args[1][1]&&!args[3][1]&&!args[4][1]);
 tracker.descriptorPoolReset(75207);tracker.descriptorLayoutDestroyed(75205);tracker.descriptorLayoutDestroyed(75206);
 state.commands.erase(cmd);state.devices.erase(device);gpuCmdDrawIndexedIndirect=old;
 std::cout<<"Vulkan translucent siblings: PASS (dynamic offsets, geometry, descriptor generation, storage, pose gates and fallback)\n";
}
#ifdef GIBOX_VK_SPIRV_VALIDATION
static void proceduralPanelTrial(){
 spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_1);
 auto vs=std::make_shared<customShader::Stage>();
 const std::string code=R"spv(
OpCapability Shader
OpCapability Sampled1D
OpMemoryModel Logical GLSL450
OpEntryPoint Vertex %main "main" %index %pos
OpDecorate %index BuiltIn VertexIndex
OpDecorate %pos BuiltIn Position
OpDecorate %ini DescriptorSet 0
OpDecorate %ini Binding 120
%void = OpTypeVoid
%fn = OpTypeFunction %void
%i = OpTypeInt 32 1
%f = OpTypeFloat 32
%v2 = OpTypeVector %f 2
%v4 = OpTypeVector %f 4
%img = OpTypeImage %f 1D 0 0 0 1 Unknown
%pi = OpTypePointer UniformConstant %img
%in = OpTypePointer Input %i
%out = OpTypePointer Output %v4
%ini = OpVariable %pi UniformConstant
%index = OpVariable %in Input
%pos = OpVariable %out Output
%zero = OpConstant %i 0
%one = OpConstant %i 1
%row = OpConstant %i 37
%z = OpConstant %f 0
%w = OpConstant %f 1
%main = OpFunction %void None %fn
%entry = OpLabel
%id = OpLoad %i %index
%u = OpBitwiseAnd %i %id %one
%v = OpShiftRightLogical %i %id %one
%x = OpConvertSToF %f %u
%y = OpConvertSToF %f %v
%uv = OpCompositeConstruct %v2 %x %y
%tex = OpLoad %img %ini
%rect = OpImageFetch %v4 %tex %row Lod %zero
%size = OpVectorShuffle %v2 %rect %rect 0 1
%offset = OpVectorShuffle %v2 %rect %rect 2 3
%scaled = OpFMul %v2 %size %uv
%screen = OpFAdd %v2 %scaled %offset
%clip = OpCompositeConstruct %v4 %screen %z %w
OpStore %pos %clip
OpReturn
OpFunctionEnd
)spv";
 assert(tools.Assemble(code,&vs->code)&&tools.Validate(vs->code));
 vs->bindings=customShader::reflect(vs->code,"main",VK_SHADER_STAGE_VERTEX_BIT);
 assert(!customShader::quadParameterRow(*vs));
 vs->positiveViewport=true;vs->quadRow=customShader::quadParameterRow(*vs);
 assert(vs->quadRow==37);
 auto shader=std::make_shared<customShader::Shader>();shader->vertex=vs;
 const auto id=unsigned(sharedImages.size());
 SkinImage tex;tex.ref.w=600;tex.ref.h=900;sharedImages.push_back(tex);
 PresentAssets assets{nullptr,[&](const auto&){return shader;},[&](const auto&){return std::optional<unsigned>(id);}};
 migoto::IssuedDraw draw;draw.kind="draw";draw.args={4,0};draw.shaderStack={"layer"};
 draw.shaderParams={{{37,'x'},.30f},{{37,'y'},.80f},{{37,'z'},.02f},{{37,'w'},.10f}};
 migoto::DrawResult original;original.draws.push_back(draw);
 draw.bindings["ps-t7"]=migoto::Ref::mod("labels");original.draws.push_back(draw);
 draw.shaderParams[{37,'y'}]=.02f;draw.shaderParams[{37,'w'}]=.72f;
 draw.bindings["ps-t7"]=migoto::Ref{migoto::Ref::Null,0,{}};original.draws.push_back(draw);
 for(auto width:{1920u,2376u,2560u}){
  auto plan=original;std::vector<ms::UiRect> areas;
  const auto fit=fitPresentQuads(plan,assets,{width,1080},areas);
  assert(fit&&areas.size()==3);
  const auto& rect=areas.front();
  assert(std::abs((rect.right-rect.left)*width/((rect.bottom-rect.top)*1080)-2.f/3)<.002f);
  ms::UiInput touch;touch.window(width,1080);ms::UiInput::Layout layout;
  touch.position(layout);touch.captureIfCurrent(layout,areas);
  assert(!touch.motion(0,0,width*.75f,600,false,false,true));
  assert(touch.motion(0,0,(rect.left+.8f*(rect.right-rect.left))*width,1080*.73f,false,false,true));
  migoto::Engine engine;
  engine.load({{"",R"ini(
[Constants]
global $pressed = 0
global $position = 0
[KeyDrag]
key = VK_LBUTTON
type = hold
$pressed = 1
[Present]
if $pressed && cursor_y > 0.7
 $position = (cursor_x - 0.02) / 0.30
endif
)ini"}},true);
  engine.start();assert(engine.usesPointerButtons());
  uint64_t seen=0;
  auto frame=[&](double time){
   auto input=touch.frame(seen);
   input.pointer.apply(engine,width,1080);fit->inverse(engine);
   input.dispatch(engine);engine.frame(time);
  };
  touch.key(1,true);frame(1);frame(2);
  assert(std::abs(engine.globals.at("$position").value-.8f)<1e-5f);
  assert(engine.host.at("res_width")==width);
  touch.key(1,false);frame(3);
  assert(!engine.globals.at("$pressed").value);
  assert(std::abs(engine.host.at("cursor_x")-.26f)<1e-5f);
  assert(std::abs(engine.host.at("cursor_y")-.73f)<1e-5f);
 }
 std::vector<ms::UiRect> areas;
 original.draws.erase(original.draws.begin());
 assert(!fitPresentQuads(original,assets,{1920,1080},areas)&&areas.empty());
 sharedImages.pop_back();
 std::cout<<"Vulkan procedural panel: PASS (reflected row, aspect, inverse slider input, outside passthrough)\n";
}
static void imageArgumentTrial(){
 spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_1);
 const std::string source=R"spv(
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint Fragment %main "main" %out
OpExecutionMode %main OriginUpperLeft
OpDecorate %out Location 0
OpDecorate %a DescriptorSet 0
OpDecorate %a Binding 3
OpDecorate %b DescriptorSet 0
OpDecorate %b Binding 9
%void = OpTypeVoid
%float = OpTypeFloat 32
%int = OpTypeInt 32 1
%coord = OpTypeVector %int 2
%vec = OpTypeVector %float 4
%img = OpTypeImage %float 2D 0 0 0 1 Unknown
%fn = OpTypeFunction %void
%helper = OpTypeFunction %vec %img
%ptr = OpTypePointer UniformConstant %img
%output = OpTypePointer Output %vec
%local = OpTypePointer Function %vec
%zero = OpConstant %int 0
%uv = OpConstantComposite %coord %zero %zero
%a = OpVariable %ptr UniformConstant
%b = OpVariable %ptr UniformConstant
%out = OpVariable %output Output
%main = OpFunction %void None %fn
%entry = OpLabel
%x = OpLoad %img %a
%y = OpLoad %img %b
%first = OpFunctionCall %vec %wrap %x
%second = OpFunctionCall %vec %wrap %y
%sum = OpFAdd %vec %first %second
OpStore %out %sum
OpReturn
OpFunctionEnd
%wrap = OpFunction %vec None %helper
%arg = OpFunctionParameter %img
%wrapper = OpLabel
%alias = OpCopyObject %img %arg
%result = OpFunctionCall %vec %fetch %alias
OpReturnValue %result
OpFunctionEnd
%fetch = OpFunction %vec None %helper
%texture = OpFunctionParameter %img
%read = OpLabel
%temp = OpVariable %local Function
%copy = OpCopyObject %img %texture
%pixel = OpImageFetch %vec %copy %uv Lod %zero
OpStore %temp %pixel
OpReturnValue %pixel
OpFunctionEnd
)spv";
 std::vector<uint32_t> code;
 assert(tools.Assemble(source,&code)&&tools.Validate(code));
 const auto raw=code;
 constexpr auto stage=VK_SHADER_STAGE_FRAGMENT_BIT;
 customShader::normalizeShaderArguments(code,stage);
 assert(code!=raw&&tools.Validate(code));
 const auto iface=customShader::reflect(code,"main",stage);
 assert(iface.resources.size()==2&&iface.resources.count({0,3})&&iface.resources.count({0,9}));
 const auto normalized=code;
 customShader::normalizeShaderArguments(code,stage);assert(normalized==code);
 auto unknown=source;
 unknown.replace(unknown.find("OpLoad %img %a"),std::strlen("OpLoad %img %a"),"OpUndef %img");
 assert(tools.Assemble(unknown,&code));
 bool rejected=false;
 try{customShader::normalizeShaderArguments(code,stage);}catch(const std::runtime_error&){rejected=true;}
 assert(rejected);
 std::cout<<"Vulkan image parameters: PASS (multiple sources, forwarded arguments, reflection, unknown origin)\n";
}
static void publicShaderProofTrial(){
 using namespace ms::vkshader::evidence;
 spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_1);
 const std::string shader=R"spv(
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint Fragment %main "main" %out
OpExecutionMode %main OriginUpperLeft
OpDecorate %out Location 0
OpDecorate %tex DescriptorSet 2
OpDecorate %tex Binding 9
%void = OpTypeVoid
%float = OpTypeFloat 32
%int = OpTypeInt 32 0
%uv = OpTypeVector %float 2
%vec = OpTypeVector %float 4
%img = OpTypeImage %float 2D 0 0 0 1 Unknown
%sampler = OpTypeSampledImage %img
%two = OpConstant %int 2
%one = OpConstant %int 1
%arr = OpTypeArray %sampler %two
%ptr = OpTypePointer UniformConstant %arr
%elem = OpTypePointer UniformConstant %sampler
%result = OpTypePointer Output %vec
%fn = OpTypeFunction %void
%zero = OpConstant %float 0
%null = OpConstantNull %vec
%coord = OpConstantComposite %uv %zero %zero
%tex = OpVariable %ptr UniformConstant
%out = OpVariable %result Output
%main = OpFunction %void None %fn
%entry = OpLabel
%address = OpAccessChain %elem %tex %one
%t = OpLoad %sampler %address
%read = OpImageSampleImplicitLod %vec %t %coord
OpStore %out %read
OpReturn
OpFunctionEnd
)spv";
 std::vector<uint32_t> code;
 auto verify=[&](const std::string& text){
  assert(tools.Assemble(text,&code)&&tools.Validate(code));
  const auto bytes=uint32_t(code.size()*4);
  const auto id=ms::vkcap::crc32c(0,code.data(),bytes);
  Fragment route;
  route.module={id,ms::crc32(reinterpret_cast<const uint8_t*>(code.data()),bytes),bytes,"main"};
  route.textures.push_back({"ps-t0",{ResourceKind::Texture,2,9,1}});
  assert(!verified(route,code,"other",id));
  assert(!verified(route,code,"main",id+1));
  route.textures[0].slot.element=0;
  assert(!verified(route,code,"main",id));
  route.textures[0].slot.element=1;
  ++route.module.crc32;
  assert(!verified(route,code,"main",id));
  --route.module.crc32;
  return verified(route,code,"main",id);
 };
 assert(verify(shader));
 auto spilled=shader;
 spilled.insert(spilled.find("%main = OpFunction"),"%tmptr = OpTypePointer Private %vec\n%tmp = OpVariable %tmptr Private\n");
 spilled.replace(spilled.find("OpStore %out %read"),strlen("OpStore %out %read"),
  "OpStore %tmp %read\n%reload = OpLoad %vec %tmp\nOpStore %out %reload");
 assert(verify(spilled));
 auto overwritten=spilled;
 overwritten.insert(overwritten.find("%reload ="),"OpStore %tmp %null\n");
 assert(!verify(overwritten));
 auto split=spilled;
 split.insert(split.find("%main = OpFunction"),"%bool = OpTypeBool\n");
 split.insert(split.find("%reload ="),
  "%lane = OpCompositeExtract %float %read 0\n%cmp = OpFOrdGreaterThan %bool %lane %zero\n"
  "OpSelectionMerge %merge None\nOpBranchConditional %cmp %yes %merge\n"
  "%yes = OpLabel\nOpStore %tmp %read\nOpBranch %merge\n%merge = OpLabel\n");
 assert(verify(split));
 split.replace(split.find("%read",split.find("%yes = OpLabel")),5,"%null");
 assert(!verify(split));
 auto unused=shader;
 unused.replace(unused.rfind("%read"),5,"%null");
 assert(!verify(unused));
 std::cout<<"Public shader evidence: PASS (entry, digest, descriptor array element, sampled color dataflow)\n";
}
static void vertexRegexModuleTrial(){
 using namespace ms::vkshader::regex;
 spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_1);
 std::vector<uint32_t> code;
 assert(tools.Assemble(R"spv(
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint Vertex %main "main" %position
OpDecorate %position BuiltIn Position
%void = OpTypeVoid
%float = OpTypeFloat 32
%vec = OpTypeVector %float 4
%type = OpTypePointer Output %vec
%fn = OpTypeFunction %void
%zero = OpConstant %float 0
%one = OpConstant %float 1
%original = OpConstantComposite %vec %zero %zero %zero %one
%modified = OpConstantComposite %vec %one %zero %zero %one
%position = OpVariable %type Output
%main = OpFunction %void None %fn
%entry = OpLabel
%dest = OpCopyObject %type %position
OpBranch %write
%write = OpLabel
OpStore %dest %original
OpReturn
OpFunctionEnd
)spv",&code)&&tools.Validate(code));
 Module module(code,"main",SpvExecutionModelVertex);
 const auto stores=module.builtinStores(SpvBuiltInPosition);
 assert(stores.size()==1&&module.builtinStores(SpvBuiltInPointSize).empty());
 const auto from=module.instructions[stores.front()][2];
 const auto replacement=std::find_if(module.instructions.begin(),module.instructions.end(),[&](const auto& op){
  return op.is(SpvOpConstantComposite,7)&&op[2]!=from;
 });
 assert(replacement!=module.instructions.end());
 const auto patched=module.rewrite({},{},{},{},{{{stores.front(),2},(*replacement)[2]}});
 const Module rebuilt(patched,"main",SpvExecutionModelVertex);
 assert(rebuilt.instructions[rebuilt.builtinStores(SpvBuiltInPosition).front()][2]!=from&&tools.Validate(patched));
}
static void pointProbeVertexTrial(){
 spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_1);
 const std::string vertex=R"spv(
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint Vertex %main "main" %out
OpDecorate %block Block
OpMemberDecorate %block 0 BuiltIn Position
%void = OpTypeVoid
%fn = OpTypeFunction %void
%float = OpTypeFloat 32
%vec = OpTypeVector %float 4
%block = OpTypeStruct %vec
%ptr = OpTypePointer Output %block
%vector = OpTypePointer Output %vec
%scalar = OpTypePointer Output %float
%uint = OpTypeInt 32 0
%zero = OpConstant %uint 0
%one = OpConstant %uint 1
%y = OpConstant %float 0.375
%w = OpConstant %float 1
%clip = OpConstantComposite %vec %w %y %w %w
%out = OpVariable %ptr Output
%main = OpFunction %void None %fn
%entry = OpLabel
%position = OpAccessChain %vector %out %zero
OpStore %position %clip
%src = OpAccessChain %scalar %out %zero %one
%read = OpLoad %float %src
%negated = OpFNegate %float %read
%dst = OpAccessChain %scalar %out %zero %one
OpStore %dst %negated
OpReturn
OpFunctionEnd
)spv";
 auto assemble=[&](const std::string& text){
  std::vector<uint32_t> code;
  assert(tools.Assemble(text,&code)&&tools.Validate(code));
  return code;
 };
 const auto native=assemble(vertex);
 auto expected=vertex;
 expected.replace(expected.rfind("%negated"),8,"%read");
 const auto probe=customShader::pointProbeVertex(native,"main");
 assert(probe==assemble(expected)&&native==assemble(vertex));
 assert(customShader::pointProbeVertex(probe,"main").empty());
 auto other=vertex;
 other.replace(other.find("BuiltIn Position"),16,"Location 0");
 assert(customShader::pointProbeVertex(assemble(other),"main").empty());
 auto x=vertex;
 x.replace(x.rfind("%one"),4,"%zero");
 assert(customShader::pointProbeVertex(assemble(x),"main").empty());
 x.replace(x.rfind("%one"),4,"%zero");
 assert(customShader::pointProbeVertex(assemble(x),"main").empty());
 std::cout<<"Vulkan point probe VS: PASS (clip Y restored, unrelated outputs and axes preserved)\n";
}
static void materialCutoutTrial(){
 using namespace customShader::regex;
 const std::string fragment=R"spv(
OpCapability Shader
%glsl = OpExtInstImport "GLSL.std.450"
OpMemoryModel Logical GLSL450
OpEntryPoint Fragment %main "main" %uv %output
OpExecutionMode %main OriginUpperLeft
OpName %texture "_MainTex"
OpMemberName %material 0 "_MainTexAlphaUse"
OpMemberName %material 1 "_MainTexAlphaCutoff"
OpMemberName %material 2 "_UseLightMapColorAO"
OpDecorate %uv Location 0
OpDecorate %output Location 0
OpDecorate %texture DescriptorSet 0
OpDecorate %texture Binding 0
OpDecorate %uniform DescriptorSet 1
OpDecorate %uniform Binding 0
OpDecorate %material Block
OpMemberDecorate %material 0 Offset 0
OpMemberDecorate %material 1 Offset 4
OpMemberDecorate %material 2 Offset 8
%void = OpTypeVoid
%fn = OpTypeFunction %void
%bool = OpTypeBool
%float = OpTypeFloat 32
%int = OpTypeInt 32 1
%v2 = OpTypeVector %float 2
%v3 = OpTypeVector %float 3
%v4 = OpTypeVector %float 4
%zero = OpConstant %float 0
%one = OpConstant %float 1
%c0 = OpConstant %int 0
%c1 = OpConstant %int 1
%c2 = OpConstant %int 2
%c3 = OpConstant %int 3
%black = OpConstantComposite %v4 %zero %zero %zero %one
%image = OpTypeImage %float 2D 0 0 0 1 Unknown
%sampled = OpTypeSampledImage %image
%material = OpTypeStruct %float %float %float
%inputPtr = OpTypePointer Input %v2
%outputPtr = OpTypePointer Output %v4
%texturePtr = OpTypePointer UniformConstant %sampled
%materialPtr = OpTypePointer Uniform %material
%uniformFloat = OpTypePointer Uniform %float
%pixelPtr = OpTypePointer Private %v4
%channelPtr = OpTypePointer Private %float
%uv = OpVariable %inputPtr Input
%output = OpVariable %outputPtr Output
%texture = OpVariable %texturePtr UniformConstant
%uniform = OpVariable %materialPtr Uniform
%pixel = OpVariable %pixelPtr Private
%main = OpFunction %void None %fn
%entry = OpLabel
%usePtr = OpAccessChain %uniformFloat %uniform %c0
%use = OpLoad %float %usePtr
%enabled = OpFOrdNotEqual %bool %use %zero
%tex = OpLoad %sampled %texture
%coord = OpLoad %v2 %uv
%sample = OpImageSampleImplicitLod %v4 %tex %coord
OpStore %pixel %sample
%alphaPtr = OpAccessChain %channelPtr %pixel %c3
%alpha = OpLoad %float %alphaPtr
%cutPtr = OpAccessChain %uniformFloat %uniform %c1
%cut = OpLoad %float %cutPtr
%coverage = OpFSub %float %alpha %cut
%low = OpFOrdLessThan %bool %coverage %zero
%hidden = OpLogicalAnd %bool %enabled %low
OpSelectionMerge %visible None
OpBranchConditional %hidden %discard %visible
%discard = OpLabel
OpKill
%visible = OpLabel
%aoPtr = OpAccessChain %uniformFloat %uniform %c2
%ao = OpLoad %float %aoPtr
%color = OpVectorTimesScalar %v4 %sample %ao
OpStore %output %color
OpReturn
OpFunctionEnd
)spv";
 spvtools::SpirvTools validator(SPV_ENV_VULKAN_1_1);
 const auto patch=[&](const std::string& source,unsigned effect,unsigned expected,unsigned location=UINT32_MAX,
                      bool guardedCoverage=false,bool hdr=false){
  std::vector<uint32_t> code;
  assert(validator.Assemble(source,&code)&&validator.Validate(code));
  unsigned channels=0;
  const auto range=guardedCoverage&&layerEffect(effect)?std::pair<float,float>{1.f/255.f,254.f/255.f}:
                                                        std::pair<float,float>{0.f,1.f};
  const auto result=Patch(code,"main").build(effect,2,&channels,hdr,location,guardedCoverage,range);
  assert(channels==expected&&bool(result.size())==bool(expected));
  if(expected){
   const auto fragment=customShader::reflect(result,"main",VK_SHADER_STAGE_FRAGMENT_BIT);
   if(layerEffect(effect)){assert(fragment.output.at({location,0})==VK_FORMAT_R32G32B32A32_SFLOAT);}
   const auto flag=fragment.resources.find({2,compositionBinding});
   assert((flag!=fragment.resources.end())==guardedCoverage);
   if(guardedCoverage){assert(flag->second.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER&&flag->second.bytes==32);}
   if(effect==CompositionFallback){assert(!fragment.resources.count({2,paramsBinding}));}
  }
 };
 patch(fragment,Bloom,cutoutChannel);
 // Native bloom stays linear. Opaque TexFx green is added after encoding.
 auto deferred=fragment;
 deferred.insert(deferred.find("OpExecutionMode")-1," %albedo");
 deferred.insert(deferred.find("OpDecorate"),R"spv(
OpMemberName %material 3 "_EnableEmissionBloom"
OpMemberName %material 4 "_EmissionBloomScale"
OpDecorate %albedo Location 1
OpMemberDecorate %material 3 Offset 12
OpMemberDecorate %material 4 Offset 16
)spv");
 deferred.insert(deferred.find("%inputPtr")-1," %float %float");
 deferred.insert(deferred.find("%main ="),R"spv(
%c4 = OpConstant %int 4
%norm = OpConstant %float 0.05
%packed = OpVariable %pixelPtr Private
%amount = OpVariable %channelPtr Private
%albedo = OpVariable %outputPtr Output
)spv");
 std::string branches=R"spv(
OpStore %packed %sample
%onPtr = OpAccessChain %uniformFloat %uniform %c3
%on = OpLoad %float %onPtr
%active = OpFOrdLessThan %bool %zero %on
OpSelectionMerge %finish None
OpBranchConditional %active %yes %no
%yes = OpLabel
%scalePtr = OpAccessChain %uniformFloat %uniform %c4
%scale = OpLoad %float %scalePtr
)spv";
 for(const bool first:{true,false}){
  if(!first){branches+="%no = OpLabel\n";}
  std::string body=R"spv(
%baseX = OpFMul %float %scale %norm
OpStore %amount %baseX
%valueX = OpLoad %float %amount
%clampX = OpExtInst %float %glsl FClamp %valueX %zero %one
OpStore %amount %clampX
%inputX = OpLoad %float %amount
%encodedX = OpExtInst %float %glsl Sqrt %inputX
%ptrX = OpAccessChain %channelPtr %packed %c3
OpStore %ptrX %encodedX
OpBranch %finish
)spv";
  if(!first){body.replace(body.find("%scale"),6,"%ao");}
  std::replace(body.begin(),body.end(),'X',first?'A':'B');
  branches+=body;
 }
 deferred.insert(deferred.find("OpReturn"),branches+"%finish = OpLabel\n%lit = OpLoad %v4 %packed\nOpStore %albedo %lit\n");
 std::vector<uint32_t> native;
 assert(validator.Assemble(deferred,&native)&&validator.Validate(native));
 for(const unsigned effect:{unsigned(Bloom),unsigned(BackLayer),unsigned(FrontLayer)}){
  unsigned channels=0;
  const auto patched=Patch(native,"main").build(effect,2,&channels,false,3,true,{1.f/255.f,254.f/255.f});
  assert((channels&(emissiveChannel|bloomChannel))==(emissiveChannel|bloomChannel)&&validator.Validate(patched));
  const Patch parsed(patched,"main");
  std::set<uint32_t> normalized;
  unsigned stores=0,encodedAdds=0;
  std::set<uint32_t> roots;
  // Both weighted channels must be bounded separately, including on the
  // transparent passes. Clamping only the final mobile sum loses this.
  uint32_t minusOne=0;
  std::map<uint32_t,uint32_t> lanes,products;
  std::set<uint32_t> bounded;
  for(const auto& op:parsed.instructions){
   if(op.is(SpvOpFNegate,4)&&op[3]==parsed.oneFloat)minusOne=op[2];
   if(op.is(SpvOpCompositeExtract,5))lanes[op[2]]=op[4];
   if(op.is(SpvOpFMul,5)&&lanes.count(op[3])&&lanes.count(op[4])&&lanes.at(op[3])==lanes.at(op[4])){
    products[op[2]]=lanes.at(op[3]);
   }
   if(op.is(SpvOpExtInst,8)&&op[4]==clampOp&&op[6]==minusOne&&op[7]==parsed.oneFloat&&products.count(op[5])){
    bounded.insert(products.at(op[5]));
   }
   if(op.is(SpvOpFMul,5)&&parsed.constant(op[4],0x3d4ccccd,parsed.floatType)){normalized.insert(op[2]);}
   if(op.is(SpvOpFAdd,5)&&normalized.count(op[4])){++stores;}
   if(op.is(SpvOpExtInst,6)&&op[4]==sqrtOp)roots.insert(op[2]);
   if(op.is(SpvOpFAdd,5)&&roots.count(op[3]))++encodedAdds;
  }
  assert(stores==2&&encodedAdds==(effect==Bloom?2u:0u));
  assert(minusOne&&bounded==std::set<uint32_t>({1,2}));
 }
 constexpr unsigned litChannels=emissiveChannel|bloomChannel|hsvChannel|cutoutChannel;
 auto recycled=deferred;
 recycled.insert(recycled.find("%onPtr ="),"%old = OpAccessChain %channelPtr %packed %c3\nOpStore %old %zero\n");
 patch(recycled,Bloom,litChannels);
 recycled.insert(recycled.find("%lit ="),"OpStore %old %zero\n");
 patch(recycled,Bloom,cutoutChannel);
 for(const bool scalar:{false,true}){
  auto packed=deferred;
  packed.insert(packed.find("%main ="),R"spv(
%result = OpVariable %channelPtr Private
%selected = OpVariable %channelPtr Private
%outChannel = OpTypePointer Output %float
)spv");
  for(const char suffix:{'A','B'}){
   const auto first=packed.find(std::string("%ptr")+suffix+" =");
   const auto end=packed.find("OpBranch %finish",first);
   if(scalar)packed.replace(first,end-first,std::string("OpStore %result %encoded")+suffix+"\n");
   else packed.replace(packed.find("%c3",first),3,"%c0");
  }
  auto tail=std::string(R"spv(
OpSelectionMerge %join None
OpBranchConditional %enabled %alternate %regular
%alternate = OpLabel
%other = OpAccessChain %channelPtr %pixel %c1
%special = OpLoad %float %other
OpStore %selected %special
OpBranch %join
%regular = OpLabel
)spv");
  tail+=scalar?"%raw = OpLoad %float %result\n":
                "%lane = OpAccessChain %channelPtr %packed %c0\n%raw = OpLoad %float %lane\n";
  tail+=R"spv(
OpStore %selected %raw
OpBranch %join
%join = OpLabel
%chosen = OpLoad %float %selected
%target = OpAccessChain %outChannel %albedo %c3
OpStore %target %chosen
%partial = OpLoad %v4 %albedo
%merged = OpVectorShuffle %v4 %partial %sample 4 5 6 3
OpStore %albedo %merged
)spv";
  packed.replace(packed.find("%lit ="),packed.find("OpReturn")-packed.find("%lit ="),tail);
  patch(packed,Bloom,litChannels);
  packed.replace(packed.find("4 5 6 3"),7,"4 5 6 7");
  patch(packed,Bloom,cutoutChannel);
 }
 auto forwarded=fragment;
 const std::string load="%tex = OpLoad %sampled %texture";
 forwarded.replace(forwarded.find(load),load.size(),
    "%loaded = OpLoad %sampled %texture\n%tex = OpCopyObject %sampled %loaded");
 patch(forwarded,Bloom,cutoutChannel);
 patch(forwarded,BackLayer,cutoutChannel,3);
 patch(fragment,ScalarCutout,cutoutChannel);
 patch(fragment,Bloom,cutoutChannel,UINT32_MAX,true);
 patch(fragment,ScalarCutout,cutoutChannel,UINT32_MAX,true);
 patch(fragment,CompositionFallback,0);
 patch(fragment,CompositionFallback,cutoutChannel,UINT32_MAX,true);
 patch(fragment,Bloom,0,UINT32_MAX,true,true);
 patch(fragment,BackLayer,cutoutChannel,3,true);
 patch(fragment,FrontScalarLayer,cutoutChannel,3,true);
 patch(fragment,BackLayer,cutoutChannel,3);
 patch(fragment,FrontScalarLayer,cutoutChannel,3);
 patch(fragment,OutlineLayerDiscard,0,3); // A material draw must never become an outline discard.
 patch(fragment,BackLayer,0,0); // Existing shader output.
 patch(fragment,FrontLayer,0); // No detached coverage location.
 auto early=fragment;
 early.insert(early.find("OpName"),"OpExecutionMode %main EarlyFragmentTests\n");
 patch(early,Bloom,0);
 patch(early,Bloom,0,UINT32_MAX,true);
 patch(early,BackLayer,0,3);
 patch(early,FrontLayer,0,3,true);
 patch(early,CompositionFallback,0,UINT32_MAX,true);
 auto incomplete=fragment;
 const std::string ao="_UseLightMapColorAO";
 incomplete.replace(incomplete.find(ao),ao.size(),"_MaterialAO");
 patch(incomplete,Bloom,0);
 auto bypass=fragment;
 bypass.insert(bypass.find("%tex = OpLoad"),R"spv(
OpSelectionMerge %viaSample None
OpBranchConditional %enabled %viaSample %noSample
%noSample = OpLabel
OpStore %output %black
OpReturn
%viaSample = OpLabel
)spv");
 patch(bypass,Bloom,0);
 patch(bypass,ScalarCutout,0,UINT32_MAX,true);
 std::cout<<"Vulkan TexFx material cutout: PASS (independent of emission, guarded fractional coverage, unsafe exits rejected)\n";
}
#endif
static void texFxOutlineLayerTrial(){
 using namespace customShader::regex;
 TintDevice device;
 TintCmd command;
 command.pipeline=fake<VkPipeline>(980);
 auto source=std::make_shared<customShader::Graphics>();
 source->texFxOutline=true;
 source->attachments.color={VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_SRGB,VK_FORMAT_R8G8B8A8_SRGB};
 source->attachments.depth=VK_FORMAT_D24_UNORM_S8_UINT;
 source->samples.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
 device.shaders.originals.emplace(command.pipeline,source);
 auto target=std::make_shared<customShader::RenderTarget>();
 target->layout={source->attachments,VK_SAMPLE_COUNT_1_BIT,true};
 target->layout.formats.color.push_back(VK_FORMAT_R8G8B8A8_UNORM);
 migoto::ShaderRegexInputs input;
 auto plan=[&](float pass,const std::shared_ptr<const customShader::RenderTarget>& output){
  input.params[4]=pass;
  return planShaderRegex({},device,command,input,"outline layer test",[](unsigned,const std::string&)->std::optional<unsigned>{
   assert(false);return {};
  },false,{},output);
 };
 assert(!plan(-10,{}).pipeline&&!plan(-11,target).pipeline&&device.shaders.pending.empty());
 assert(!plan(-10,target).pipeline&&device.shaders.pending.size()==1);
 const auto& request=device.shaders.pending.front();
 assert(request.shaders.size()==1&&request.shaders.front()->regexEffect==OutlineLayerDiscard);
 auto& cached=device.shaders.cached.at(request.key);
 cached.done=true;cached.variant.handle=fake<VkPipeline>(981);
 const auto front=plan(-20,target);
 assert(front.pipeline==cached.variant.handle&&!front.descriptor.replacement&&command.gpuPipelines.count(front.pipeline));
 assert(device.shaders.pending.size()==1&&device.shaders.parameters.empty()&&command.gpuSets.empty());
}
static void texFxCompositionRecordingTrial(){
 using namespace customShader::regex;
 const auto logical=fake<VkDevice>(982);
 const auto command=fake<VkCommandBuffer>(983),other=fake<VkCommandBuffer>(984);
 const auto pool=fake<VkCommandPool>(985);
 auto& state=tintState();
 auto& device=state.devices[logical];
 device.upload.queued=true;
 device.families[pool]=device.upload.usedFamily;
 device.unprotectedPools.insert(pool);
 auto& bind=state.commands.try_emplace(command,logical,TintCmd{pool}).first->second.second;
 auto& otherBind=state.commands.try_emplace(other,logical,TintCmd{pool,VK_COMMAND_BUFFER_LEVEL_SECONDARY}).first->second.second;
 bind.targets.inlineCommands=otherBind.targets.inlineCommands=true;
 bind.pipeline=fake<VkPipeline>(986);
 assert(!reserveCompositionUniform(device,otherBind)&&!device.compositionRequested);
 assert(!reserveCompositionUniform(device,bind)&&device.compositionRequested);
 std::array<float,8> mapped{};
 mapped[0]=1.f;
 auto& flag=*device.compositionUniforms.emplace_back(std::make_shared<CompositionUniform>());
 flag.mapped=mapped.data();flag.gpu.buffer=fake<VkBuffer>(987);
 const auto held=reserveCompositionUniform(device,bind);
 assert(held.buffer==flag.gpu.buffer&&mapped[0]==0.f&&pendingCompositionRecordings.load()==1);
 assert(!reserveCompositionUniform(device,bind)); // A second job needs independent storage.
 auto source=std::make_shared<customShader::Graphics>();
 source->attachments.color={VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_SRGB,VK_FORMAT_R8G8B8A8_SRGB};
 source->attachments.depth=VK_FORMAT_D24_UNORM_S8_UINT;
 source->samples.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
 device.shaders.originals.emplace(bind.pipeline,source);
 auto target=std::make_shared<customShader::RenderTarget>();
 target->layout={source->attachments,VK_SAMPLE_COUNT_1_BIT,true};
 target->layout.formats.color.push_back(VK_FORMAT_R8G8B8A8_UNORM);
 migoto::ShaderRegexInputs input;
 input.params[3]=.25f;
 const auto image=[](unsigned,const std::string&)->std::optional<unsigned>{assert(false);return {};};
 assert(!planShaderRegex(logical,device,bind,input,"guard",image,false,{},{},held).pipeline);
 assert(device.shaders.pending.size()==1&&device.shaders.pending.back().shaders.back()->regexEffect==ScalarCutout&&
        device.shaders.pending.back().shaders.back()->guardedCoverage);
 input.params[4]=-20.f;
 assert(!planShaderRegex(logical,device,bind,input,"guard",image,false,{},target,held).pipeline);
 assert(device.shaders.pending.size()==2&&device.shaders.pending.back().shaders.back()->regexEffect==FrontScalarLayer&&
        device.shaders.pending.back().shaders.back()->guardedCoverage);
 const auto end=upEndCommandBuffer.load();
 static ::VkResult endResult=VK_SUCCESS;
 upEndCommandBuffer=+[](VkCommandBuffer){return endResult;};
 finishComposition(otherBind,held);
 assert(tintOnEndCommandBuffer(command)==VK_SUCCESS&&mapped[0]==0.f&&pendingCompositionRecordings.load()==0);
 otherBind.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;
 assert(!reserveCompositionUniform(device,otherBind)); // Executable recordings can still be submitted.
 tintBegin(command);
 const auto reused=reserveCompositionUniform(device,otherBind);
 assert(reused.buffer==held.buffer&&reused.serial!=held.serial&&!findCompositionUniform(otherBind,held));
 auto finishScene=[&](CompositionToken token){
  otherBind.deferred=std::make_unique<DeferredRecording>();
  otherBind.deferred->setPass(DeferredRecording::Pass::Lighting);
  otherBind.deferred->sky=otherBind.deferred->compositeRecorded=true;
  otherBind.deferred->transparency=token;
 };
 finishScene(reused);
 observeDeferredPass(device,otherBind,false);
 assert(mapped[0]==0.f&&tintOnEndCommandBuffer(other)==VK_SUCCESS&&mapped[0]==1.f);
 assert(!reserveCompositionUniform(device,otherBind)&&pendingCompositionRecordings.load()==0);
 tintBegin(other);
 otherBind.targets.inlineCommands=true;
 const auto invalidated=reserveCompositionUniform(device,otherBind);
 assert(invalidated&&mapped[0]==0.f);
 finishScene(invalidated);
 invalidateSceneCommands(other);
 assert(!otherBind.deferred);
 observeDeferredPass(device,otherBind,false);
 assert(tintOnEndCommandBuffer(other)==VK_SUCCESS&&mapped[0]==0.f);
 tintBegin(other);
 otherBind.targets.inlineCommands=true;
 const auto failed=reserveCompositionUniform(device,otherBind);
 assert(failed.buffer==held.buffer&&mapped[0]==0.f);
 finishComposition(otherBind,failed);
 endResult=VK_ERROR_OUT_OF_DEVICE_MEMORY;
 assert(tintOnEndCommandBuffer(other)==endResult&&mapped[0]==0.f&&pendingCompositionRecordings.load()==0);
 endResult=VK_SUCCESS;
 tintBegin(other);
 otherBind.targets.inlineCommands=true;
 assert(reserveCompositionUniform(device,otherBind).buffer==held.buffer&&pendingCompositionRecordings.load()==1);
 tintBegin(other);
 assert(pendingCompositionRecordings.load()==0&&mapped[0]==0.f);
 std::array<float,8> fallbackMapped{};
 auto& fallback=*device.compositionUniforms.emplace_back(std::make_shared<CompositionUniform>());
 fallback.mapped=fallbackMapped.data();
 fallback.gpu.buffer=fake<VkBuffer>(992);
 for(const auto outcomes:std::array<std::array<bool,3>,4>{{{false,true,true},{true,false,true},{true,true,false},{true,true,true}}}){
  otherBind.targets.inlineCommands=true;
  const auto scene=reserveCompositionUniform(device,otherBind);
  const auto child=reserveCompositionUniform(device,otherBind);
  assert(scene.buffer==flag.gpu.buffer&&child.buffer==fallback.gpu.buffer);
  auto recordedFirst=std::make_shared<bool>(false),recordedSecond=std::make_shared<bool>(false);
  TransparencyDraw first{},second{};
  first.token=second.token=scene;
  first.gate=second.gate=child;
  first.requestRecorded=recordedFirst;second.requestRecorded=recordedSecond;
  otherBind.pipeline=fake<VkPipeline>(986);
  assert(!planTexFxCallerFallback(logical,device,otherBind,{&first},2,child).pipeline);
  assert(!planTexFxCallerFallback(logical,device,otherBind,{&first,&second},2,scene).pipeline);
  if(device.shaders.pending.size()==2){
   assert(!planTexFxCallerFallback(logical,device,otherBind,{&first,&second},2,child).pipeline);
  }
  assert(device.shaders.pending.size()==3);
  const auto& pipeline=device.shaders.pending.back();
  assert(pipeline.shaders.back()->regexEffect==CompositionFallback&&pipeline.shaders.back()->guardedCoverage);
  auto& cached=device.shaders.cached.at(pipeline.key);
  cached.done=true;cached.variant.handle=fake<VkPipeline>(993);
  cached.variant.set=2;cached.variant.layout=fake<VkPipelineLayout>(994);
  if(cached.variant.extra.empty()){cached.variant.extra.push_back({compositionBinding,VK_SHADER_STAGE_FRAGMENT_BIT,{}});}
  ShaderPipelines::Cached::Values resources{};
  resources[0]={{},{},child.buffer,CompositionUniform::size,VK_IMAGE_LAYOUT_UNDEFINED,{},0,0};
  const auto descriptor=fake<VkDescriptorSet>(995);
  device.clones[descriptor].serial=1;
  cached.descriptors[resources]={descriptor,0,1};
  const auto native=planTexFxCallerFallback(logical,device,otherBind,{&first,&second},2,child);
  assert(native.pipeline==cached.variant.handle&&native.descriptor.replacement==descriptor&&fallback.requiredLayers.size()==2);
  if(outcomes[0]){finishComposition(otherBind,scene);}
  *recordedFirst=outcomes[1];*recordedSecond=outcomes[2];
  assert(mapped[0]==0.f&&fallbackMapped[0]==0.f);
  assert(tintOnEndCommandBuffer(other)==VK_SUCCESS);
  assert(mapped[0]==float(outcomes[0])&&fallbackMapped[0]==float(outcomes[0]&&outcomes[1]&&outcomes[2]));
  assert(!fallback.scene&&fallback.requiredLayers.empty());
  tintBegin(other);
 }
 upEndCommandBuffer=end;
 state.commands.erase(command);state.commands.erase(other);state.devices.erase(logical);
 std::cout<<"Vulkan TexFx coverage: PASS (paired layers, standalone caller fallback, command ownership, reset and failed End)\n";
}
static void texFxTransparencySpanTrial(){
 const auto command=fake<VkCommandBuffer>(1001);
 const auto device=fake<VkDevice>(1002);
 auto& state=tintState();state.devices.try_emplace(device);
 auto& bind=state.commands.try_emplace(command,device,TintCmd{}).first->second.second;
 bind.targets.framebuffer=fake<VkFramebuffer>(1003);
 bind.deferred=std::make_unique<DeferredRecording>();
 bind.deferred->setPass(DeferredRecording::Pass::Geometry);
 bind.deferred->transparency={fake<VkBuffer>(1004),7};
 bind.deferred->layers[0].recorded=true;
 auto resume=std::make_shared<ResumedPass>();resume->handle=fake<VkRenderPass>(1005);
 bind.isolatedPass=resume;
 auto layer=std::make_shared<TransparencyDraw>();
 layer->original={bind.targets.framebuffer,{},resume};layer->sides[0].output={fake<VkFramebuffer>(1006),{},resume};
 layer->token=bind.deferred->transparency;
 layer->sides[0].shader.pipeline=fake<VkPipeline>(1009);
 TransparencyDraw plan;
 plan.unpaired.pipeline=fake<VkPipeline>(1008);
 plan.spans.push_back({{3,6},{fake<VkPipeline>(1007)},layer});
 const auto begin=gpuCmdBeginRenderPass.exchange(+[](VkCommandBuffer,const VkRenderPassBeginInfo*,VkSubpassContents){});
 const auto end=gpuCmdEndRenderPass.exchange(+[](VkCommandBuffer){});
 const auto descriptor=tintCmdBindDescriptorSets.exchange(+[](VkCommandBuffer,VkPipelineBindPoint,VkPipelineLayout,uint32_t,uint32_t,
                                                           const VkDescriptorSet*,uint32_t,const uint32_t*){});
 const auto barrier=upCmdPipelineBarrier.exchange(+[](VkCommandBuffer,VkPipelineStageFlags,VkPipelineStageFlags,VkDependencyFlags,
                                                      uint32_t,const VkMemoryBarrier*,uint32_t,const VkBufferMemoryBarrier*,
                                                      uint32_t,const VkImageMemoryBarrier*){});
 static uintptr_t pipeline=0;
 static std::vector<std::array<int,6>> draws;
 const auto pipelineCall=tintCmdBindPipeline.exchange(+[](VkCommandBuffer,VkPipelineBindPoint,VkPipeline p){pipeline=gpuHandle(p);});
 const auto drawCall=cmdDrawIndexed.exchange(+[](void*,uint32_t n,uint32_t i,uint32_t first,int32_t base,uint32_t fi){
  draws.push_back({int(pipeline),int(n),int(i),int(first),base,int(fi)});
 });
 const ms::vkcap::RenderDraw indexed{true,12,4,21,7,-1};
 recordTexFxDraw(command,indexed,plan,[]{});
 assert((draws==std::vector<std::array<int,6>>{{1009,6,4,24,-1,7},{1008,3,4,21,-1,7},
                                                  {1007,6,4,24,-1,7},{1008,3,4,30,-1,7}}));
 draws.clear();bind.deferred->transparency={};
 recordTexFxDraw(command,indexed,plan,[]{});
 assert((draws==std::vector<std::array<int,6>>{{1008,12,4,21,-1,7}}));
 draws.clear();bind.deferred->transparency=layer->token;
 auto request=std::make_shared<TransparencyDraw>(*layer);
 request->requestRecorded=std::make_shared<bool>(false);
 TextureDraw independent;independent.transparencyOnly=true;independent.transparency=request;
 independent.originalPipeline=plan.unpaired.pipeline;
 TextureDraw ordinary;ordinary.pipeline=ordinary.originalPipeline=plan.unpaired.pipeline;
 auto covered=std::make_shared<TransparencyDraw>(plan);
 covered->spans.front().layer=request;
 auto paired=ordinary;paired.transparency=covered;
 const ms::vkcap::RenderDraw different{true,9,4,60,7,-1};
 std::vector<TextureExecution::Pass> passes;
 passes.emplace_back(TextureExecution::Graphics{different,ordinary,{}});
 passes.emplace_back(TextureExecution::Graphics{indexed,paired,{}});
 TextureLayerPasses layers{{1,0,{{true,6,4,24,7,-1},independent,{}}}};
 insertTextureLayers(passes,layers);
 recordTexturePasses(command,passes,{},std::nullopt,true);
 assert(*request->requestRecorded);
 assert((draws==std::vector<std::array<int,6>>{{1008,9,4,60,-1,7},{1009,6,4,24,-1,7},{1008,3,4,21,-1,7},
                                                  {1007,6,4,24,-1,7},{1008,3,4,30,-1,7}}));
 draws.clear();*request->requestRecorded=false;
 recordTexturePass(command,indexed,paired,true);
 assert((draws==std::vector<std::array<int,6>>{{1008,12,4,21,-1,7}}));
 auto second=std::make_shared<TransparencyDraw>(*layer);
 second->requestRecorded=std::make_shared<bool>(true);
 covered->spans={{ {0,3},{fake<VkPipeline>(1007)},request },
                 { {6,3},{fake<VkPipeline>(1010)},second }};
 draws.clear();
 recordTexturePass(command,indexed,paired,true);
 assert((draws==std::vector<std::array<int,6>>{{1008,6,4,21,-1,7},{1010,3,4,27,-1,7},{1008,3,4,30,-1,7}}));
 *request->requestRecorded=true;
 draws.clear();
 TextureExecution shaderOnly;
 static_cast<TextureDraw&>(shaderOnly)=paired;
 auto& counters=T().renderDraws;
 shaderOnly.profile=unsigned(counters.size());
 counters.emplace_back(0);
 assert(executeTextureDraw(command,indexed,shaderOnly));
 assert(counters.back().load()==1);
 counters.pop_back();
 assert((draws==std::vector<std::array<int,6>>{{1007,3,4,21,-1,7},{1008,3,4,24,-1,7},
                                             {1010,3,4,27,-1,7},{1008,3,4,30,-1,7}}));
 covered->spans.back().range.offset=2;
 draws.clear();
 recordTexturePass(command,indexed,paired,true);
 assert((draws==std::vector<std::array<int,6>>{{1008,12,4,21,-1,7}}));
 state.commands.erase(command);state.devices.erase(device);
 gpuCmdBeginRenderPass=begin;gpuCmdEndRenderPass=end;upCmdPipelineBarrier=barrier;
 tintCmdBindDescriptorSets=descriptor;tintCmdBindPipeline=pipelineCall;cmdDrawIndexed=drawCall;
 std::cout<<"Vulkan TexFx range: PASS (ordered layer requests, multiple paired ranges, independent fallback)\n";
}
static void shaderCaptureTrial(){
 {
  constexpr char name[]="_SmoothMaskFillParams";
  constexpr unsigned words=3+(sizeof(name)+3)/4;
  std::vector<uint32_t> code(5+words);
  code[5]=(words<<16)|SpvOpMemberName;
  std::memcpy(code.data()+8,name,sizeof(name));
  assert(hasEvidenceMember(code,name));
  code[5]=(words<<16)|SpvOpName;
  assert(!hasEvidenceMember(code,name));
  code[5]=(words<<16)|SpvOpMemberName;
  code.pop_back();
  assert(!hasEvidenceMember(code,name));
 }
 auto& tracker=ms::vkcap::tracker();
 tracker.skinMods.push_back("regex-capture-test");
 ShaderPipelines shaders;
 auto recipe=std::make_shared<customShader::Graphics>();
 auto fragment=std::make_shared<customShader::Stage>();
 fragment->code={0x07230203u,0x00010000u,0,1,0};
 recipe->stages[1].module=fragment;
 recipe->stages[1].entry="main";
 recipe->attachments.color={VK_FORMAT_R8G8B8A8_UNORM};
 const auto pipeline=fake<VkPipeline>(990);
 shaders.originals.emplace(pipeline,recipe);
 const ms::vkcap::SkinHit draw{unsigned(tracker.skinMods.size()-1),2,12,24,0x12345678u};
 shaders.enabledFeatures.geometryShader=true;
 captureShaderDraw(shaders,pipeline,draw);
 captureShaderDraw(shaders,pipeline,draw);
 captureShaderDraw(shaders,fake<VkPipeline>(991),draw);
 shaders.originals.clear();
 fragment.reset();recipe.reset();
 auto samples=tracker.takeShaderDraws();
 assert(samples.size()==2&&tracker.takeShaderDraws().empty());
 assert(samples[0].probe&&samples[0].probe->geometryEnabled&&samples[0].probe->depth==ms::vkcap::ShaderDrawSample::ProbeContext::Unknown);
 assert(samples[0].mod=="regex-capture-test"&&samples[0].draw.slot==2&&samples[0].draw.iniHash==0x12345678u);
 assert(samples[0].entry=="main"&&samples[0].colorFormats==std::vector<int32_t>{VK_FORMAT_R8G8B8A8_UNORM});
 assert(samples[0].fragment&&samples[0].fragment->front()==0x07230203u&&!samples[1].fragment);
 tracker.skinMods.pop_back();
 std::cout<<"Vulkan shader capture: PASS (matched draw, retained SPIR-V, bounded duplicate reports)\n";
}
static void diffuseAliasTrial(){
 using namespace ms;
 migoto::Engine engine;
 engine.load({{"",R"ini(
[Constants]
global $value = 0
[ResourceOne]
filename = a.dds
[ResourceTwo]
filename = b.dds
[TextureOverrideFaceHeadDiffuse]
hash = 87654321
match_priority = 5
if $value > 0
 if $value < 2
  this = ResourceOne
 else
  this = ResourceTwo
 endif
endif
)ini"}},true);
 engine.start();
 TextureProgram::Original original;
 original.images={{"resourceone","first"},{"resourcetwo","second"}};
 original.hashes.insert(0x87654321);
 texdiag::Doc doc;
 auto& rule=doc.rules.emplace_back();
 rule.section="TextureOverrideFaceHeadDiffuse";rule.hint="faceheaddiffuse";rule.kind="hash-unknown";rule.hash="87654321";
 rule.textures.push_back({"this","resourceone","","",""});
 rule.textures.push_back({"this","resourcetwo","","",""});
 pcdb::DeviceMap table;
 auto mesh=[&](std::string ib,std::string part,std::string owner){
  auto& row=table.byIb[ib];row.ib=ib;row.avatar=owner;row.build="version";row.mesh=row.renderer=part;
  row.vertices=22;row.subs={{0,30}};
 };
 mesh("01020304","body","a");mesh("11112222","face","a");
 mesh("11221122","face","b");mesh("11223344","face_eye","a");
 auto index=[&](std::set<std::string> packed){
  original.diffuseAliases.clear();
  vkhook::indexFaceDiffuse(original,doc,engine,packed,table);
  return original.diffuseAliases.size();
 };
 assert(index({})==0&&index({"01020304","11221122"})==0);
 table.byIb.at("11112222").build="other";assert(index({"01020304"})==0);
 table.byIb.at("11112222").build="version";
 rule.gpu="explicit";assert(index({"01020304"})==0);rule.gpu.clear();
 assert(index({"01020304"})==1);
 assert(original.diffusePeers.count(0x11223344)&&!original.diffusePeers.count(0x11221122));
 TintDevice::TextureLogic state;
 vkcap::ObservationIdentity image{{{vkcap::ResourceKind::Texture},7},2,3,0,4,5};
 state.rememberDiffuse(image);
 image.view++;image.viewGeneration++; // a new view of the same image
 assert(state.sharedDiffuse(image));
 image.layer++;assert(!state.sharedDiffuse(image));image.layer--;
 image.mip++;assert(!state.sharedDiffuse(image));image.mip--;
 image.generation++;assert(!state.sharedDiffuse(image));image.generation--;
 image.resource.hash++;assert(!state.sharedDiffuse(image));
 vkcap::MaterialTextureSlots slots{};
 vkcap::RenderDraw draw;draw.indexed=true;draw.instances=1;draw.count=30;
 draw.indices.push_back({0x11112222,0,30});
 assert(!diffuseForDraw(original,draw,&slots));
 slots[0]=vkcap::ResourceSlot{vkcap::ResourceKind::Texture,1,2};
 auto* alias=diffuseForDraw(original,draw,&slots);
 assert(alias&&alias->hash==0x87654321);
 migoto::DrawInfo observed;observed.live=true;observed.checks={"ps-t46"};
 auto& source=observed.bindings["ps-t46"];source=migoto::Ref::game(0);source.hashKnown=false;
 observed.vulkanSlotMatches["ps-t46"].emplace_back(alias->hash,alias->section);
 for(int i=0;i<3;++i){
  engine.globals.at("$value").value=float(i);
  const auto result=engine.draw(observed);
  assert(!result.unsupported);
  const auto& ref=result.bindings.at("ps-t46");
  assert(i?ref.resource==(i==1?"resourceone":"resourcetwo"):ref==source);
 }
 // Long else-if chains share pre/post sublists. A forbidden operation
 // in a late arm still rejects the entire inferred material rule.
 {
  std::string chain="[Constants]\nglobal $value = 0\n[ResourceOne]\nfilename = a.dds\n"
     "[ResourceTwo]\nfilename = b.dds\n[TextureOverrideFaceHeadDiffuse]\nhash = 87654321\n";
  for(int n=0;n<16;n++){
   chain+=(n?"elif ":"if ")+std::string("$value == ")+std::to_string(n)+"\nthis = "+(n%2?"ResourceOne":"ResourceTwo")+"\n";
  }
  auto checkChain=[&](const std::string& end,bool expected){
   migoto::Engine test;
   test.load({{"",chain+end+"endif\n"}},true);test.start();
   TextureProgram::Original check=original;
   check.diffuseAliases.clear();
   vkhook::indexFaceDiffuse(check,doc,test,{"01020304"},table);
   assert(check.diffuseAliases.empty()!=expected);
   if(expected)for(int n=0;n<16;n++){
    test.globals.at("$value").value=float(n);
    auto result=test.draw(observed);
    assert(!result.unsupported&&result.bindings.at("ps-t46").resource==(n%2?"resourceone":"resourcetwo"));
   }
  };
  checkChain("",true);
  checkChain("else\nhandling = skip\n",false);
 }
 draw.indices.front().observable=false;assert(!diffuseForDraw(original,draw,&slots));
 draw.indices.front().observable=true;draw.count=29;assert(!diffuseForDraw(original,draw,&slots));
 draw.count=30;draw.indices.front().hash=0x11221122;assert(!diffuseForDraw(original,draw,&slots));
 draw.indices.front().hash=0x11223344;assert(!diffuseForDraw(original,draw,&slots));
 {
  auto segmented=original;
  segmented.diffuseAliases.clear();
  mesh("10203040","body","a");table.byIb.at("10203040").subs={{0,12},{12,18}};
  const auto diag=ms::JsonParser(R"({"diffuseRanges":[{"hash":"87654321","ib":"10203040","first":12}]})").parse();
  vkhook::indexDiffuseRanges(segmented,doc,engine,diag,table);
  auto part=draw;part.count=18;part.indices.front()={0x10203040,12,30};
  const auto* view=diffuseForDraw(segmented,part,&slots);
  assert(view&&view->hash==0x87654321&&view->count==18);
  assert(!diffuseForDraw(segmented,part,nullptr));
  part.indices.front().first=0;assert(!diffuseForDraw(segmented,part,&slots));
  part.indices.front().first=12;part.indices.front().total=40;assert(!diffuseForDraw(segmented,part,&slots));
  part.indices.front().total=30;part.count=15;assert(!diffuseForDraw(segmented,part,&slots));
  table.byIb.erase("10203040");
 }
 mesh("12121212","face","a");table.byIb.at("12121212").vertices++;
 assert(index({"01020304"})==0);
 // Expression meshes can vary in size. Require corroborating owner and
 // material information before adapting a literal PC diffuse slot.
 for(auto& imageRule:rule.textures)imageRule.slot="ps-t0";
 rule.pcTextures.push_back({"Owner","Face","","Diffuse","diffuse",0,{},{}});
 const std::string conditional=R"ini(
[Constants]
global $value = 0
[ResourceOne]
filename = a.dds
[ResourceTwo]
filename = b.dds
[TextureOverrideFaceHeadDiffuse]
hash = 87654321
run = CommandListSelect
[CommandListSelect]
if $value == 2
 ps-t0 = ref ResourceOne
else if $value == 3
 ps-t0 = ResourceTwo
endif
)ini";
 migoto::Engine live;
 live.load({{"",conditional}},true);live.start();
 auto rebuild=[&](migoto::Engine& ini){
  original.diffuseAliases.clear();
  vkhook::indexFaceDiffuse(original,doc,ini,{"01020304"},table);
  return original.diffuseAliases.size();
 };
 table.byIb.at("01020304").character="Foreign";
 assert(!rebuild(live));
 table.byIb.at("01020304").character="Owner";
 assert(rebuild(live)==2);
 const auto& verified=original.diffuseAliases.at(0x11112222);
 assert(verified.directSlot);
 observed.diffuseOverride=verified.section;
 observed.bindings["ps-t0"]=migoto::Ref::game(123);
 for(int i:{0,1,2,3,0}){
  live.globals.at("$value").value=float(i);
  const auto result=live.draw(observed);
  assert(!result.unsupported&&result.bindings.at("ps-t0")==observed.bindings.at("ps-t0"));
  const auto& ref=result.bindings.at("ps-t46");
  assert(i<2?ref==source:ref.resource==(i==2?"resourceone":"resourcetwo"));
 }
 observed.diffuseOverride.clear();
 live.globals.at("$value").value=2;
 auto literal=live.draw(observed);
 assert(literal.bindings.at("ps-t46")==source&&literal.bindings.at("ps-t0").resource=="resourceone");
 migoto::Engine unsafe;
 unsafe.load({{"",conditional+"\n$value = 0\n"}},true);unsafe.start();
 assert(!rebuild(unsafe));
}
static void companionHideTrial(){
 using namespace ms;
 TextureProgram::Original original;
 original.hashes={0xaabbccdd};
 texdiag::Doc doc;
 auto& rule=doc.rules.emplace_back();
 rule.section="TextureOverrideHideTrimOuter";rule.part="HideTrimOuter";rule.kind="control";rule.hash="aabbccdd";
 pcdb::DeviceMap table;
 auto mesh=[&](std::string ib,std::string name,unsigned vertices){
  auto& row=table.byIb[ib];row.ib=ib;row.mesh=row.renderer=name;row.avatar="avatar_test";
  row.build="test";row.vertices=vertices;row.bones=2;row.subs={{0,18}};
 };
 mesh("12345678","base",30);mesh("aabbccdd","outer",10);mesh("ccbbaadd","trim",12);
 SkeletonRenderer source{"Outer",{"Outer","Outer",10,1,2},{"root","bone"},{-1,0},Bytes(128)};
 auto other=source;other.name="Trim";other.target={"Trim","Trim",12,1,2};
 auto check=[&](const std::string& ini){
  migoto::Engine engine;
  engine.load({{"","[TextureOverrideHideTrimOuter]\nhash = aabbccdd\n"+ini}},true);
  engine.start();original.hideAliases.clear();
  vkhook::indexCompanionHides(original,doc,engine,{"12345678"},table,{source,other},"Root/Avatar_Test(Clone)/Rig","test");
  return original.hideAliases.size();
 };
 const std::string skip="handling = skip\n";
 assert(!check("if 1\n"+skip+"endif\n"));
 assert(!check("match_first_index = 0\n"+skip));
 assert(!check(skip+"draw = 3, 0\n"));
 other.bindposes[0]++;assert(!check(skip));other.bindposes[0]--;
 std::swap(other.bones[0],other.bones[1]);assert(!check(skip));other.bones=source.bones;
 other.parents[1]=-1;assert(!check(skip));other.parents=source.parents;
 table.byIb["ccbbaadd"].avatar="other";assert(!check(skip));table.byIb["ccbbaadd"].avatar="avatar_test";
 rule.part="HideTrimmer";assert(!check(skip));rule.part="HideTrimOuter";
 assert(check(skip)==1);
 vkcap::RenderDraw draw{true,18,1,0,0,0};
 draw.indices.push_back({0xccbbaadd,0,18});
 assert(companionHide(original,draw)==&draw.indices[0]);
 draw.count=9;assert(!companionHide(original,draw));draw.count=18;
 draw.indices[0].observable=false;assert(!companionHide(original,draw));draw.indices[0].observable=true;
 draw.indices.push_back({0xaabbccdd,0,18});assert(!companionHide(original,draw));
}
static void livePixelBindingTrial(){
 ms::LogicSpec spec;
 spec.files.push_back({"","",R"ini(
[Constants]
global $material = 0
[ResourceIB]
[ResourceEffect]
filename = effect.dds
[ResourceColor]
filename = alt_diffuse.dds
[TextureOverrideBody]
hash = 11223344
handling = skip
ib = ResourceIB
if $material
 ps-t8 = ResourceColor
else
 ps-t8 = ResourceEffect
 ps-t69 = null
endif
drawindexed = 6, 0, 0
)ini"});
 spec.resources={{"resourceib","mesh"},{"resourceeffect","file:effect.dds"},{"resourcecolor","file:alt_diffuse.dds"}};
 spec.parts["Body"]={{"ib","Body","ib"}};
 ms::LogicDriver driver(spec,{},ms::LogicDriver::Source::Live);
 migoto::DrawInfo d;d.live=true;d.checks={"ib"};d.bindings["ib"]=migoto::Ref::game(0x11223344);
 assert(driver.drawLive("Body",d).total==1);
 assert(driver.set("$material",1));
 assert(driver.drawLive("Body",d).signature.empty()); // A real material texture needs a recorded slot.
}
static void attachmentFallbackTrial(){
 const std::string ini=R"ini(
[Constants]
global persist $changed = 0
[ResourceIB]
[ResourceTemporary]
[TextureOverrideBody]
hash = 11223344
handling = skip
ib = ResourceIB
w69 = 1
$changed = 1
drawindexed = 3, 0, 0
ResourceTemporary = copy_desc o0 unless_null
ResourceTemporary = ref oD unless_null
o0 = null
clear = oD
drawindexed = 3, 3, 0
)ini";
 ms::LogicSpec spec;
 spec.files.push_back({"","",ini});
 spec.resources={{"resourceib","mesh"}};
 spec.parts["Body"]={{"ib","Body","ib"}};
 migoto::DrawInfo draw;
 draw.live=true;
 draw.shaderRegex=true;
 draw.checks={"ib"};
 draw.bindings["ib"]=migoto::Ref::game(0x11223344);
 ms::LogicDriver driver(spec,{},ms::LogicDriver::Source::Live);
 const auto fallback=driver.drawLive("Body",draw);
 assert(fallback.signature.empty()&&fallback.original&&fallback.total==0);
 assert(fallback.unsupported.size()==4&&fallback.unsupported.front().find("copy_desc o0 unless_null")!=std::string::npos);
 assert(driver.value("$changed")==0);

 const auto body=ini.substr(0,ini.find("ResourceTemporary = copy_desc"));
 migoto::Engine engine;
 engine.load({{"",body}},true);
 engine.start();
 const auto planned=engine.draw(draw);
 assert(!planned.unsupported&&planned.skip&&planned.draws.size()==1);
 const auto& effect=planned.draws[0].shaderRegex;
 assert(effect&&effect.params[3]==1&&effect.textures[0].kind==migoto::Ref::None);
}
static void packedInputReferenceTrial(){
 ms::LogicSpec spec;
 spec.files={{"","",R"ini(
[Constants]
global $active = 0
[TextureOverrideProbe]
hash = 10101010
match_priority = -1
vb0 = ResourceUndefined
$active = 1
[ResourcePosition]
[TextureOverridePosition]
hash = 10101010
match_priority = 1
vb0 = ResourcePosition
[TextureOverrideExternal]
hash = 20202020
vb0 = Resource\External\Undefined
[TextureOverrideCopy]
hash = 30303030
vb0 = copy ResourceUndefined
[ResourceIndices]
[TextureOverrideDraw]
hash = 40404040
handling = skip
ib = ResourceIndices
drawindexed = 3,0,0
)ini"}};
 spec.resources={{"resourceposition","position-buffer"},{"resourceindices","index-buffer"}};
 spec.parts["Part"]={{"ib","Part","ib"},{"position","input","vb0"}};
 ms::LogicDriver driver(spec,{},ms::LogicDriver::Source::VulkanModel);
 migoto::DrawInfo inputs;inputs.live=true;inputs.checks={"vb0"};
 inputs.bindings["vb0"]=migoto::Ref::game(0x10101010);
 assert(driver.core().draw(inputs).unsupported);
 auto related=driver.observe(inputs);
 assert(related.unsupported.empty()&&driver.value("$active")==1);
 driver.useRelated("input",related);
 migoto::DrawInfo draw;draw.live=true;draw.checks={"ib"};draw.bindings["ib"]=migoto::Ref::game(0x40404040);
 auto selected=driver.drawLive("Part",draw);
 assert(selected.packed==1&&selected.signature.find("position=position-buffer;")!=std::string::npos);
 for(auto hash:{0x20202020,0x30303030}){
  inputs.bindings["vb0"]=migoto::Ref::game(hash);
  assert(!driver.observe(inputs).unsupported.empty());
 }
}
static void packedInstanceTrial(){
 ms::LogicSpec spec;
 spec.files.push_back({"","",R"ini(
[ResourceIB]
[TextureOverridePart]
hash = 12345678
handling = skip
ib = ResourceIB
drawindexedinstanced = auto
drawindexedinstanced = 3, 2, 4, -3, 5
[ShaderOverridePost]
post drawindexed = 3, 0, 1
)ini"});
 spec.resources={{"resourceib","part-ib"}};
 spec.parts["Part"]={{"ib","Part","ib"}};
 ms::LogicDriver packed(spec,{},ms::LogicDriver::Source::VulkanModel);
 migoto::DrawInfo observed;observed.live=true;observed.checks={"ib"};
 observed.bindings["ib"]=migoto::Ref::game(0x12345678);
 observed.shaderLists={"ShaderOverridePost"};
 const auto draw=packed.drawLive("Part",observed);
 assert(!draw.original&&draw.pre==2&&draw.total==3&&draw.instances.size()==3);
 assert(draw.instances[0].fromCaller);
 assert(!draw.instances[1].fromCaller&&draw.instances[1].count==2&&draw.instances[1].first==5);
 assert(!draw.instances[2].fromCaller&&draw.instances[2].count==1&&draw.instances[2].first==0);
 assert(draw.signature.find("count=auto;start=0;base=0;")!=std::string::npos);
 assert(draw.signature.find("count=3;start=4;base=-3;")!=std::string::npos);
 assert(draw.signature.find("count=3;start=0;base=1;")!=std::string::npos);
 migoto::IssuedDraw explicitDraw;explicitDraw.kind="drawindexedinstanced";explicitDraw.args={3,2,4,-3,5};
 const auto raw=replayDraw(explicitDraw,{},true);
 assert(raw&&raw->instances==draw.instances[1].count&&raw->firstInstance==draw.instances[1].first&&raw->baseVertex==-3&&raw->first==4);
 explicitDraw.args[4]=4294967296.f;
 assert(!replayDraw(explicitDraw,{},true));
 observed.shaderLists.clear();
 auto& text=spec.files.front().text;
 const auto first=text.find("drawindexedinstanced");
 text.insert(first,"draw = from_caller\n");
 ms::LogicDriver unsafe(spec,{},ms::LogicDriver::Source::VulkanModel);
 const auto rejected=unsafe.drawLive("Part",observed);
 assert(rejected.original&&rejected.total==0&&rejected.unsupported.size()==1);
}
static void packedComputeTrial(){
 ms::LogicSpec spec;
 spec.files.push_back({"","",R"ini(
[Constants]
global persist $selection = 0
[ResourceIB]
[ResourceSeed]
[ResourceResult]
[TextureOverridePart]
hash = 12345678
handling = skip
ib = ResourceIB
run = CustomShaderCompute
drawindexed = 3, 0, 0
[ShaderOverrideAfter]
post run = CustomShaderCompute
[CustomShaderCompute]
$selection = $selection + 1
cs-t0 = ref ResourceSeed
cs-u0 = ref ResourceResult
x0 = $selection
dispatch = $selection, 2, 3
post cs-u0 = null
)ini"});
 spec.resources={{"resourceib","packed ib"}};
 spec.parts["Part"]={{"ib","Part","ib"}};
 ms::LogicDriver packed(spec,{},ms::LogicDriver::Source::VulkanModel);
 migoto::DrawInfo observed;observed.live=true;observed.shaderParams=true;observed.checks={"ib"};
 observed.bindings["ib"]=migoto::Ref::game(0x12345678);
 observed.shaderLists={"ShaderOverrideAfter"};
 migoto::Ref result;result.kind=migoto::Ref::Buffer;result.buffer={17,18,0,16,16};
 packed.core().customResources["resourceresult"]=result;
 {
  migoto::DrawUndo undo;
  const auto plan=packed.drawLive("Part",observed,&undo);
  assert(!plan.original&&plan.pre==2&&plan.total==3&&plan.packed==1&&plan.dispatches.size()==2);
  assert(plan.signature=="kind=drawindexed;count=3;start=0;base=0;ib=packed ib;|");
  const auto& first=plan.dispatches.at(0);
  const auto& last=plan.dispatches.at(2);
  assert((first.args==std::vector<float>{1,2,3})&&(last.args==std::vector<float>{2,2,3}));
  assert(first.bindings.at("cs-u0")==result&&last.bindings.at("cs-u0")==result);
  assert(first.shaderParams.at({0,'x'})==1&&last.shaderParams.at({0,'x'})==2);
  assert(packed.value("$selection")==2);
 }
 assert(packed.value("$selection")==0&&!packed.persistChanged());
 std::cout<<"Packed INI compute: PASS (dispatches around packed geometry, resource and parameter snapshots, rollback)\n";
}
static void packedResourceRowsTrial(){
 auto distinct=[](unsigned stride,unsigned width,ms::Bytes bytes){
  auto geometry=std::make_shared<IniGeometry>();
  geometry->stride=stride;geometry->indexWidth=width;geometry->bytes=std::move(bytes);
  return internIniGeometry(std::move(geometry));
 };
 const auto original=distinct(2,2,{0,0,1,0,2,0});
 assert(original==distinct(2,2,{0,0,1,0,2,0}));
 assert(original!=distinct(6,0,{0,0,1,0,2,0})&&original!=distinct(2,2,{2,0,1,0,0,0}));
 assert(original->range(0,3)==IniGeometry::Range(0,2)&&!original->range(1,3));
 {
  TintDevice device;
  ShaderResourceAssets geometry;
  auto large=std::make_shared<IniGeometry>();
  large->bytes.resize(8u<<20);
  geometry.buffers={{"a",large},{"b",original},{"c",original}};
  std::vector<IniGeometryAsset> pending;
  queueIniBuffers(geometry,device,pending);
  assert(pending.size()==1&&pending.back()==original);
  pending.push_back(large);pending.push_back(original);
  orderIniWarmSet(pending);
  assert(pending.size()==2&&pending.front()==large&&pending.back()==original);
 }
 const std::string a="kind=drawindexed;count=12;start=9;base=-1;ib=first;position=shared;|";
 const std::string b="kind=drawindexed;count=12;start=0;base=0;ib=second;position=shared;|";
 const std::string slice="kind=drawindexed;count=3;start=12;base=-1;ib=first;position=shared;|";
 std::vector<SharedSkinDraw> rows{{{50,12},{},{1,2,3},true,{a}},{{75,12},{},{4,5,6},false,{b}}};
 SkinLogicPass route;ms::LogicSpec logic;ms::LogicSpec::Pass pass;route.pass=&pass;
 indexLogicRows(route,logic,rows);
 ms::LogicDriver::LiveDraw draw;
 draw.original=true;draw.packed=3;draw.signature="original|"+b+slice+b;
 draw.packedSignatureEnds={9+b.size(),9+b.size()+slice.size(),draw.signature.size()};
 std::vector<SharedSkinDraw> selected;
 assert(selectPackedRows(route,draw,rows,selected)&&selected.size()==3);
 assert(selected[0].range.start==75&&selected[1].range.start==53&&selected[1].range.count==3&&selected[2].range.start==75);
 assert(selected[1].flippedUv&&selected[1].images==rows[0].images);
 assert(!findPackedRow(route,"kind=drawindexed;count=12;start=12;base=-1;ib=first;position=shared;|",rows));
 assert(!findPackedRow(route,"kind=drawindexed;count=3;start=12;base=0;ib=first;position=shared;|",rows));
 rows[1].resourceKeys.push_back(a);
 SkinLogicPass ambiguous;ambiguous.pass=&pass;indexLogicRows(ambiguous,logic,rows);
 assert(!findPackedRow(ambiguous,a,rows)&&!findPackedRow(ambiguous,slice,rows));

 // A depth-only pipeline cannot trigger the attribute VB override. All other
 // fields and the converted range must still uniquely identify the draw.
 ms::LogicSpec::Pass input;
 pass.name="Part";pass.bindings["vb1"]=42;
 logic.parts[pass.name]={{"ib","Part","ib"},{"position","Input","vb0"},{"blend","Input","vb1"},
                         {"texcoord","Part","vb1"},{"ps-t0","Part","ps-t0"}};
 const auto signature=[](const std::string& uv){
  return "kind=drawindexed;count=12;start=0;base=0;ib=file:a;position=file:p;blend=file:b;texcoord="+uv+";ps-t0=file:d;|";
 };
 std::vector<SharedSkinDraw> variants{{{50,12},{},{1,2,3},true,{signature("file:uv")}}};
 SkinLogicPass depth;depth.pass=&pass;depth.inputPass=&input;
 indexLogicRows(depth,logic,variants);
 ms::LogicDriver::LiveDraw request;
 request.original=false;request.packed=1;
 auto matches=[&](const SkinLogicPass& passRoute,unsigned mask,const std::string& key){
  request.signature=key;request.packedSignatureEnds={key.size()};
  selected.clear();
  return selectPackedRows(passRoute,request,variants,selected,mask);
 };
 // Two poses and two attribute files need only three packed rows.
 for(const unsigned width:{2u,4u}){
  ms::VulkanSkinPayload mesh;mesh.indexBytes=width;mesh.vertices=36;
  mesh.indices.resize(36*width);
  for(uint32_t i=0;i<36;++i)std::memcpy(mesh.indices.data()+i*width,&i,width);
  const auto second=[&](std::string uv){
   auto key=signature(uv);key.replace(key.find("file:p"),6,"file:q");return key;
  };
  std::vector<SharedSkinDraw> streams{
   {{0,12},{},{},false,{signature("file:u")},{0,12}},
   {{12,12},{},{},false,{second("file:u")},{12,24}},
   {{24,12},{},{},false,{signature("file:v")},{24,36}}};
  SkinLogicPass split;split.pass=&pass;split.inputPass=&input;split.resourceRowsOnly=true;
  mesh.indices[25*width]=24;
  assert(!indexIndependentAttributes(split,streams,mesh)&&split.streams.empty());
  mesh.indices[25*width]=25;
  assert(indexIndependentAttributes(split,streams,mesh));
  indexLogicRows(split,logic,streams);
  auto uvOnly=findPackedRow(split,signature("file:v"),streams);
  assert(uvOnly&&uvOnly->range.start==0&&uvOnly->attributeShift==24);
  auto both=findPackedRow(split,second("file:v"),streams);
  assert(both&&both->range.start==12&&both->vertices.end==24&&both->attributeShift==12);
  assert(!findPackedRow(split,second("file:unknown"),streams));
  auto other=second("file:v");other.replace(other.find("file:a"),6,"file:k");
  assert(!findPackedRow(split,other,streams));
 }
 assert(matches(depth,1,signature("-"))&&samePackedRange(selected.at(0),variants[0]));
 assert(matches(depth,5,signature("-"))&&!matches(depth,3,signature("-"))&&!matches(depth,7,signature("-")));
 assert(!matches(depth,1,signature("file:unknown")));
 auto changed=signature("-");changed.replace(changed.find("file:p"),6,"file:q");
 assert(!matches(depth,1,changed));
 changed=signature("-");changed.replace(changed.find("file:d"),6,"file:e");
 assert(!matches(depth,1,changed));
 request.shaderCalls={"customshader"};
 assert(!matches(depth,1,signature("-")));
 request.shaderCalls.clear();
 request.texFxRequests.emplace_back();
 assert(!matches(depth,5,signature("-"))&&matches(depth,7,signature("file:uv")));
 request.texFxRequests.clear();
 variants.push_back({{62,12},{},{1,2,3},true,{signature("file:uv2")}});
 SkinLogicPass collision;collision.pass=&pass;collision.inputPass=&input;
 indexLogicRows(collision,logic,variants);
 assert(!matches(collision,1,signature("-")));
 assert(matches(collision,7,signature("file:uv2"))&&selected.at(0).range.start==62);
}

static void indirectRecordingTrial(){
 TintDevice device;
 auto asset=std::make_shared<IniGeometry>();asset->bytes.resize(32);
 const auto buffer=fake<VkBuffer>(6911);
 const auto cmd=fake<VkCommandBuffer>(6912);
 device.iniBuffers.emplace(asset,SkinBuffer{buffer,{},32,32,3});
 migoto::Ref source=migoto::Ref::mod("resourceargs");
 source.buffer={gpuHandle(buffer),3,0,32};source.bufferLease=asset;
 migoto::IssuedDraw call;call.kind="drawindexedinstanced";
 call.indirect=migoto::IssuedDraw::Indirect{source,4,std::array<uint32_t,5>{3,1,0,0,0}};
 static unsigned indexed,compute,indirectBarriers;
 indexed=compute=indirectBarriers=0;
 const auto oldIndexed=gpuCmdDrawIndexedIndirect.exchange(+[](VkCommandBuffer,VkBuffer b,VkDeviceSize o,uint32_t count,uint32_t stride){
  assert(b==fake<VkBuffer>(6911)&&o==4&&count==1&&stride==sizeof(VkDrawIndexedIndirectCommand));++indexed;
 });
 const auto indirect=indirectGraphics(device,call);
 assert(indirect&&indirect->buffer==buffer);
 recordTexturePass(cmd,{true,3,1,0,0,0},{},true,&*indirect);
 assert(indexed==1);
 call.indirect->offset=16;
 assert(!indirectGraphics(device,call));
 call.indirect->offset=4;call.indirect->words.reset();
 assert(!indirectGraphics(device,call));
 const auto oldDispatch=gpuCmdDispatchIndirect.exchange(+[](VkCommandBuffer,VkBuffer b,VkDeviceSize o){
  assert(b==fake<VkBuffer>(6911)&&o==4&&indirectBarriers==1);++compute;
 });
 const auto oldBarriers=upCmdPipelineBarrier.exchange(+[](VkCommandBuffer,VkPipelineStageFlags,VkPipelineStageFlags stages,
  VkDependencyFlags,uint32_t count,const VkMemoryBarrier* memory,uint32_t,const VkBufferMemoryBarrier*,uint32_t,const VkImageMemoryBarrier*){
   assert(count==1);
   if(memory->dstAccessMask&VK_ACCESS_INDIRECT_COMMAND_READ_BIT){assert(stages&VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT);++indirectBarriers;}
 });
 const auto oldEnd=gpuCmdEndRenderPass.exchange(+[](VkCommandBuffer){});
 const auto oldBegin=gpuCmdBeginRenderPass.exchange(+[](VkCommandBuffer,const VkRenderPassBeginInfo*,VkSubpassContents){});
 const auto oldPipeline=tintCmdBindPipeline.exchange(+[](VkCommandBuffer,VkPipelineBindPoint point,VkPipeline){
  assert(point==VK_PIPELINE_BIND_POINT_COMPUTE);
 });
 TextureExecution::Dispatch dispatch;
 dispatch.scope.resume=std::make_shared<ResumedPass>();
 dispatch.indirect=indirectCommand(device,call,3);
 assert(dispatch.indirect);
 recordComputeDispatch(cmd,dispatch,{});
 assert(compute==1&&indirectBarriers==1);
 static unsigned batches=0;
 const auto oldCount=gpuCmdDrawIndexedIndirectCountKHR.exchange(+[](VkCommandBuffer c,VkBuffer b,VkDeviceSize offset,
                                      VkBuffer count,VkDeviceSize countOffset,uint32_t maximum,uint32_t stride){
  assert(c==fake<VkCommandBuffer>(6912)&&b==fake<VkBuffer>(6911)&&count==fake<VkBuffer>(6913));
  assert(offset==0x100000004ull&&countOffset==12&&maximum==7&&stride==24);++batches;
 });
 ms::vkcap::RenderDraw native{true};
 native.indirect={NativeIndirectDraw::CountKHR,gpuHandle(buffer),0x100000004ull,6913,12,7,24};
 call.fromCaller=true;
 const auto replay=replayDraw(call,native);
 assert(replay&&replay->opaque()&&replay->hasWork()&&!withinCallerGeometry(*replay,native));
 recordRenderDraw(cmd,*replay);
 assert(batches==1);
 gpuCmdDrawIndexedIndirectCountKHR=oldCount;
 static unsigned multiCalls=0;
 const auto oldMulti=gpuCmdDrawMultiIndexedEXT.exchange(+[](VkCommandBuffer c,uint32_t count,const VkMultiDrawIndexedInfoEXT* ranges,
                                                           uint32_t instances,uint32_t firstInstance,uint32_t stride,const int32_t* base){
  assert(c==fake<VkCommandBuffer>(6912)&&count==2&&ranges[0].firstIndex==9&&ranges[1].indexCount==6);
  assert(instances==4&&firstInstance==2&&stride==sizeof(*ranges)&&base&&*base==-7);++multiCalls;
 });
 const VkMultiDrawIndexedInfoEXT ranges[]={{9,3,0},{15,6,0}};
 const int32_t base=-7;
 ms::vkcap::RenderDraw multi{true,0,4,0,2};multi.multi={ranges,&base,2,sizeof(*ranges),true};
 const auto multiReplay=replayDraw(call,multi);
 assert(multiReplay&&multiReplay->hasWork()&&multiReplay->opaque()&&!multiReplay->indirectCall());
 recordRenderDraw(cmd,*multiReplay);
 assert(multiCalls==1);
 gpuCmdDrawMultiIndexedEXT=oldMulti;
 gpuCmdDrawIndexedIndirect=oldIndexed;gpuCmdDispatchIndirect=oldDispatch;upCmdPipelineBarrier=oldBarriers;
 gpuCmdEndRenderPass=oldEnd;gpuCmdBeginRenderPass=oldBegin;tintCmdBindPipeline=oldPipeline;
}
static void shaderViewportTrial(){
 unsigned effect=0;bool guarded=false;
 customShader::Shader patch;patch.regexEffect=customShader::regex::Bloom;
 customShader::mergeRegex(effect,guarded,patch);
 customShader::mergeRegex(effect,guarded,patch);
 assert(effect==patch.regexEffect&&!guarded&&customShader::regexStageCandidate(patch));
 patch.guardedCoverage=true;
 try{customShader::mergeRegex(effect,guarded,patch);assert(false);}catch(const std::runtime_error&){}
 patch.disabledStages=VK_SHADER_STAGE_FRAGMENT_BIT;
 assert(!customShader::regexStageCandidate(patch));
 customShader::Interface standalone,menu;
 standalone.capabilities.insert(SpvCapabilityShader);
 menu.capabilities={SpvCapabilityShader,SpvCapabilitySampled1D,SpvCapabilityImageQuery};
 std::map<unsigned,customShader::ExtraBinding> extra;
 customShader::checkBindings(menu,standalone,VK_SHADER_STAGE_FRAGMENT_BIT,0,extra);
 menu.extensions.insert("SPV_KHR_storage_buffer_storage_class");
 menu.resources[{0,3}]={VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,3,0,SpvDim2D,0,0,0,0};
 customShader::checkBindings(menu,standalone,VK_SHADER_STAGE_FRAGMENT_BIT,0,extra);
 std::vector<VkDescriptorSetLayoutBinding> layout;
 std::vector<customShader::ExtraBinding> slots;
 customShader::appendDescriptors(extra.at(3),layout,slots);
 assert(layout.size()==1&&layout[0].descriptorCount==3&&slots.size()==3);
 assert(slots[2].binding==3&&slots[2].element==2);
 try{
  customShader::appendDescriptors({4,VK_SHADER_STAGE_FRAGMENT_BIT,menu.resources.at({0,3})},layout,slots);
  assert(false);
 }catch(const std::runtime_error&){}
 customShader::Interface writer;
 writer.resources[{0,256}]={VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,16,0,0,0,0,0,0};
 writer.capabilities.insert(SpvCapabilityStorageBufferArrayDynamicIndexing);
 VkPhysicalDeviceFeatures enabled{};enabled.shaderStorageBufferArrayDynamicIndexing=VK_TRUE;
 std::map<unsigned,customShader::ExtraBinding> outputs;
 try{
  customShader::checkBindings(writer,standalone,VK_SHADER_STAGE_FRAGMENT_BIT,0,outputs,enabled);
  assert(false);
 }catch(const std::runtime_error&){}
 enabled.fragmentStoresAndAtomics=VK_TRUE;
 customShader::checkBindings(writer,standalone,VK_SHADER_STAGE_FRAGMENT_BIT,0,outputs,enabled);
 customShader::appendDescriptors(outputs.at(256),layout,slots);
 assert(slots.size()==19&&slots.back().element==15);
 menu.capabilities.insert(SpvCapabilityFloat64);
 try{
  customShader::checkBindings(menu,standalone,VK_SHADER_STAGE_FRAGMENT_BIT,0,extra);
  assert(false);
 }catch(const std::runtime_error&){}
 {
  TintDevice device{};
  const auto original=fake<VkPipeline>(9871);
  device.shaders.originals[original]=std::make_shared<customShader::Graphics>();
  auto shader=std::make_shared<customShader::Shader>();
  auto geometry=std::make_shared<customShader::Stage>();
  geometry->positiveViewport=true;
  shader->geometry=geometry;
  ShaderPipelines::Cached* cached=nullptr;
  std::string reason;
  const bool tracking=trackShaderViewports.exchange(false);
  queueShaderPipeline(device,original,{shader},reason,cached);
  assert(trackShaderViewports.load()&&device.shaders.pending.size()==1);
  trackShaderViewports=tracking;
 }
 const VkViewport negative{2,27,8,-16,0.25f,0.75f},positive{1,3,20,25,0,1};
 const std::array<VkViewport,2> mixed{negative,positive};
 RecordedViewports command;
 customShader::Variant fixed;fixed.positiveViewports=2;
 ShaderViewports missing;
 customShader::Variant single;single.positiveViewports=1;
 assert(missing.prepare(single,command,std::array<uint32_t,2>{64,32}));
 assert(missing.prepare(fixed,command));
 command.set(1,1,&positive,nullptr);
 assert(missing.prepare(fixed,command));
 command.set(0,1,&negative,nullptr);
 static std::vector<std::pair<float,float>> changes;
 changes.clear();
 const auto old=tintCmdSetViewport.exchange(+[](VkCommandBuffer,uint32_t first,uint32_t n,const VkViewport* v){
  assert(first==0&&n==2&&v[0].x==2&&v[0].width==8&&v[0].minDepth==0.25f&&v[0].maxDepth==0.75f&&v[1].height==25);
  changes.emplace_back(v[0].y,v[0].height);
 });
 ShaderViewports update;
 assert(!update.prepare(fixed,command));update.apply({},true);update.apply({},false);
 assert((changes==std::vector<std::pair<float,float>>{{11,16},{27,-16}}));
 command.set(0,1,&positive,nullptr);
 ShaderViewports unchanged;
 assert(!unchanged.prepare(fixed,command)&&unchanged.positive.empty());
 customShader::Variant dynamic;dynamic.viewportWithCount=true;
 assert(unchanged.prepare(dynamic,command));
 static unsigned extCalls;
 extCalls=0;
 command.set(0,2,mixed.data(),+[](VkCommandBuffer,uint32_t n,const VkViewport* v){
  assert(n==2&&v[0].height==(extCalls?-16:16));++extCalls;
 });
 ShaderViewports counted;
 assert(!counted.prepare(dynamic,command));counted.apply({},true);counted.apply({},false);
 assert(extCalls==2);
 tintCmdSetViewport=old;
}
static void temporaryDepthSampleTrial(){
 TintDevice device{};
 TintCmd command{};
 command.pool=fake<VkCommandPool>(9801);
 device.families[command.pool]=2;
 device.upload.queued=true;device.upload.usedFamily=2;
 TextureGpu gpu{};
 gpu.view=fake<VkImageView>(9802);gpu.image=fake<VkImage>(9803);
 const auto depthView=fake<VkImageView>(9804);
 VkImageCreateInfo image{};
 image.imageType=VK_IMAGE_TYPE_2D;image.extent={8,8,1};
 image.format=VK_FORMAT_D24_UNORM_S8_UINT;image.samples=VK_SAMPLE_COUNT_1_BIT;image.mipLevels=image.arrayLayers=1;
 image.usage=VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
 device.targets.image(gpu.image,image);
 VkImageViewCreateInfo view{};
 view.viewType=VK_IMAGE_VIEW_TYPE_2D;view.format=image.format;view.image=gpu.image;
 view.subresourceRange={VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT,0,1,0,1};
 device.targets.view(gpu.view,view);
 auto source=migoto::Ref::attached({gpuHandle(gpu.view),device.targets.views.at(gpu.view).generation});
 source.attachmentLease=std::make_shared<char>(0);
 customShader::Resource shader{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,0,SpvDim2D,0,0,0,0};
 shader.sampledScalar=VK_FORMAT_R32_SFLOAT;
 migoto::IssuedDraw draw;
 VkImageView result{};
 auto sample=[&](){result={};return sampleTemporaryAttachment(device,command,draw,source,shader,result);};
 device.filterableTemporaryAttachments.insert(image.format);
 assert(sample()&&!result&&command.attachmentPins.empty());
 device.temporaryDepthViews.emplace(gpu.view,depthView);
 draw.outputs.emplace(8,source);
 assert(sample()&&!result&&command.attachmentPins.empty());
 draw.outputs.clear();
 shader.sampledScalar=VK_FORMAT_R32_UINT;
 assert(sample()&&!result);
 shader.sampledScalar=VK_FORMAT_R32_SFLOAT;shader.depth=1;
 assert(sample()&&!result);
 shader.depth=0;
 assert(!sample()&&result==depthView&&command.attachmentPins.count(source.attachmentLease));
 view.subresourceRange.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;
 device.targets.view(gpu.view,view);
 assert(sample()&&!result);
 source.attachment.generation=device.targets.views.at(gpu.view).generation;
 assert(!sample()&&result==gpu.view);
 device.filterableTemporaryAttachments.clear();
 assert(sample()&&!result);
 const auto set=fake<VkDescriptorSet>(9805);
 device.clones[set].views[0]=depthView;
 static std::vector<VkImageView> destroyed;
 destroyed.clear();
 const auto oldView=tintDestroyImageView.exchange(+[](VkDevice,VkImageView v,const VkAllocationCallbacks*){destroyed.push_back(v);});
 const auto oldImage=tintDestroyImage.exchange(+[](VkDevice,VkImage,const VkAllocationCallbacks*){});
 command.attachmentPins.clear();
 releaseTemporaryImage({},device,gpu);
 assert(!device.clones.at(set).valid&&device.temporaryDepthViews.empty());
 assert((destroyed==std::vector<VkImageView>{depthView,gpu.view}));
 tintDestroyImageView=oldView;tintDestroyImage=oldImage;
}
static void deferredLightingRouteTrial(){
 TintDevice device;
 TintCmd command;
 command.isolatedPass=std::make_shared<ResumedPass>();
 command.pipeline=fake<VkPipeline>(9851);
 auto recipe=std::make_shared<customShader::Graphics>();
 recipe->state.layout=fake<VkPipelineLayout>(9852);
 recipe->depth.front.compareMask=recipe->depth.back.compareMask=128;
 recipe->dynamicStates={VK_DYNAMIC_STATE_STENCIL_REFERENCE};
 device.shaders.originals[command.pipeline]=recipe;
 command.sampledLayout=recipe->state.layout;
 command.sampledSets[0]=fake<VkDescriptorSet>(9853);
 constexpr unsigned shape=1;
 device.pipelineLayouts[recipe->state.layout].shape=shape;
 auto& set=device.sets[command.sampledSets[0]];
 auto layout=std::make_shared<MixedLayout>();
 set.shape=shape;set.mixed=layout;
 std::array<SceneImage,5> images{};
 std::array<VkImageView,5> views{};
 for(unsigned i=0;i<images.size();++i){
  VkImageCreateInfo image{};
  image.imageType=VK_IMAGE_TYPE_2D;image.extent={16,8,1};
  image.format=i<3?VK_FORMAT_R8G8B8A8_UNORM:VK_FORMAT_D24_UNORM_S8_UINT;
  image.usage=VK_IMAGE_USAGE_SAMPLED_BIT|
              (i<3?VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT:VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
  image.samples=VK_SAMPLE_COUNT_1_BIT;image.mipLevels=image.arrayLayers=1;
  const auto source=fake<VkImage>(9860+i);
  device.targets.image(source,image);
  VkImageViewCreateInfo view{};
  view.image=source;view.viewType=VK_IMAGE_VIEW_TYPE_2D;view.format=image.format;
  view.subresourceRange.aspectMask=i<3?VK_IMAGE_ASPECT_COLOR_BIT:VK_IMAGE_ASPECT_DEPTH_BIT;
  view.subresourceRange.levelCount=view.subresourceRange.layerCount=1;
  views[i]=fake<VkImageView>(9870+i);
  device.targets.view(views[i],view);
  images[i]=sceneImage(device.targets,views[i],device.targets.views.at(views[i]).generation,view.subresourceRange.aspectMask);
  assert(images[i]);
 }
 auto bind=[&](unsigned slot,unsigned image){
  layout->imageMask|=1u<<slot;set.written|=1u<<slot;set.images[slot].imageView=views[image];
 };
 command.deferred=std::make_unique<DeferredRecording>();
 auto& scene=*command.deferred;
 std::copy_n(images.begin(),scene.colors.size(),scene.colors.begin());
 scene.depth=images[3];scene.depthOutput=images[4];
 auto& shader=device.shaders.sceneShaders[command.pipeline];
 shader.kind=SceneDraw::DepthCopy;shader.inputs[SceneDepth]={{0,3}};
 const ms::vkcap::RenderDraw draw{false,3,1,0,0,0};
 scene.setPass(DeferredRecording::Pass::DepthCopy);
 bind(3,4);assert(!acceptDeferredDraw(device,command,draw));
 scene.depthDraws=0;
 bind(3,3);assert(acceptDeferredDraw(device,command,draw));
 observeDeferredPass(device,command,false);
 assert(scene.copiedDepth==images[4]&&deferredDrawScopes.load()==0);
 scene.setPass(DeferredRecording::Pass::Lighting);
 shader.kind=SceneDraw::Directional;
 for(unsigned i=0;i<3;i++){shader.inputs[i]={{0,i}};}
 bind(0,0);bind(1,2);bind(2,1);
 assert(!acceptDeferredDraw(device,command,draw)); // Samples original depth where the copy is required.
 bind(3,4);assert(acceptDeferredDraw(device,command,draw)); // The two sRGB attachments may exchange slots.
 bind(1,1);bind(2,2);assert(!acceptDeferredDraw(device,command,draw));
 bind(1,2);bind(2,1);
 shader.kind=SceneDraw::Local;
 assert(acceptDeferredDraw(device,command,draw));
 shader.kind=SceneDraw::Sky;
 assert(!acceptDeferredDraw(device,command,draw)); // No observed dynamic stencil reference.
 command.stencilReference={128,128};
 assert(acceptDeferredDraw(device,command,draw));
 shader.kind=SceneDraw::Directional;
 assert(!acceptDeferredDraw(device,command,draw)); // No additional lighting after sky.
 observeDeferredPass(device,command,false);
 assert(!command.deferred&&deferredDrawScopes.load()==0&&device.deferredRoutes.count({1,1}));
 std::cout<<"Vulkan deferred scene: PASS (copied depth, reordered color views, stencil sky boundary)\n";
}
static void deferredReplayStateTrial(){
 TintDevice device;
 TintCmd command;
 auto source=std::make_shared<customShader::Graphics>();
 auto layout=std::make_shared<customShader::PipelineLayout>();
 auto images=std::make_shared<customShader::SetLayout>();
 auto uniforms=std::make_shared<customShader::SetLayout>();
 uniforms->bindings={{1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,2,VK_SHADER_STAGE_VERTEX_BIT,nullptr},
                     {4,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr}};
 layout->sets={images,uniforms};
 source->layout=layout;
 source->state.layout=fake<VkPipelineLayout>(9900);
 source->viewport.viewportCount=source->viewport.scissorCount=1;
 source->dynamicStates={VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR,VK_DYNAMIC_STATE_STENCIL_REFERENCE,
                         VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR};
 source->depth.stencilTestEnable=VK_TRUE;
 source->bindings={{1,16,VK_VERTEX_INPUT_RATE_VERTEX}};
 device.shaders.layouts[source->state.layout]=layout;
 command.deferred=std::make_unique<DeferredRecording>();
 auto& scene=*command.deferred;
 const auto logical=fake<VkDevice>(9901);
 const auto buffer=fake<VkCommandBuffer>(9902);
 auto& state=tintState();
 auto& tracked=state.commands.try_emplace(buffer,logical,TintCmd{}).first->second.second;
 static unsigned rateCalls=0;
 rateCalls=0;
 const auto rate=+[](VkCommandBuffer,const VkExtent2D*,const VkFragmentShadingRateCombinerOpKHR*){++rateCalls;};
 const auto rateHandle=sceneFragmentRateHook(reinterpret_cast<PFN>(rate));
 const VkExtent2D fragment{1,2};
 const VkFragmentShadingRateCombinerOpKHR operations[]={VK_FRAGMENT_SHADING_RATE_COMBINER_OP_REPLACE_KHR,
                                                      VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR};
 reinterpret_cast<PFN_vkCmdSetFragmentShadingRateKHR>(rateHandle)(buffer,&fragment,operations);
 assert(rateCalls==1&&tracked.fragmentRateKnown&&tracked.fragmentRate.size.height==2&&
        tracked.fragmentRate.combiners[0]==operations[0]);
 command.fragmentRate=tracked.fragmentRate;command.fragmentRateKnown=true;
 state.commands.erase(buffer);
 command.pipeline=fake<VkPipeline>(9903);
 command.vertex[1]=fake<VkBuffer>(9904);command.vertexOffset[1]=64;
 command.index=fake<VkBuffer>(9905);command.indexOffset=40;command.indexSize=100;
 command.indexType=VK_INDEX_TYPE_UINT32;
 const VkViewport view{0,0,16,8,0,1};
 command.recordedViewports.set(0,1,&view,nullptr);
 scene.scissor=VkRect2D{{2,1},{12,6}};
 command.stencilReference={128,132};
 const VkDescriptorSet sets[]={fake<VkDescriptorSet>(9906),fake<VkDescriptorSet>(9907)};
 const uint32_t offsets[]={256,1024,1536};
 assert(!rememberSceneDescriptors(scene.descriptors,device.shaders,source->state.layout,0,2,sets,2,offsets));
 assert(rememberSceneDescriptors(scene.descriptors,device.shaders,source->state.layout,0,2,sets,3,offsets));
 const ms::vkcap::RenderDraw indexed{true,18,4,9,3,-5};
 const auto first=snapshotSceneDraw(device,command,source,{},indexed);
 assert(first&&first->draw.firstInstance==3&&first->draw.baseVertex==-5&&first->draw.instances==4);
 assert(first->vertices[1]==command.vertex[1]&&first->offsets[1]==64&&first->indexSize==100&&first->indexOffset==40);
 assert(first->viewport->width==16&&first->scissor->offset.x==2&&(*first->stencil)[1]==132&&first->rate->size.height==2);
 assert(first->descriptors.offsets[0].empty()&&first->descriptors.offsets[1]==std::vector<uint32_t>({256,1024,1536}));
 const auto other=fake<VkDescriptorSet>(9908);
 const uint32_t shifted[]={2048,2560,4096};
 assert(rememberSceneDescriptors(scene.descriptors,device.shaders,source->state.layout,1,1,&other,3,shifted));
 const auto second=snapshotSceneDraw(device,command,source,{},indexed);
 assert(second&&second->descriptors.sets[0]==sets[0]&&second->descriptors.sets[1]==other);
 assert(second->descriptors.offsets[1]==std::vector<uint32_t>({2048,2560,4096})&&first->descriptors.sets[1]==sets[1]);
 command.fragmentRateKnown=false;
 assert(!snapshotSceneDraw(device,command,source,{},indexed));
 std::cout<<"Vulkan deferred replay state: PASS (per-draw dynamic offsets, viewport, scissor, stencil, rate and geometry)\n";
}
static void temporaryAttachmentFormatTrial(){
 TintDevice device;
 TintCmd command;
 command.pool=fake<VkCommandPool>(9811);
 command.targets.inlineCommands=true;
 device.unprotectedPools.insert(command.pool);
 device.families[command.pool]=2;
 device.upload.queued=true;device.upload.usedFamily=2;
 const auto image=fake<VkImage>(9812);
 const auto view=fake<VkImageView>(9813);
 VkImageCreateInfo create{};
 create.imageType=VK_IMAGE_TYPE_2D;create.extent={16,8,1};create.format=VK_FORMAT_R8G8B8A8_SRGB;
 create.samples=VK_SAMPLE_COUNT_1_BIT;create.mipLevels=create.arrayLayers=1;
 create.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
 device.targets.image(image,create);
 const VkImageViewCreateInfo shape{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,nullptr,0,image,VK_IMAGE_VIEW_TYPE_2D,
                                      create.format,{},{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}};
 device.targets.view(view,shape);
 const migoto::AttachmentRef source{gpuHandle(view),device.targets.views.at(view).generation};
 auto request=[&](std::string_view format){return requestTemporaryImage(device,command,1,"resourcecoverage",source,format);};
 assert(request("r8_typeless").error&&device.temporaryRequests.empty());
 assert(request("dxgi_format_r8g8b8a8_unorm").error&&request("r8g8b8a8_unorm").error);
 assert(device.temporaryRequests.size()==1);
 const auto linear=std::get<2>(*device.temporaryRequests.begin());
 assert(linear.format==VK_FORMAT_R8G8B8A8_UNORM&&linear.size.width==16&&linear.size.height==8);
 assert((linear.usage&(VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))==
                      (VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT));
 assert(request("").error&&device.temporaryRequests.size()==2);
 assert(device.targets.describe(view,source.generation)->format==VK_FORMAT_R8G8B8A8_SRGB);
 assert(attachmentCopyCompatible(create.format,VK_FORMAT_R8G8B8A8_UNORM));
 assert(!attachmentCopyCompatible(create.format,VK_FORMAT_B8G8R8A8_UNORM));
 static unsigned calls,barriers;
 const auto resolve=gpuCmdResolveImage.exchange(+[](VkCommandBuffer,VkImage,VkImageLayout src,VkImage,VkImageLayout dst,
                                                    uint32_t n,const VkImageResolve* region){
  assert(src==VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL&&dst==VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL&&n==1);
  assert(region->extent.width==16&&region->extent.height==8&&region->srcSubresource.layerCount==1);
  assert(barriers==1);++calls;
 });
 const auto barrier=upCmdPipelineBarrier.exchange(+[](VkCommandBuffer,VkPipelineStageFlags,VkPipelineStageFlags,VkDependencyFlags,
                  uint32_t,const VkMemoryBarrier*,uint32_t,const VkBufferMemoryBarrier*,uint32_t n,const VkImageMemoryBarrier* b){
  assert(n==2);
  if(!barriers)assert(b[0].oldLayout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  else assert(b[0].newLayout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL&&b[1].newLayout==VK_IMAGE_LAYOUT_GENERAL);
  ++barriers;
 });
 assert(!temporaryImageSpec(device,command,source,"",false,true));
 device.targets.images.at(image).samples=VK_SAMPLE_COUNT_4_BIT;
 const auto single=temporaryImageSpec(device,command,source,"",false,true);
 assert(single&&single->samples==VK_SAMPLE_COUNT_1_BIT&&!temporaryImageSpec(device,command,source,"r8g8b8a8_unorm",false,true));
 RecordedAttachmentCopy copy{};
 copy.source=image;copy.destination=fake<VkImage>(9814);copy.range=single->range;copy.extent=create.extent;
 copy.sourceLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;copy.resolve=true;
 copy.record(fake<VkCommandBuffer>(9815));
 assert(barriers==2&&calls==1);
 barriers=0;
 const auto copier=gpuCmdCopyImage.exchange(+[](VkCommandBuffer,VkImage,VkImageLayout,VkImage,VkImageLayout,
                                              uint32_t n,const VkImageCopy* rows){
  assert(n==6&&barriers==1);
  for(unsigned i=0;i<n;++i){
   const auto& r=rows[i];
   assert(r.srcSubresource.mipLevel==1+i/2&&r.dstSubresource.mipLevel==1+i/2);
   assert(r.srcSubresource.baseArrayLayer==2&&r.dstSubresource.layerCount==3);
   assert(r.extent.width==(16u>>(i/2))&&r.extent.height==(8u>>(i/2)));
   assert(r.srcSubresource.aspectMask==(i%2?VK_IMAGE_ASPECT_STENCIL_BIT:VK_IMAGE_ASPECT_DEPTH_BIT));
  }
  ++calls;
 });
 copy.resolve=false;copy.range={VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT,1,3,2,3};
 copy.record(fake<VkCommandBuffer>(9815));
 assert(calls==2&&barriers==2);
 gpuCmdCopyImage=copier;
 upCmdPipelineBarrier=barrier;gpuCmdResolveImage=resolve;
}
static void presentLayerTrial(){
 migoto::ResourceDef def;
 def.values={{"width","640"},{"height","360"},{"type","Texture2D"},{"format","DXGI_FORMAT_R16G16B16A16_FLOAT"},
             {"mode","mono"},{"msaa","1"},{"msaa_quality","0"},{"mips","1"},{"array","1"},{"bind_flags","render_target shader_resource"}};
 const auto spec=fixedColorSpec(def);
 assert(spec&&spec->format==VK_FORMAT_R16G16B16A16_SFLOAT&&spec->size.width==640&&spec->size.height==360);
 for(const auto& bad:std::map<std::string,std::string>{{"width","640px"},{"height","0"},{"msaa","4"},{"format","D32_FLOAT"},
     {"array","2"},{"mips","3"},{"filename","source.dds"},{"bind_flags","unordered_access"},{"type","Buffer"}}){
  auto other=def;other.values[bad.first]=bad.second;assert(!fixedColorSpec(other));
 }
 PresentBatch outer,left,right;
 auto draw=[](PresentBatch& batch,unsigned count){
  TextureExecution::Graphics pass{};pass.draw.count=count;
  batch.draws.emplace_back(std::move(pass));
 };
 draw(outer,1);draw(outer,6);
 draw(left,2);draw(left,3);
 draw(right,4);draw(right,5);
 outer.attachments.before={{1,1,RecordedBufferClear{}},{1,2,RecordedBufferClear{}},{2,3,RecordedBufferClear{}}};
 left.attachments.before={{0,0,RecordedTemporaryClear{}},{0,0,RecordedOutputBinding{}},{1,0,RecordedOutputBinding{}}};
 right.attachments.before=left.attachments.before;
 auto lease=std::make_shared<int>(9);
 left.pins.attachmentPins.insert(lease);
 splicePresent(outer,left,1,2);
 splicePresent(outer,right,3,3);
 assert(outer.pins.attachmentPins.count(lease)&&outer.draws.size()==6);
 for(size_t i=0;i<6;++i)assert(std::get<TextureExecution::Graphics>(outer.draws[i]).draw.count==i+1);
 const std::vector<size_t> order{1,1,1,2,3,3,3,4,6};
 assert(outer.attachments.before.size()==order.size());
 for(size_t i=0;i<order.size();++i)assert(outer.attachments.before[i].beforeDraw==order[i]);
 assert(std::holds_alternative<RecordedBufferClear>(outer.attachments.before[4].action));
 std::cout<<"Vulkan Present layer PASS (declared format and extent, child transfer ordering, retained lease)\n";
}
static void temporaryGroupBudgetTrial(){
 static uint64_t serial=10000,created=0,allocated=0,submits=0;
 const auto device=fake<VkDevice>(9910);
 const auto queue=fake<VkQueue>(9911);
 constexpr VkDeviceSize bytes=10637312;
 upGetPhysicalDeviceImageFormatProperties.store(+[](VkPhysicalDevice,VkFormat,VkImageType,VkImageTiling,
     VkImageUsageFlags,VkImageCreateFlags,VkImageFormatProperties* out)->::VkResult{
  *out={{4096,4096,1},1,1,VK_SAMPLE_COUNT_1_BIT,1ull<<30};return VK_SUCCESS;
 });
 upCreateImage.store(+[](VkDevice,const VkImageCreateInfo*,const VkAllocationCallbacks*,VkImage* out)->::VkResult{
  *out=fake<VkImage>(++serial);++created;return VK_SUCCESS;
 });
 upGetImageMemoryRequirements.store(+[](VkDevice,VkImage,VkMemoryRequirements* out){*out={bytes,4096,1};});
 upGetPhysicalDeviceFormatProperties.store(+[](VkPhysicalDevice,VkFormat,VkFormatProperties* out){*out={};});
 upAllocateMemory.store(+[](VkDevice,const VkMemoryAllocateInfo*,const VkAllocationCallbacks*,VkDeviceMemory* out)->::VkResult{
  *out=fake<VkDeviceMemory>(++serial);++allocated;return VK_SUCCESS;
 });
 upBindImageMemory.store(+[](VkDevice,VkImage,VkDeviceMemory,VkDeviceSize)->::VkResult{return VK_SUCCESS;});
 tintCreateImageView.store(+[](VkDevice,const VkImageViewCreateInfo*,const VkAllocationCallbacks*,VkImageView* out)->::VkResult{
  *out=fake<VkImageView>(++serial);return VK_SUCCESS;
 });
 tintDestroyImageView.store(+[](VkDevice,VkImageView,const VkAllocationCallbacks*){});
 tintDestroyImage.store(+[](VkDevice,VkImage,const VkAllocationCallbacks*){});
 upFreeMemory.store(+[](VkDevice,VkDeviceMemory,const VkAllocationCallbacks*){});
 upCreateCommandPool.store(+[](VkDevice,const VkCommandPoolCreateInfo*,const VkAllocationCallbacks*,VkCommandPool* out)->::VkResult{
  *out=fake<VkCommandPool>(++serial);return VK_SUCCESS;
 });
 tintAllocateCommandBuffers.store(+[](VkDevice,const VkCommandBufferAllocateInfo*,VkCommandBuffer* out)->::VkResult{
  *out=fake<VkCommandBuffer>(++serial);return VK_SUCCESS;
 });
 upBeginCommandBuffer.store(+[](VkCommandBuffer,const VkCommandBufferBeginInfo*)->::VkResult{return VK_SUCCESS;});
 upEndCommandBuffer.store(+[](VkCommandBuffer)->::VkResult{return VK_SUCCESS;});
 upCmdPipelineBarrier.store(+[](VkCommandBuffer,VkPipelineStageFlags,VkPipelineStageFlags,VkDependencyFlags,
     uint32_t,const VkMemoryBarrier*,uint32_t,const VkBufferMemoryBarrier*,uint32_t count,const VkImageMemoryBarrier*){assert(count==8||count==5);});
 upCreateFence.store(+[](VkDevice,const VkFenceCreateInfo*,const VkAllocationCallbacks*,VkFence* out)->::VkResult{
  *out=fake<VkFence>(++serial);return VK_SUCCESS;
 });
 upDestroyFence.store(+[](VkDevice,VkFence,const VkAllocationCallbacks*){});
 tintDestroyCommandPool.store(+[](VkDevice,VkCommandPool,const VkAllocationCallbacks*){});
 upQueueSubmit.store(+[](VkQueue,uint32_t,const VkSubmitInfo*,VkFence)->::VkResult{++submits;return VK_SUCCESS;});
 TintDevice dev;
 dev.shaders.physical=fake<VkPhysicalDevice>(9912);
 TintCmd command;
 command.pool=fake<VkCommandPool>(9913);
 dev.unprotectedPools.insert(command.pool);dev.families[command.pool]=0;
 dev.upload.queued=true;dev.upload.usedFamily=0;
 constexpr VkExtent2D extent{2376,1080};
 const auto pass=fake<VkRenderPass>(9914);
 const auto frame=fake<VkFramebuffer>(9915);
 command.targets={pass,frame,{{0,0},extent},1,2,0,true};
 auto& targetPass=dev.targets.passes[pass];
 targetPass.generation=1;
 auto& subpass=targetPass.subpasses.emplace_back();
 subpass.colorCount=3;
 subpass.simpleOutputs=true;
 auto& targetFrame=dev.targets.framebuffers[frame];
 targetFrame.size=extent;targetFrame.layers=1;targetFrame.generation=2;
 for(unsigned i=0;i<4;++i){
  const auto image=fake<VkImage>(9920+i);
  const auto imageView=fake<VkImageView>(9930+i);
  const auto usage=i==3?VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT:VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  const auto attachment=i==3?VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  const auto format=i==3?VK_FORMAT_D32_SFLOAT:VK_FORMAT_R8G8B8A8_UNORM;
  const auto aspect=i==3?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT;
  const VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,nullptr,0,VK_IMAGE_TYPE_2D,format,
   {extent.width,extent.height,1},1,1,VK_SAMPLE_COUNT_1_BIT,VK_IMAGE_TILING_OPTIMAL,usage,
   VK_SHARING_MODE_EXCLUSIVE,0,nullptr,VK_IMAGE_LAYOUT_UNDEFINED};
  dev.targets.image(image,ci);
  dev.targets.view(imageView,{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,nullptr,0,image,VK_IMAGE_VIEW_TYPE_2D,format,{}, {aspect,0,1,0,1}});
  targetFrame.views.emplace_back(imageView,dev.targets.views.at(imageView).generation);
  targetPass.attachments.push_back({0,format,VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_LOAD,VK_ATTACHMENT_STORE_OP_STORE,
   VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,attachment,attachment});
  if(i==3){subpass.depth={i,attachment};}else{subpass.color[i]={i,attachment};}
 }
 dev.upload.memory.memoryTypeCount=1;
 dev.upload.memory.memoryTypes[0].propertyFlags=VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
 DeferredRecording single,dual;
 const auto one=[&]{return requestTransparencyLayers(dev,command,single,1);};
 const auto two=[&]{return requestTransparencyLayers(dev,command,dual,2);};
 const auto tick=[&](uint64_t budget){
  serviceTemporaryImages(device,queue,0,dev,{},budget);
  if(dev.upload.fence){releaseUploadStaging(device,dev.upload);}
  ++dev.upload.clock;
 };
 assert(!one()&&dev.temporaryGroups.size()==1&&dev.temporaryGroups.begin()->first.size()==8);
 tick(96ull<<20);
 assert(one()&&allocated==8&&submits==1&&dev.temporaryImageBytes==8*bytes);
 const auto first=single.layers[0].material[0];
 const auto originalCreates=created;
 for(unsigned frame=0;frame<600;++frame){
  assert(one()&&!two());
  tick(128ull<<20);
 }
 assert(allocated==8&&submits==1&&created==originalCreates&&dev.temporaryImageBytes==8*bytes);
 for(unsigned frame=0;frame<121&&!two();++frame)tick(144ull<<20);
 assert(two()&&allocated==13&&submits==2&&dev.temporaryImageBytes==13*bytes);
 assert(dual.layers[0].material[0]==first&&dual.layers[0].material[0]!=dual.layers[1].material[0]);
 assert(dual.layers[0].depth!=dual.layers[1].depth&&dual.layers[0].depthSample==dual.layers[1].depthSample);
 assert(dual.layers[0].lighting==dual.layers[1].lighting&&single.layers[0].lighting==dual.layers[0].lighting);
 DeferredRecording secondMod;
 for(unsigned frame=0;frame<600;++frame){
  assert(two()&&requestTransparencyLayers(dev,command,secondMod,2));
  tick(144ull<<20);
 }
 assert(secondMod.layers[1].depth==dual.layers[1].depth);
 assert(allocated==13&&submits==2);
 // A resolution change while the previous group's references are still in flight
 // must reject the entire new group under pressure and leave the previous data resident.
 command.targets.area.extent={2200,1000};
 targetFrame.size=command.targets.area.extent;
 for(const auto& [view,generation]:targetFrame.views){
  assert(dev.targets.views.at(view).generation==generation);
  dev.targets.images.at(dev.targets.views.at(view).image).size=targetFrame.size;
 }
 const auto oldPeak=dev.temporaryImageBytes;
 DeferredRecording resized;
 for(unsigned frame=0;frame<600;++frame){
  assert(!requestTransparencyLayers(dev,command,resized,2));
  tick(144ull<<20);
 }
 assert(allocated==13&&submits==2&&dev.temporaryImageBytes==oldPeak);
 for(const auto& [key,image]:dev.temporaryImages)releaseTemporaryImage(device,dev,image.gpu);
 assert(dev.temporaryImageBytes==0);
 std::cout<<"Vulkan temporary groups: PASS (600 rejected frames without reallocating, existing layer reused, 600 ready frames)\n";
}
static void attachmentTargetTrial(){
 const auto device=fake<VkDevice>(9650);
 const auto command=fake<VkCommandBuffer>(9651);
 const auto pass=fake<VkRenderPass>(9652);
 const auto framebuffer=fake<VkFramebuffer>(9653);
 const std::array<VkImage,2> images{fake<VkImage>(9654),fake<VkImage>(9655)};
 const std::array<VkImageView,2> views{fake<VkImageView>(9656),fake<VkImageView>(9657)};
 auto& dev=tintState().devices[device];
 auto& bind=tintState().commands.try_emplace(command,device,TintCmd{}).first->second.second;
 const std::array<VkFormat,2> formats{VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_D24_UNORM_S8_UINT};
 const std::array<VkImageUsageFlags,2> usages{VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT};
 const std::array<VkImageAspectFlags,2> aspects{VK_IMAGE_ASPECT_COLOR_BIT,VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT};
 std::array<VkImageCreateInfo,2> infos{};
 for(unsigned i=0;i<2;i++){
  auto& info=infos[i];
  info.imageType=VK_IMAGE_TYPE_2D;info.format=formats[i];info.extent={64,32,1};
  info.usage=usages[i]|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;info.samples=VK_SAMPLE_COUNT_1_BIT;
  info.mipLevels=2;info.arrayLayers=2;
  captureAttachmentImage(device,images[i],info);
  VkImageViewCreateInfo view{};
  view.image=images[i];view.viewType=VK_IMAGE_VIEW_TYPE_2D;view.format=formats[i];view.subresourceRange={aspects[i],1,1,1,1};
  dev.targets.view(views[i],view);
 }
 const std::array<VkAttachmentDescription,2> definitions{{
  {0,formats[0],VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_STORE,
   VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
  {0,formats[1],VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_STORE,
   VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_STORE,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL}
 }};
 const VkAttachmentReference color{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
 const VkAttachmentReference depth{1,VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
 const VkSubpassDescription subpass{0,VK_PIPELINE_BIND_POINT_GRAPHICS,0,nullptr,1,&color,nullptr,&depth,0,nullptr};
 const std::array<VkSubpassDescription,2> subpasses{subpass,subpass};
 const VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,nullptr,0,2,definitions.data(),2,subpasses.data(),0,nullptr};
 captureRenderPass(device,rp,pass);
 const VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,nullptr,0,pass,2,views.data(),32,16,1};
 dev.targets.framebuffer(framebuffer,fb);
 const VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,pass,framebuffer,{{0,0},{32,16}},0,nullptr};
 captureAttachmentPass(command,&begin,VK_SUBPASS_CONTENTS_INLINE);
 const auto live=dev.targets.target(bind.targets,0);
 assert(live&&live->image==images[0]&&live->view==views[0]&&live->size.width==32&&live->imageSize.width==64&&
        live->range.baseMipLevel==1&&live->range.baseArrayLayer==1&&live->layout==color.layout&&live->usage==infos[0].usage);
 assert(dev.targets.target(bind.targets,{ })->format==formats[1]);
 assert(!dev.targets.target(bind.targets,1));
 migoto::Engine ini;
 ini.load({{"","[ResourceSaved.Color]\n[TextureOverrideAttachment]\nhash = 11223344\n"
               "pre ResourceSaved.Color = ref o0\ndraw = rt_width, rt_height\n"
               "draw = ResourceSaved.Color->width, oD->height\ndraw = ResourceSaved.Color->mips, o0->array\n"
               "draw = o1->width, o1->height\n"}},true);
 migoto::DrawInfo draw;
 draw.bindings["ib"]=migoto::Ref::game(0x11223344);draw.checks={"ib"};draw.live=true;
 describeRenderTarget(draw,dev,bind);
 const auto selected=ini.draw(draw);
 assert(!selected.unsupported&&selected.draws.size()==4);
 assert(selected.draws[0].args==std::vector<float>({64,32})&&selected.draws[1].args==std::vector<float>({64,32}));
 assert(selected.draws[2].args==std::vector<float>({2,2})&&selected.draws[3].args==std::vector<float>({-2,-2}));
 assert(!dev.targets.resume(bind.targets));
 auto single=rp;single.subpassCount=1;
 captureRenderPass(device,single,pass);
 captureAttachmentPass(command,&begin,VK_SUBPASS_CONTENTS_INLINE);
 attachments::ResumePass resume;
 assert(dev.targets.resume(bind.targets,&resume)&&resume.colorCount==1);
 assert(resume.definitions[0].loadOp==VK_ATTACHMENT_LOAD_OP_LOAD&&resume.definitions[0].initialLayout==color.layout);
 assert(resume.definitions[1].stencilLoadOp==VK_ATTACHMENT_LOAD_OP_LOAD&&resume.definitions[1].initialLayout==depth.layout);
 OutputBindings outputs{};
 for(auto& output:outputs){output.kind=migoto::Ref::Null;}
 outputs[3]=migoto::Ref::attached({gpuHandle(live->view),live->viewGeneration});
 attachments::ResumePass offscreen;
 customShader::RenderTargetLayout offscreenLayout;
 const auto& frame=dev.targets.framebuffers.at(framebuffer);
 assert(!independentOutputRecipe(dev.targets,bind.targets,frame,outputs,offscreen,offscreenLayout));
 assert(offscreen.definitions.size()==1&&offscreen.colorCount==4&&offscreen.color[0].attachment==VK_ATTACHMENT_UNUSED&&
        offscreen.color[3].attachment==0&&offscreen.depth.attachment==VK_ATTACHMENT_UNUSED);
 assert(offscreenLayout.formats.color[3]==formats[0]&&offscreenLayout.formats.depth==VK_FORMAT_UNDEFINED);
 auto lightingOutputs=outputs;
 const auto depthView=dev.targets.target(bind.targets,{});
 lightingOutputs[8]=migoto::Ref::attached({gpuHandle(depthView->view),depthView->viewGeneration});
 auto& trackedDepth=dev.targets.passes.at(pass).subpasses.front().depth;
 for(const auto layout:{VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL}){
  trackedDepth.layout=layout;
  attachments::ResumePass lighting;
  customShader::RenderTargetLayout lightingTarget;
  assert(!independentOutputRecipe(dev.targets,bind.targets,frame,lightingOutputs,lighting,lightingTarget));
  assert(lighting.depth.layout==layout&&(lightingTarget.readOnlyAspects&VK_IMAGE_ASPECT_DEPTH_BIT));
  assert(bool(lightingTarget.readOnlyAspects&VK_IMAGE_ASPECT_STENCIL_BIT)==(layout==VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL));
  assert(lighting.dependencies.front().dstAccessMask&VK_ACCESS_SHADER_READ_BIT);
 }
 trackedDepth.layout=depth.layout;
 customShader::Interface fragment;
 fragment.output[{3,0}]=VK_FORMAT_R32G32B32A32_SFLOAT;
 std::vector<VkPipelineColorBlendAttachmentState> writes(4);
 writes[3].colorWriteMask=15;
 customShader::validateIndependentColor(offscreenLayout,fragment,writes,false);
 fragment.output[{3,0}]=VK_FORMAT_R32G32B32A32_UINT;
 bool rejectedOutput=false;
 try{customShader::validateIndependentColor(offscreenLayout,fragment,writes,false);}
 catch(const std::runtime_error&){rejectedOutput=true;}
 assert(rejectedOutput);
 customShader::RenderTargetLayout lightingMrt;
 lightingMrt.formats.color={VK_FORMAT_B10G11R11_UFLOAT_PACK32,VK_FORMAT_B10G11R11_UFLOAT_PACK32};
 const VkPipelineColorBlendAttachmentState nativeBlend{VK_TRUE,VK_BLEND_FACTOR_ONE,VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
  VK_BLEND_OP_ADD,VK_BLEND_FACTOR_ONE,VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,VK_BLEND_OP_ADD,15};
 const std::vector<VkPipelineColorBlendAttachmentState> nativeWrites(2,nativeBlend);
 customShader::Interface pointLight;
 pointLight.output[{0,0}]=VK_FORMAT_R32G32B32A32_SFLOAT;
 customShader::validateIndependentColor(lightingMrt,pointLight,nativeWrites,false,&lightingMrt.formats);
 auto passesColorValidation=[&](const customShader::Attachments* inherited){
  try{customShader::validateIndependentColor(lightingMrt,pointLight,nativeWrites,false,inherited);return true;}
  catch(const std::runtime_error&){return false;}
 };
 assert(!passesColorValidation(nullptr));
 pointLight.output[{1,0}]=VK_FORMAT_R32G32B32_SFLOAT; // Declared MRT requires alpha for its blend factors.
 assert(!passesColorValidation(&lightingMrt.formats));
 customShader::Graphics sourcePipeline;
 sourcePipeline.attachments.color={formats[0]};
 sourcePipeline.blends.resize(1);
 sourcePipeline.blends[0].colorWriteMask=15;
 sourcePipeline.blend.attachmentCount=1;
 sourcePipeline.samples.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
 auto module=std::make_shared<customShader::Stage>();
 module->code={0x07230203u};
 for(auto& stage:sourcePipeline.stages){
  stage.module=module;stage.entry="main";
  std::call_once(stage.reflectionOnce,[]{});
 }
 auto replacement=std::make_shared<customShader::Stage>();
 replacement->code=module->code;
 replacement->bindings.output[{3,0}]=VK_FORMAT_R32G32B32A32_SFLOAT;
 auto shader=std::make_shared<customShader::Shader>();
 shader->fragment=replacement;
 const customShader::RenderTarget targetLayout{offscreenLayout,fake<VkRenderPass>(9674)};
 customShader::BuildApi builder;
 builder.properties=+[](VkPhysicalDevice,VkPhysicalDeviceProperties* properties){
  properties->limits.maxColorAttachments=properties->limits.maxFragmentOutputAttachments=8;
 };
 builder.format=+[](VkPhysicalDevice,VkFormat,VkFormatProperties* properties){
  properties->optimalTilingFeatures=VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
 };
 builder.createModule=+[](VkDevice,const VkShaderModuleCreateInfo*,const VkAllocationCallbacks*,VkShaderModule* out){
  *out=fake<VkShaderModule>(9675);return VK_SUCCESS;
 };
 builder.destroyModule=+[](VkDevice,VkShaderModule,const VkAllocationCallbacks*){};
 builder.createPipeline=+[](VkDevice,VkPipelineCache,uint32_t count,const VkGraphicsPipelineCreateInfo* info,
                              const VkAllocationCallbacks*,VkPipeline* out){
  assert(count==1&&info->renderPass==fake<VkRenderPass>(9674)&&info->subpass==0);
  assert(info->pColorBlendState->attachmentCount==4&&info->pColorBlendState->pAttachments[3].colorWriteMask==15);
  assert(!info->pDepthStencilState);
  *out=fake<VkPipeline>(9676);return VK_SUCCESS;
 };
 builder.destroyPipeline=+[](VkDevice,VkPipeline,const VkAllocationCallbacks*){};
 const auto pipeline=customShader::create(device,fake<VkPhysicalDevice>(9677),false,sourcePipeline,{shader},builder,&targetLayout);
 assert(pipeline.handle==fake<VkPipeline>(9676)&&pipeline.reason.empty());
 shader->state.depthTouched=true;shader->state.depthEnable=false;
 auto offscreenDepth=[&](){return customShader::create(device,fake<VkPhysicalDevice>(9677),false,sourcePipeline,{shader},builder,&targetLayout);};
 assert(offscreenDepth().handle==fake<VkPipeline>(9676));
 // A depth-disabled color probe can inherit dynamic stencil state from the game.
 sourcePipeline.dynamicStates={VK_DYNAMIC_STATE_STENCIL_REFERENCE,VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
                               VK_DYNAMIC_STATE_STENCIL_WRITE_MASK};
 sourcePipeline.dynamic.dynamicStateCount=3;
 assert(offscreenDepth().handle==fake<VkPipeline>(9676));
 shader->state.stencilEnable=true;
 assert(offscreenDepth().reason=="离屏模板操作缺少模板附件");
 shader->state.stencilEnable.reset();
 shader->state.depthEnable=true;
 assert(!offscreenDepth().handle);
 shader->state.depthEnable.reset();shader->state.depthTouched=false;
 auto stencilTarget=targetLayout;
 stencilTarget.layout.formats.depth=stencilTarget.layout.formats.stencil=VK_FORMAT_D24_UNORM_S8_UINT;
 builder.properties=+[](VkPhysicalDevice,VkPhysicalDeviceProperties* properties){
  properties->limits.maxColorAttachments=properties->limits.maxFragmentOutputAttachments=8;
  properties->limits.framebufferDepthSampleCounts=properties->limits.framebufferStencilSampleCounts=VK_SAMPLE_COUNT_1_BIT;
 };
 builder.format=+[](VkPhysicalDevice,VkFormat,VkFormatProperties* properties){
  properties->optimalTilingFeatures=VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT|VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
 };
 builder.createPipeline=+[](VkDevice,VkPipelineCache,uint32_t,const VkGraphicsPipelineCreateInfo* info,
                            const VkAllocationCallbacks*,VkPipeline* out){
  assert(info->pDepthStencilState->stencilTestEnable);
  assert(info->pDynamicState->dynamicStateCount==1&&info->pDynamicState->pDynamicStates[0]==VK_DYNAMIC_STATE_STENCIL_REFERENCE);
  *out=fake<VkPipeline>(9676);return VK_SUCCESS;
 };
 sourcePipeline.dynamicStates={VK_DYNAMIC_STATE_STENCIL_REFERENCE};
 sourcePipeline.dynamic.dynamicStateCount=1;
 sourcePipeline.depthPresent=true;
 sourcePipeline.depth.stencilTestEnable=VK_TRUE;
 shader->state.depthMerge=shader->state.depthTouched=true;
 shader->state.depthWrite=true;
 auto mergedDepth=[&]{return customShader::create(device,fake<VkPhysicalDevice>(9677),false,sourcePipeline,{shader},builder,&stencilTarget);};
 assert(mergedDepth().handle);
 shader->state.stencilRef=0;
 assert(!mergedDepth().handle);
 shader->state.stencilRef.reset();
 stencilTarget.layout.readOnlyAspects=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
 assert(!mergedDepth().handle);
 shader->state.depthWrite=false;
 assert(mergedDepth().handle);
 sourcePipeline.depth.front.writeMask=255;
 sourcePipeline.depth.front.passOp=VK_STENCIL_OP_REPLACE;
 assert(!mergedDepth().handle);
 sourcePipeline.depth.front.passOp=VK_STENCIL_OP_KEEP;
 sourcePipeline.dynamicStates.push_back(VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR);
 sourcePipeline.dynamic.dynamicStateCount=2;
 assert(!mergedDepth().handle);
 sourcePipeline.attachments.legacyWithoutRateAttachment=dev.shaders.attachments.at(pass).front().legacyWithoutRateAttachment;
 assert(sourcePipeline.attachments.legacyWithoutRateAttachment);
 builder.createPipeline=+[](VkDevice,VkPipelineCache,uint32_t,const VkGraphicsPipelineCreateInfo* info,
                            const VkAllocationCallbacks*,VkPipeline* out){
  const auto* dynamic=info->pDynamicState;
  assert(dynamic&&dynamic->dynamicStateCount==2&&dynamic->pDynamicStates[0]==VK_DYNAMIC_STATE_STENCIL_REFERENCE&&
         dynamic->pDynamicStates[1]==VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR);
  *out=fake<VkPipeline>(9676);
  return VK_SUCCESS;
 };
 assert(mergedDepth().handle);
 stencilTarget.layout.samples=VK_SAMPLE_COUNT_4_BIT;
 auto differentRateSamples=mergedDepth();
 assert(!differentRateSamples.handle&&differentRateSamples.reason.find("无法继承原版片段着色率")!=std::string::npos);
 const auto extraImage=fake<VkImage>(9668);
 const auto extraView=fake<VkImageView>(9669);
 auto extra=infos[0];extra.samples=VK_SAMPLE_COUNT_4_BIT;extra.mipLevels=1;
 dev.targets.image(extraImage,extra);
 const VkImageViewCreateInfo external{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,nullptr,0,extraImage,VK_IMAGE_VIEW_TYPE_2D,
                                      extra.format,{}, {VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}};
 dev.targets.view(extraView,external);
 outputs[4]=migoto::Ref::attached({gpuHandle(extraView),dev.targets.views.at(extraView).generation});
 outputs[4].attachmentLease=std::make_shared<char>(0);
 attachments::ResumePass mixedSamples;
 customShader::RenderTargetLayout mixedLayout;
 assert(independentOutputRecipe(dev.targets,bind.targets,frame,outputs,mixedSamples,mixedLayout));
 dev.targets.passes.at(pass).attachments[1].stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
 assert(!dev.targets.resume(bind.targets));
 dev.targets.passes.at(pass).attachments[1].stencilStoreOp=VK_ATTACHMENT_STORE_OP_STORE;
 captureAttachmentPass(command,&begin,VK_SUBPASS_CONTENTS_INLINE,false);
 assert(!dev.targets.resume(bind.targets));
 captureRenderPass(device,rp,pass);
 captureAttachmentPass(command,&begin,VK_SUBPASS_CONTENTS_INLINE);
 advanceAttachmentPass(command,VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
 assert(ini.draw(draw).unsupported);
 captureAttachmentPass(command,&begin,VK_SUBPASS_CONTENTS_INLINE);
 dev.targets.images.erase(images[0]);
 dev.targets.image(images[0],infos[0]);
 assert(!dev.targets.target(bind.targets,0)); // Old views cannot resolve a recycled image handle.
 assert(ini.draw(draw).unsupported);
 captureAttachmentPass(command,nullptr,VK_SUBPASS_CONTENTS_INLINE);
 assert(!dev.targets.target(bind.targets,{}));

 const auto swapchain=fake<VkSwapchainKHR>(9658);
 VkSwapchainCreateInfoKHR swap{};
 swap.imageFormat=formats[0];swap.imageExtent={32,16};swap.imageArrayLayers=1;swap.imageUsage=usages[0];
 dev.targets.swapchain(swapchain,swap);
 dev.targets.swapchainImages(swapchain,images.data(),1);
 VkImageViewCreateInfo backView{};
 backView.image=images[0];backView.viewType=VK_IMAGE_VIEW_TYPE_2D;backView.format=formats[0];
 backView.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
 dev.targets.view(views[0],backView);
 dev.targets.framebuffer(framebuffer,fb);
 captureAttachmentPass(command,&begin,VK_SUBPASS_CONTENTS_INLINE);
 const auto back=dev.targets.backBuffer(bind.targets);
 assert(back&&back->view==views[0]&&back->usage==usages[0]);
 dev.targets.swapchainImages(swapchain,images.data(),1);
 assert(dev.targets.describe(back->view,back->viewGeneration)); // A repeat query keeps views and saved refs valid.
 migoto::Engine backBufferIni;
 backBufferIni.load({{"","[ResourceBackBuffer]\n[TextureOverrideBackBuffer]\nhash = 11223344\n"
     "pre ResourceBackBuffer = ref bb\ndraw = RealSwapChain->width, ResourceBackBuffer->height\n"
     "clear = SwapChain 0.5\n"}},true);
 describeRenderTarget(draw,dev,bind);
 const auto identified=backBufferIni.draw(draw);
 assert(!identified.unsupported&&identified.draws.size()==1&&identified.clears.size()==1);
 assert(identified.draws[0].args==std::vector<float>({32,16}));
 assert(identified.clears.front().view.view==gpuHandle(views[0]));
 dev.targets.forgetSwapchain(swapchain);
 assert(!dev.targets.describe(back->view,back->viewGeneration)&&!dev.targets.backBuffer(bind.targets));
 const auto unavailable=backBufferIni.draw(draw);
 assert(unavailable.unsupported&&unavailable.unsupportedCommands.front().find("交换链图像")!=std::string::npos);
 tintState().commands.erase(command);tintState().devices.erase(device);
 std::cout<<"Vulkan attachment tracking: PASS (subpass, mip and layer, generation, dimensions, swapchain backbuffer)\n";
}
static void attachmentPreservationTrial(){
 const auto device=fake<VkDevice>(26001);
 const auto command=fake<VkCommandBuffer>(26002);
 const auto pool=fake<VkCommandPool>(26003);
 const auto pass=fake<VkRenderPass>(26004);
 const auto framebuffer=fake<VkFramebuffer>(26005);
 auto& dev=tintState().devices[device];
 auto& bind=tintState().commands.try_emplace(command,device,TintCmd{pool}).first->second.second;
 dev.upload.queued=true;
 dev.families[pool]=dev.upload.usedFamily;
 dev.unprotectedPools.insert(pool);
 constexpr auto colorLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
 constexpr auto depthLayout=VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL;
 const VkAttachmentReference colors[]={{0,colorLayout},{1,colorLayout}};
 const VkAttachmentReference depth{2,depthLayout};
 const VkSubpassDescription subpass{0,VK_PIPELINE_BIND_POINT_GRAPHICS,0,nullptr,2,colors,nullptr,&depth,0,nullptr};
 const VkAttachmentDescription info[]={
  {0,VK_FORMAT_B10G11R11_UFLOAT_PACK32,VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_STORE,
   VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,VK_IMAGE_LAYOUT_UNDEFINED,colorLayout},
  {0,VK_FORMAT_B10G11R11_UFLOAT_PACK32,VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_NONE,
   VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,VK_IMAGE_LAYOUT_UNDEFINED,colorLayout},
  {0,VK_FORMAT_D24_UNORM_S8_UINT,VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_LOAD,VK_ATTACHMENT_STORE_OP_NONE,
   VK_ATTACHMENT_LOAD_OP_LOAD,VK_ATTACHMENT_STORE_OP_NONE,depthLayout,depthLayout}
 };
 dev.targets.pass(pass,VkRenderPassCreateInfo{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,nullptr,0,3,info,1,&subpass,0,nullptr});
 std::array<VkImageView,3> views{};
 for(unsigned i=0;i<views.size();i++){
  const auto image=fake<VkImage>(26006+i);
  views[i]=fake<VkImageView>(26009+i);
  VkImageCreateInfo imageInfo{};
  imageInfo.imageType=VK_IMAGE_TYPE_2D;imageInfo.format=info[i].format;imageInfo.extent={16,16,1};
  imageInfo.mipLevels=imageInfo.arrayLayers=1;imageInfo.samples=VK_SAMPLE_COUNT_1_BIT;
  imageInfo.usage=i<2?VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT:VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
  dev.targets.image(image,imageInfo);
  VkImageViewCreateInfo view{};
  view.image=image;view.viewType=VK_IMAGE_VIEW_TYPE_2D;view.format=imageInfo.format;
  view.subresourceRange={attachments::imageAspects(view.format),0,1,0,1};
  dev.targets.view(views[i],view);
 }
 const VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,nullptr,0,pass,3,views.data(),16,16,1};
 dev.targets.framebuffer(framebuffer,fb);
 VkClearValue clears[2]{};
 const VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,pass,framebuffer,{{0,0},{16,16}},2,clears};
 assert(!captureAttachmentPass(command,&begin,VK_SUBPASS_CONTENTS_INLINE));
 assert(!dev.targets.resume(bind.targets)&&dev.targets.canPreserve(bind.targets));
 auto& depthInfo=dev.targets.passes.at(pass).attachments[2];
 depthInfo.stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
 assert(!dev.targets.canPreserve(bind.targets));
 depthInfo.stencilStoreOp=VK_ATTACHMENT_STORE_OP_NONE;
 auto& depthImage=dev.targets.images.at(fake<VkImage>(26008));
 depthImage.exclusive=false;
 assert(!dev.targets.canPreserve(bind.targets));
 depthImage.exclusive=true;

 static std::vector<uintptr_t> events;
 static unsigned created;
 events.clear();created=0;
 const auto prevCreate=gpuCreateRenderPass.exchange(+[](VkDevice,const VkRenderPassCreateInfo* def,const VkAllocationCallbacks*,VkRenderPass* out){
  const unsigned index=created++;
  assert(index<3&&def->attachmentCount==3&&def->subpassCount==1&&def->pSubpasses->colorAttachmentCount==2);
  const auto* at=def->pAttachments;
  assert(at[0].loadOp==(index==1?VK_ATTACHMENT_LOAD_OP_CLEAR:VK_ATTACHMENT_LOAD_OP_LOAD));
  assert(at[1].initialLayout==(index==1?VK_IMAGE_LAYOUT_UNDEFINED:VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL));
  assert(at[1].storeOp==(index==2?VK_ATTACHMENT_STORE_OP_NONE:VK_ATTACHMENT_STORE_OP_STORE));
  assert(at[2].stencilLoadOp==VK_ATTACHMENT_LOAD_OP_LOAD);
  assert(at[2].stencilStoreOp==(index==2?VK_ATTACHMENT_STORE_OP_NONE:VK_ATTACHMENT_STORE_OP_STORE));
  *out=fake<VkRenderPass>(26020+index);
  return VK_SUCCESS;
 });
 const auto prevDestroy=gpuDestroyRenderPass.exchange(+[](VkDevice,VkRenderPass pass,const VkAllocationCallbacks*){events.push_back(gpuHandle(pass));});
 const auto prevBegin=gpuCmdBeginRenderPass.exchange(+[](VkCommandBuffer,const VkRenderPassBeginInfo* info,VkSubpassContents contents){
  assert(contents==VK_SUBPASS_CONTENTS_INLINE);
  const auto handle=gpuHandle(info->renderPass);
  assert(info->pClearValues);
  assert(info->clearValueCount==((handle==26004||handle==26021)?2u:3u));
  if(handle==26020||handle==26022){
   assert(info->pClearValues[2].depthStencil.depth==0&&info->pClearValues[2].depthStencil.stencil==0);
  }
  events.push_back(handle);
 });
 const auto prevEnd=gpuCmdEndRenderPass.exchange(+[](VkCommandBuffer){events.push_back(1);});
 const auto prevBarrier=upCmdPipelineBarrier.exchange(+[](VkCommandBuffer,VkPipelineStageFlags src,VkPipelineStageFlags dst,
     VkDependencyFlags,uint32_t count,const VkMemoryBarrier* barrier,uint32_t,const VkBufferMemoryBarrier*,uint32_t,const VkImageMemoryBarrier*){
  assert(src==VK_PIPELINE_STAGE_ALL_COMMANDS_BIT&&dst==src&&count==1&&barrier->srcAccessMask&VK_ACCESS_MEMORY_WRITE_BIT);
  events.push_back(2);
 });
 const auto prevBeginQuery=gpuCmdBeginQuery.exchange(+[](VkCommandBuffer,VkQueryPool,uint32_t,VkQueryControlFlags){});
 const auto prevEndQuery=gpuCmdEndQuery.exchange(+[](VkCommandBuffer,VkQueryPool,uint32_t){});
 assert(requestResumePass(dev,bind));
 serviceResumedPasses(device,dev);
 assert(created==3&&requestResumePass(dev,bind)); // A pass begun with NONE cannot be interrupted retroactively.
 resourceOnCmdBeginRenderPass(command,&begin,VK_SUBPASS_CONTENTS_INLINE);
 assert(bind.preservedPass&&!requestResumePass(dev,bind));
 const AttachmentTransferScope scope{framebuffer,bind.targets.area,bind.preservedPass};
 for(unsigned i=0;i<2;i++){
  gpuCmdEndRenderPass.load()(command);
  RecordedOutputBinding{scope}.record(command);
 }
 resourceOnCmdEndRenderPass(command);
 assert((events==std::vector<uintptr_t>{26021,1,2,26020,1,2,26020,1,2,26022,1}));
 assert(!bind.targets.pass&&!bind.preservedPass&&bind.attachmentPins.size()==1);
 dev.upload.clock+=9;
 events.clear();
 resourceOnCmdBeginRenderPass(command,&begin,VK_SUBPASS_CONTENTS_INLINE);
 resourceOnCmdEndRenderPass(command);
 assert((events==std::vector<uintptr_t>{26004,1}));

 for(const auto& entry:dev.resumedPasses){destroyResumedPass(device,*entry.second);}
 assert((events==std::vector<uintptr_t>{26004,1,26020,26021,26022}));
 tintState().commands.erase(command);
 tintState().devices.erase(device);
 gpuCreateRenderPass.store(prevCreate);gpuDestroyRenderPass.store(prevDestroy);
 gpuCmdBeginRenderPass.store(prevBegin);gpuCmdEndRenderPass.store(prevEnd);upCmdPipelineBarrier.store(prevBarrier);
 gpuCmdBeginQuery.store(prevBeginQuery);gpuCmdEndQuery.store(prevEndQuery);
}
static void recordedStoreTrial(){
 using namespace ms::vkcap;
 auto& tracker=T();
 const auto restore=tracker.hotReload;
 tracker.hotReload=true;
 const auto command=fake<VkCommandBuffer>(9661);
 constexpr uint64_t buffer=9662,memory=9663,pipeline=9664,layout=9665,shape=9666,set=9667,pool=9668;
 tracker.created(buffer,32,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT);
 tracker.allocatedDedicatedBuffer(memory,buffer);
 tracker.bound(buffer,memory,0);
 tracker.pipelineCreated(pipeline,layout,{});
 tracker.descriptorLayout(shape,{{0,0}},{{0,1}});
 tracker.descriptorAllocated(set,pool,shape);
 tracker.descriptorWrite(set,0,0,{ResourceKind::Constant,buffer,8,8});
 const auto id=gpuHandle(command);
 const uint32_t dynamic=8;
 tracker.bindPipeline(id,false,pipeline);
 tracker.bindDescriptors(id,false,layout,0,&set,1,&dynamic,1);
 TintDevice device;
 TintCmd bind;
 bind.layout=fake<VkPipelineLayout>(layout);
 auto descriptor=std::make_shared<customShader::SetLayout>();
 descriptor->bindings.push_back({0,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr});
 auto pipelineLayout=std::make_shared<customShader::PipelineLayout>();
 pipelineLayout->sets.push_back(descriptor);
 device.shaders.layouts.emplace(bind.layout,pipelineLayout);

 const std::string ini=R"ini(
[Constants]
global persist $count = 0
[ResourceSaved]
[ResourceGameIB]
[ResourceMesh]
[TextureOverrideStore]
hash = 11223344
ResourceSaved = ref ps-cb0
store = $count, ResourceSaved, 1
ResourceGameIB = ref ib
ib = ResourceMesh
drawindexed = $count, 0, 0
ib = ref ResourceGameIB
)ini";
 migoto::Engine raw;
 raw.load({{"",ini}},true);
 raw.start();
 migoto::DrawInfo draw;
 draw.live=true;draw.bindings["ib"]=migoto::Ref::game(0x11223344);draw.checks={"ib"};
 describeDrawBuffers(draw,device,bind,command,raw);
 const auto field=draw.bufferAt("ps-cb0");
 assert(!draw.bufferAt("vs-cb0").buffer&&field.buffer&&field.buffer.offset==16&&field.buffer.size==8);
 draw.bindings["ps-cb0"]=field; // The original INI adapter captures this identity with the descriptor.
 const std::array<float,2> values{2,3};
 tracker.updated(id,buffer,16,sizeof(values),values.data());
 const auto rawPlan=raw.draw(draw);
 assert(!rawPlan.unsupported&&rawPlan.draws.size()==1&&rawPlan.draws[0].args[0]==3);

 ms::LogicSpec spec;
 spec.files.push_back({"","",ini});
 spec.resources={{"resourcemesh","mesh"}};
 spec.parts["Body"]={{"ib","Body","ib"}};
 ms::LogicDriver packed(spec,{},ms::LogicDriver::Source::Live);
 draw.bindings.erase("ps-cb0"); // The packed model resolves only the requested descriptor.
 describeDrawBuffers(draw,device,bind,command,packed.core());
 assert(!packed.drawLive("Body",draw).signature.empty()&&packed.value("$count")==3);
 tracker.updated(id,buffer,20,4,nullptr);
 assert(!packed.drawLive("Body",draw).unsupported.empty()&&packed.value("$count")==3);
 tracker.descriptorPoolReset(pool);
 tracker.descriptorLayoutDestroyed(shape);
 tracker.pipelineDestroyed(pipeline);
 tracker.beginCommands(id);
 tracker.freedMemory(memory);
 tracker.destroyed(buffer);
 tracker.hotReload=restore;
 std::cout<<"Vulkan INI store: PASS (recorded descriptor contents, dynamic offsets, both draw paths and rollback)\n";
}
static void texFxLifecycleTrial(){
 const std::string root="third_party/gimi-libraries/Libraries/TexFx/";
 ms::vkhook::LibraryPacks libraries{};
 for(const auto* file:{"Config.ini","Main.ini","hic_sunt_dracones/DiffusePixelShaderRegex.ini",
                       "hic_sunt_dracones/OutlinePixelShaderRegex.ini","hic_sunt_dracones/LegacyCommands.ini",
                       "hic_sunt_dracones/TransparencyDriver.ini"}){
  libraries[0].files.push_back({"texfx",{root+file,ms::text(root+file),true}});
 }
 const auto effects=ms::vkhook::texFxEffects(libraries);
 assert(effects);
 const std::string source=R"ini(
[Constants]
global persist $changed = 0
[ResourceIB]
[ResourceMask]
[ResourceOutline]
[ResourceAlias]
[ResourceCallerIB]
[ResourceIndependentIB]
[TextureOverrideA]
hash = 11223344
handling = skip
ResourceCallerIB = ref ib
ib = ResourceIB
$\TexFx\alpha = 1
$\TexFx\glow = 0.5
$\TexFx\bloom = 0.75
$\TexFx\hue = 0.125
$\TexFx\sat = -0.25
$\TexFx\val = 0.375
run = CommandList\TexFx\FO.E
run = CommandList\TexFx\BFT.E
ps-t69 = ResourceMask
ps-t70 = ResourceOutline
run = CommandList\TexFx\T
drawindexed = 3, 0, 0
ps-t69 = null
run = CommandList\TexFx\ForceOutline.Disable
run = CommandList\TexFx\BackFaceTransparency.Disable
drawindexed = 3, 3, 0
ib = ref ResourceCallerIB
post ib = ResourceIB
post drawindexed = 3, 6, 0
[TextureOverrideB]
hash = 11223345
handling = skip
ib = ResourceIB
drawindexed = 3, 0, 0
[TextureOverrideC]
hash = 11223346
handling = skip
ib = ResourceIB
run = CommandList\TexFx\FO.Enable
ps-t69 = ResourceMask
drawindexed = 3, 0, 0
[TextureOverrideD]
hash = 11223347
handling = skip
ib = ResourceIB
run = CommandList\TexFx\ForceOutline.Enable
ps-t70 = ResourceOutline
drawindexed = 3, 0, 0
run = CommandList\TexFx\FO.D
drawindexed = 3, 3, 0
run = CommandList\TexFx\FO.Disable
drawindexed = 3, 6, 0
[TextureOverrideLayers]
hash = 11223349
handling = skip
ib = ResourceIB
x70 = -10
drawindexed = 3, 0, 0
run = CommandList\TexFx\FO.Enable
x70 = -20
drawindexed = 3, 3, 0
x70 = -11
drawindexed = 3, 6, 0
x69 = x69 + 1
x70 = -10
drawindexed = 3, 9, 0
x70 = 0
[TextureOverrideComponent]
hash = 1122334a
handling = skip
ib = ResourceIB
ps-t69 = ResourceMask
$\TexFx\alpha = 0.625
run = CommandList\TexFx\BFT.Enable
run = CommandList\TexFx\ForceOutline.Enable
$\TexFx\_1 = 6
$\TexFx\_2 = 12
$\TexFx\_3 = -2
run = CommandList\TexFx\C.1
ps-t69 = null
$\TexFx\_1 = 3
run = CommandList\TexFx\ComponentNatlan.0
run = CommandList\TexFx\CNat.1
drawindexed = 3, 21, 0
[TextureOverrideLegacyTransparency]
hash = 1122334b
handling = skip
ib = ResourceIB
$\TexFx\alpha = 0.25
run = CommandList\TexFx\TransparencyNatlan.1
drawindexed = 3, 0, 0
[TextureOverrideTransparencyRange]
hash = 1122334c
handling = skip
ib = ResourceIB
ps-t69 = ResourceMask
$\TexFx\alpha = 0.375
$\TexFx\_1 = 6
$\TexFx\_2 = 9
$\TexFx\_3 = -1
run = CommandList\TexFx\BFT.Enable
run = CommandList\TexFx\T.1
$\TexFx\_2 = 99
drawindexedinstanced = 12, 4, 6, -1, 7
drawindexedinstanced = 3, 4, 21, -1, 7
ps-t69 = ResourceOutline
drawindexedinstanced = 6, 4, 9, -1, 7
$\TexFx\_1 = 0
$\TexFx\_2 = 0
$\TexFx\_3 = 0
[ShaderOverrideTransparency]
allow_duplicate_hash = true
hash = 1122334d
handling = skip
ib = ResourceIB
$\TexFx\alpha = 0.375
run = CommandList\TexFx\T
drawindexed = 3, 0, 0
[TextureOverrideIndependentLayer]
hash = 1122334e
handling = skip
ib = ResourceIndependentIB
ps-t69 = ResourceMask
ps-t0 = ResourceOutline
run = CommandList\TexFx\BFT.E
run = CommandList\TexFx\T
ib = ResourceIB
ps-t69 = null
ps-t0 = null
drawindexed = 3, 0, 0
[TextureOverridePackedLayer]
hash = 1122334f
handling = skip
ResourceCallerIB = ref ib
ib = ResourceIndependentIB
ps-t0 = ResourceOutline
ps-t69 = ResourceMask
drawindexed = 0, 0, 0
$\TexFx\_1 = 6
$\TexFx\_2 = 9
$\TexFx\_3 = -1
run = CommandList\TexFx\T.1
ib = ResourceIB
ps-t0 = ResourceMask
drawindexed = 3, 0, 0
ib = ref ResourceCallerIB
post run = CommandListPackedLayerAfter
[CommandListPackedLayerAfter]
post ib = ResourceIndependentIB
post ps-t0 = ResourceOutline
post ps-t69 = ResourceMask
post run = CommandList\TexFx\T.1
[TextureOverrideNativeLayer]
hash = 11223350
$\TexFx\alpha = 0.5
run = CommandList\TexFx\T
[TextureOverrideMaterialLayer]
hash = 11223351
handling = skip
ib = ResourceIB
ps-t69 = ResourceMask
ps-t0 = ResourceOutline
$\TexFx\alpha = 0.5
$\TexFx\_1 = 0
run = CommandList\TexFx\T
ps-t0 = ResourceMask
drawindexed = 3, 0, 0
vb0 = ResourceIndependentIB
drawindexed = 3, 3, 0
[TextureOverrideSeveralLayers]
hash = 11223352
handling = skip
ib = ResourceIB
ps-t69 = ResourceMask
$\TexFx\alpha = 0.5
$\TexFx\_1 = 12
$\TexFx\_2 = 3
$\TexFx\_3 = 0
run = CommandList\TexFx\BFT.Disable
run = CommandList\TexFx\T
$\TexFx\alpha = 0.5
$\TexFx\_1 = 3
$\TexFx\_2 = 6
run = CommandList\TexFx\BFT.Enable
run = CommandList\TexFx\T
$\TexFx\alpha = 0.5
$\TexFx\_1 = 3
$\TexFx\_2 = 18
run = CommandList\TexFx\BFT.Disable
run = CommandList\TexFx\T
drawindexed = 24, 0, 0
$\TexFx\_1 = 0
$\TexFx\_2 = 0
$\TexFx\_3 = 0
[TextureOverrideRejected]
hash = 11223348
handling = skip
ib = ResourceIB
$changed = 1
x68 = 5
ResourceAlias = ref ResourceMask
clear = o0
drawindexed = 3, 0, 0
)ini";
 auto files=*effects;
 files.insert(files.begin(),{"",source});
 migoto::Engine engine;engine.load(files,true);engine.start();
 ms::LogicSpec spec;
 spec.files.push_back({"","",source});
 spec.resources={{"resourceib","mesh"}};
 spec.parts["Body"]={{"ib","Body","ib"}};
 auto publicEffects=std::make_shared<migoto::Engine>();
 publicEffects->load(*effects,true);publicEffects->start();
 ms::LogicDriver skin(spec,{},ms::LogicDriver::Source::VulkanModel,{},publicEffects);

 auto observed=[](uint32_t hash,bool outline){
  migoto::DrawInfo d;d.live=true;d.shaderRegex=true;d.shaderRegexOutline=outline;
  d.checks={"ib"};d.bindings["ib"]=migoto::Ref::game(hash);
  const bool instanced=(hash==0x1122334a&&!outline)||hash==0x1122334c;
  d.call={{"instance_count",instanced?4.f:0.f},{"first_instance",instanced||hash==0x1122334a?7.f:0.f}};
  d.callerGeometry=migoto::DrawArguments{true,24,instanced?4u:1u,0,instanced?7u:0u,0};
  if(hash==0x1122334d){d.shaderLists.push_back("ShaderOverrideTransparency");}
  return d;
 };
 auto draw=[&](uint32_t hash,bool outline){
  const auto input=observed(hash,outline);
  migoto::DrawUndo undo;
  const auto raw=engine.draw(input,&undo);
  assert(!raw.unsupported&&raw.skip);
  const auto packed=skin.drawLive("Body",input);
  assert(!packed.original&&packed.total==raw.draws.size()&&packed.pre==raw.preDraws);
  assert(packed.effects.size()==raw.draws.size());
  for(size_t i=0;i<raw.draws.size();i++){
   assert(packed.effects[i].params==raw.draws[i].shaderRegex.params);
   assert(packed.effects[i].textures==raw.draws[i].shaderRegex.textures);
   assert(packed.effects[i].transparency==raw.draws[i].shaderRegex.transparency);
   assert(packed.effects[i].backFace==raw.draws[i].shaderRegex.backFace);
   assert(packed.effects[i].transparencyMatches==raw.draws[i].shaderRegex.transparencyMatches);
  }
  undo.commit();
  return packed;
 };
 for(bool outline:{false,true}){
  const auto a=draw(0x11223344,outline);
  assert(a.total==3&&a.pre==2);
  const auto& first=a.effects.front();
  const std::array<float,8> expected{42,0.5f,0.75f,1,0,0.125f,-0.25f,0.375f};
  assert(first.params==expected&&first.hsvEnabled());
  assert(first.transparency&&first.backFace);
  assert(first.textures[0]==migoto::Ref::mod("resourcemask")&&first.textures[1]==migoto::Ref::mod("resourceoutline"));
  for(size_t i:{1u,2u}){
   assert(a.effects[i].params[0]==34&&a.effects[i].params[3]==1);
   assert(!a.effects[i].transparency&&!a.effects[i].backFace);
   assert(a.effects[i].textures[0].kind==migoto::Ref::None&&a.effects[i].textures[1]==first.textures[1]);
  }
  const auto b=draw(0x11223345,!outline);
  assert(!b.effects.front()&&b.effects.front().params[3]==0&&!b.effects.front().hsvEnabled()&&
         !b.effects.front().transparency&&!b.effects.front().backFace);
  const auto c=draw(0x11223346,!outline);
  assert(c.effects.front().params[0]==42&&c.effects.front().params[1]==1&&c.effects.front().params[2]==1);
  assert(!c.effects.front().hsvEnabled());
  const auto d=draw(0x11223347,outline);
  assert(d.effects[0].params[0]==42&&d.effects[1].params[0]==34&&d.effects[2].params[0]==34);
  const auto layers=draw(0x11223349,outline);
  assert(layers.effects.size()==4);
  for(size_t i=0;i<4;i++){
   const auto& effect=layers.effects[i];
   assert(bool(effect)==(i<3)&&effect.transparentLayer()==(i<3)&&effect.suppressLayerOutline()==(i<2));
   assert(effect.textures[0].kind==migoto::Ref::None&&effect.textures[1].kind==migoto::Ref::None);
  }
  const auto component=draw(0x1122334a,outline);
  assert(component.total==3&&component.pre==3&&component.instances.size()==3);
  assert(component.instances[0].count==(outline?1u:4u)&&component.instances[0].first==7);
  assert(component.instances[1].count==component.instances[0].count&&component.instances[1].first==7);
  assert(component.signature.find("count=6;start=12;base=-2;")!=std::string::npos);
  assert(component.signature.find("count=3;start=0;base=0;")!=std::string::npos);
  assert(component.effects[0].transparency&&component.effects[0].backFace&&component.effects[0].params[3]==0.625f);
  assert(component.effects[0].textures[0]==migoto::Ref::mod("resourcemask"));
  assert(coveredMaterial(component.effects[0])&&!needsIndependentLayer(component));
  assert(!coveredMaterial(component.effects[1]));
  assert(!component.effects[1].transparency&&!component.effects[1].backFace&&component.effects[1].params[3]==0.f);
  assert(!component.effects[2].transparency&&component.effects[2].params[3]==0.f);
  const auto legacy=draw(0x1122334b,outline);
  assert(legacy.total==1&&legacy.effects[0].transparency&&legacy.effects[0].params[3]==0.25f);
  const auto range=draw(0x1122334c,outline);
  assert(range.total==3&&range.effects[0].transparency&&range.effects[0].backFace);
  using Match=migoto::ShaderRegexInputs::TransparencyMatch;
  assert((range.effects[0].transparencyMatches==std::vector<Match>{{{3,6},0,false,true}}));
  assert(!coveredMaterial(range.effects[0]));
  assert(!range.effects[1].transparency&&!range.effects[2].transparency);
  const auto shader=draw(0x1122334d,false);
  assert(shader.total==1&&shader.effects[0].transparency&&shader.effects[0].params[3]==0.375f);
 }
 {
  using Match=migoto::ShaderRegexInputs::TransparencyMatch;
  const auto ranges=draw(0x11223352,false);
  assert(ranges.total==1&&ranges.texFxRequests.size()==3);
  const std::vector<Match> expected{{{3,3},0,false,false},{{6,3},1,false,true},
                                    {{9,6},0,false,false},{{18,3},2,false,false}};
  assert(ranges.effects.front().transparencyMatches==expected);
  assert(ranges.texFxRequests[0].pairedDraws==2&&ranges.texFxRequests[1].pairedDraws==1&&ranges.texFxRequests[2].pairedDraws==1);
 }
 {
  const auto actual=observed(0x1122334e,false);
  const auto raw=engine.draw(actual);
  assert(!raw.unsupported&&raw.skip&&raw.draws.size()==1&&raw.texFxRequests.size()==1);
  assert(!raw.draws[0].shaderRegex.transparency&&raw.draws[0].bindings.at("ib")==migoto::Ref::mod("resourceib"));
  const auto& request=raw.texFxRequests.front();
  assert(request.beforeDraw==0&&!request.afterCaller&&!request.pairedDraws);
  assert(request.draw.shaderRegex.backFace&&request.draw.shaderRegex.textures[0]==migoto::Ref::mod("resourcemask"));
  assert(request.draw.bindings.at("ps-t0")==migoto::Ref::mod("resourceoutline"));
  TextureProgram::Original assets;
  auto index=std::make_shared<IniGeometry>();index->indexWidth=2;index->bytes.resize(72);
  assets.buffers.emplace("resourceindependentib",index);
  const auto range=replayTexFxLayer(request.draw,{true,3,1,5,0,-1},assets,{},TintCmd{},true);
  assert(range&&range->indexed&&range->count==36&&range->first==0&&range->baseVertex==0);
 }
 {
  auto input=observed(0x11223351,false);
  auto reference=engine.draw(input);
  assert(reference.texFxRequests.size()==1&&reference.draws.size()==2&&!reference.texFxRequests[0].pairedDraws);
  input.packedMaterials=true;
  const auto candidate=engine.draw(input);
  assert(candidate.texFxRequests.size()==1&&candidate.texFxRequests[0].pairedDraws==1);
  const auto& paired=candidate.draws[0].shaderRegex;
  assert(paired.transparency&&paired.transparencyMatches.size()==1&&paired.transparencyMatches[0].request==0&&
         paired.transparencyMatches[0].confirmMaterial);
  assert(!candidate.draws[1].shaderRegex.transparency); // A different vertex input cannot be paired.
  assert(candidate.texFxRequests[0].draw.bindings.at("ps-t0")==migoto::Ref::mod("resourceoutline"));
  assert(candidate.draws[0].bindings.at("ps-t0")==migoto::Ref::mod("resourcemask"));
  auto exact=reference.texFxRequests.front();
  exact.draw.bindings=reference.draws[0].bindings;
  reference.texFxRequests.insert(reference.texFxRequests.begin(),std::move(exact));
  migoto::pairTexFxTransparency(reference,input);
  const auto& matches=reference.draws[0].shaderRegex.transparencyMatches;
  assert(matches.size()==1&&matches[0].request==0&&!matches[0].confirmMaterial);
  assert(reference.texFxRequests[0].pairedDraws==1&&!reference.texFxRequests[1].pairedDraws);

  auto layer=std::make_shared<TransparencyDraw>();
  const auto material=fake<VkDescriptorSet>(988),other=fake<VkDescriptorSet>(989);
  SkinLayerCoverage published{layer,material,4,0,true,true};
  assert(published.allows(true,material,true,true)&&published.expected==4);
  assert(!published.allows(true,other,true,true));
  assert(!published.allows(true,material,false,true));
  assert(!published.allows(true,material,true,false));
  assert(published.expected==1&&published.recorded==0);
  SkinLayerCoverage absent{nullptr,material,1,0,true,true};
  assert(!absent.allows(true,material,true,true)&&absent.expected==0);
  assert(absent.allows(false,material,true,true)); // An exact match can still use the legacy inline layer.
 }
 {
  auto model=spec;
  model.parts["Body"].push_back({"ps-t0","Body","ps-t0"});
  model.resources.insert({{"resourceindependentib","layer-ib"},{"resourceoutline","layer-material"},{"resourcemask","opaque-material"}});
  ms::LogicDriver driver(model,{},ms::LogicDriver::Source::VulkanModel,{},publicEffects);
  auto input=observed(0x1122334f,false);
  input.callerGeometry=migoto::DrawArguments{true,3,4,5,7,0};
  input.call.at("instance_count")=4;input.call.at("first_instance")=7;
  const auto packed=driver.drawLive("Body",input);
  assert(!packed.original&&packed.total==1&&packed.pre==1&&packed.texFxRequests.size()==2);
  const auto& layer=packed.texFxRequests.front();
  assert(!layer.afterCaller&&layer.beforeDraw==0&&!layer.nativeGeometry&&!layer.pairedDraws);
  assert(packed.texFxRequests[1].beforeDraw==1&&packed.texFxRequests[1].afterCaller);
  assert(layer.issued.shaderRegex.textures[0]==migoto::Ref::mod("resourcemask"));
  assert(layer.issued.bindings.at("ps-t0")==migoto::Ref::mod("resourceoutline"));
  const std::string key="kind=drawindexed;count=6;start=9;base=-1;ib=layer-ib;ps-t0=layer-material;|";
  assert(layer.packedSignature==key&&packed.texFxRequests[1].packedSignature==key);
  model.assignments.push_back({});model.choices.push_back({{"Body","original|"+packed.signature+key}});
  SkinLogicPass route;ms::LogicSpec::Pass part;part.name="Body";route.pass=&part;
  std::vector<SharedSkinDraw> rows{{{40,6},{},{1,2,3},true},{{31,3},{},{4,5,6},false}};
  indexLogicRows(route,model,rows,true);
  assert(route.transparencyRows.at(key)==0);
  const auto range=packedTexFxRange(layer.issued,rows[0].range,{true,3,4,5,7,0});
  assert(range&&range->count==6&&range->first==40&&range->baseVertex==0&&range->instances==4&&range->firstInstance==7);
  assert(!packedTexFxRange(layer.issued,rows[0].range,{true,3,4,5,8,0}));
  assert(!packedTexFxRange(layer.issued,rows[1].range,{true,3,4,5,7,0}));
  SkinLogicPass ambiguous;ambiguous.pass=&part;
  rows[1].range.count=6;
  model.choices.front()["Body"]="original|kind=drawindexed;count=6;start=0;base=0;ib=mesh;ps-t0=opaque-material;|"+key;
  indexLogicRows(ambiguous,model,rows,true);
  assert(ambiguous.transparencyRows.empty());
  const auto native=driver.drawLive("Body",observed(0x11223350,false));
  assert(native.original&&native.total==0&&native.texFxRequests.size()==1&&native.texFxRequests[0].nativeGeometry);
  assert(native.texFxRequests[0].packedSignature.empty());

  TintDraw plan;plan.preDraws=1;plan.originalAfter=1;plan.draws.resize(2);
  plan.draws[0].range={31,3};plan.draws[1].range={45,3};
  TintDraw::Pass a{},b{},c{};
  a.layerCall=range;b.layerCall=range;c.layerCall=range;
  a.range.start=10;b.range.start=20;c.range.start=30;
  std::vector<SkinLayerPass> layers;
  layers.push_back({0,0,false,std::move(a)});
  layers.push_back({1,1,false,std::move(b)});
  layers.push_back({1,2,true,std::move(c)});
  insertSkinLayers(plan,layers);
  assert(plan.preDraws==3&&plan.originalAfter==3);
  assert(plan.draws.size()==5&&plan.draws[0].range.start==10&&plan.draws[1].range.start==31&&
         plan.draws[2].range.start==20&&plan.draws[3].range.start==30&&plan.draws[4].range.start==45);
 }
 const auto rejected=observed(0x11223348,true);
 {
  migoto::DrawUndo undo;
  const auto before=engine.params;
  const auto resources=engine.customResources;
  assert(engine.draw(rejected,&undo).unsupported&&engine.persistDirty);
  assert(engine.customResources.at("resourcealias")==migoto::Ref::mod("resourcemask"));
  // A second planning entry must keep the original persistent state in the transaction.
  engine.draw(rejected,&undo);
  assert(before!=engine.params);
  assert(engine.customResources.size()==resources.size()+1);
 }
 assert(!engine.persistDirty&&engine.globals.at("$changed").value==0&&!engine.customResources.count("resourcealias"));
 assert(!engine.params.count({68,'x'}));
 const auto fallback=skin.drawLive("Body",rejected);
 assert(fallback.original&&fallback.total==0&&!fallback.unsupported.empty());
 assert(!skin.persistChanged()&&skin.value("$changed")==0);
 const auto good=observed(0x11223344,false);
 {
  migoto::DrawUndo undo;
  assert(skin.drawLive("Body",good,&undo).total==3); // GPU planning can still reject the result.
 }
 assert(skin.value("$\\TexFx\\alpha")==0);
 std::cout<<"Vulkan TexFx lifecycle: PASS (shared runtime semantics, Component ranges and instances, draw snapshots and rollback)\n";
}
static void reflectedMaterialTrial(){
 using namespace ms::vkcap;
 const auto folder=std::filesystem::path(__FILE__).parent_path().parent_path()/"third_party/gimi-libraries/Libraries";
 const std::string source=R"ini(
[ResourceN]
[ResourceD]
[ResourceL]
[ResourceD2]
[TextureOverrideMaterial]
hash = 1234abcd
ps-t0 = ResourceN
ps-t1 = ResourceD
ps-t2 = ResourceL
run = CommandList\global\ORFix\ORFix
drawindexed = 3,0,0
ps-t0 = ResourceD2
ps-t1 = ResourceL
run = CommandList\global\ORFix\NNFix
drawindexed = 6,3,0
)ini";
 const std::vector<migoto::IniFile> files{{"",source},{"ORFix.ini",ms::text((folder/"ORFix.ini").string())},
                                         {"ORFixAPI.ini",ms::text((folder/"ORFixAPI.ini").string())}};
 migoto::IniSet ini;for(const auto& file:files)ini.add(file);
 const auto* fix=ini.find(materialFixList);assert(fix);
 auto routes=materialReorders(ini,*fix);
 assert(routes.count(6)&&routes.count(9)&&routes.count(30)&&routes.count(57)&&!routes.count(0));
 migoto::Engine engine;engine.load(files,true);engine.start();
 BoundMaterialReorders active(engine,routes);
 for(auto key:{6,9,30,57})assert(active.targets.count(key)&&active.targets.at(key).size()==2);
 auto test=[&](unsigned order){
  migoto::DrawInfo draw;draw.live=true;
  draw.bindings["ib"]=migoto::Ref::game(0x1234abcd);
  draw.checks={"ib"};
  for(unsigned i=0;i<16;i++)draw.bindings["ps-t"+std::to_string(i)]=migoto::Ref::game(100+i);
  draw.materialLists=&active.targets.at(order);
  draw.hasModAsset=[](const auto&){return true;};
  const auto result=engine.draw(draw);
  for(auto& why:result.unsupportedCommands)std::cerr<<why<<std::endl;
  assert(!result.unsupported&&result.draws.size()==2);
  for(unsigned i=0;i<16;i++){
   auto slot="ps-t"+std::to_string(i);
   unsigned role=(order>>(2*i))&3;
   const auto original=draw.bindings.at(slot);
   const auto expected=role==1?migoto::Ref::mod("resourced"):role==2?migoto::Ref::mod("resourcel"):role==3?migoto::Ref::mod("resourcen"):original;
   const auto next=role==1?migoto::Ref::mod("resourced2"):role==2?migoto::Ref::mod("resourcel"):original;
   assert(result.draws[0].bindings.at(slot)==expected);
   assert(result.draws[1].bindings.at(slot)==next);
  }
 };
 for(unsigned key:{1u,3u,6u,7u,9u,13u,16u,30u,57u,201u})assert(active.lookup(key));
 for(unsigned slot:{4u,5u,6u,7u,8u,9u})assert(active.lookup(6u|(3u<<(2*slot))));
 assert(!active.lookup(6u|(3u<<20)));
 assert(routes.at(6u|(3u<<14))=="commandlist\\global\\orfix\\fixheightmap7");
 for(const auto& route:routes)test(route.first);
 // Use the installed VB filter values through the linked public scope.
 // No fabricated PC shader filter or extra material guess is needed.
 auto shared=std::make_shared<migoto::Engine>();
 shared->load({{"","[Constants]\nglobal $costume_mods = 1\n"},files[1],files[2]},true);
 shared->start();
 auto* traveler=shared->global("$traveleractive","global\\orfix");
 auto* gaming=shared->global("$gamingactive","global\\orfix");
 auto* legacy=shared->global("$active","global\\orfix");
 assert(traveler&&gaming&&legacy&&shared->materialResets.size()==2);
 legacy->value=1;
 {
  migoto::Engine client;client.linkPublic(shared);
  client.load({{"",R"ini(
[Constants]
global $hits = 0
global $active = 5
[TextureOverrideCheck]
hash = 1234abcd
if $\global\orfix\active
 run = CommandList\global\ORFix\Check
endif
[TextureOverrideEffect]
hash = 1234bcde
$hits = $hits + 1
)ini"}},true);
  client.start();
  auto* costume=shared->global("$costume_mods","");
  auto* hits=client.global("$hits","");
  migoto::DrawInfo draw;draw.live=true;draw.checks={"ib"};
  draw.bindings["ib"]=migoto::Ref::game(0x1234abcd);
  for(unsigned i=3;i<=11;i++)draw.bindings["ps-t"+std::to_string(i)]=migoto::Ref::game(0x1234bcde);
  assert(costume&&hits&&!client.draw(draw).unsupported&&hits->value==7);
  costume->value=0;
  assert(!client.draw(draw).unsupported&&hits->value==7);
  costume->value=1;legacy->value=0;
  assert(!client.draw(draw).unsupported&&hits->value==7&&client.global("$active","")->value==5);
  legacy->value=1;
 }
 for(bool extended:{false,true}){
  std::string body="[ResourceN]\n[ResourceD]\n[ResourceL]\n[TextureOverrideBody]\nhash = 1234abcd\n";
  body+=extended?"ps-t0 = ResourceN\nps-t2 = ResourceD\nps-t3 = ResourceL\n":"ps-t0 = ResourceD\nps-t1 = ResourceL\n";
  body+="run = CommandList\\global\\ORFix\\ORFix\ndrawindexed = 3,0,0\n";
  migoto::Engine client;client.linkPublic(shared);client.load({{"",body}},true);client.start();
  for(const auto& [hash,items]:shared->overrides)for(const auto& rule:items)client.publicOverrides.insert(rule.name);
  BoundMaterialReorders views(client,routes);
  migoto::DrawInfo draw;draw.live=true;draw.materialLists=views.lookup(extended?57:9);
  draw.hasModAsset=[](const auto&){return true;};
  draw.checks={"ib"};draw.bindings["ib"]=migoto::Ref::game(0x1234abcd);
  draw.bindings["ps-t3"]=migoto::Ref::game(303);
  draw.bindings["vb0"]=migoto::Ref::game(extended?0x8b5fc47d:0xe9786a5f);
  const auto result=client.draw(draw);
  for(const auto& why:result.unsupportedCommands)std::cerr<<why<<std::endl;
  assert(!result.unsupported&&result.draws.size()==1);
  const auto& refs=result.draws.front().bindings;
  auto owned=[&](const char* name){
   auto ref=migoto::Ref::mod(name);ref.owner=client.resourceOwner;return ref;
  };
  assert(refs.at("ps-t0")==owned("resourced")&&refs.at("ps-t1")==owned("resourcel"));
  assert(refs.at("ps-t3")==migoto::Ref::game(303));
  if(extended)assert(refs.at("ps-t2")==owned("resourcen"));
  assert(!gaming->value&&!traveler->value&&legacy->value==1);
  draw.bindings.erase("vb0");
  assert(client.draw(draw).unsupported);
  (extended?gaming:traveler)->value=1;
  assert(!client.draw(draw).unsupported&&!gaming->value&&!traveler->value);
 }
 for(const auto* entry:{"global\\orfix\\orfix","global\\orfix\\nnfix","gimi\\settexture","gimi\\settextures"}){
  const auto name=std::string("commandlist\\")+entry;
  migoto::Engine client;client.linkPublic(shared);
  client.materialCalls[name]={{"mat-test","ps-t0"}};
  client.load({{"","[TextureOverridePacked]\nhash=1234abcd\nrun = "+name+"\n"}},true);client.start();
  migoto::DrawInfo draw;draw.live=draw.packedMaterials=true;draw.checks={"ib"};
  draw.bindings["ib"]=migoto::Ref::game(0x1234abcd);
  gaming->value=traveler->value=1;
  {
   migoto::DrawUndo rollback;
   assert(!client.draw(draw,&rollback).unsupported&&!gaming->value&&!traveler->value);
  }
  assert(gaming->value&&traveler->value);
  assert(!client.draw(draw).unsupported&&!gaming->value&&!traveler->value&&legacy->value==1);
 }
 // An omitted optional normal must preserve the destination, not copy the game's ps-t0 into it.
 {
  auto optional=files;
  auto& text=optional[0].text;text.erase(text.find("ps-t0 = ResourceN"),std::strlen("ps-t0 = ResourceN"));
  migoto::Engine plain;plain.load(optional,true);plain.start();
  BoundMaterialReorders views(plain,routes);
  migoto::DrawInfo input;input.live=true;input.materialLists=views.lookup(30);
  input.checks={"ib"};input.bindings["ib"]=migoto::Ref::game(0x1234abcd);
  input.bindings["ps-t0"]=migoto::Ref::game(101);input.bindings["ps-t1"]=migoto::Ref::game(102);
  input.hasModAsset=[](const auto&){return true;};
  const auto result=plain.draw(input);
  assert(!result.unsupported&&result.draws.size()==2);
  assert(result.draws[0].bindings.at("ps-t1")==migoto::Ref::game(102));
  assert(result.draws[0].bindings.at("ps-t2")==migoto::Ref::mod("resourced"));
 }
 // Without PC input-layout evidence, do not reinterpret a fourth input as
 // a standard triple, or source an absent lightmap from a game descriptor.
 for(bool extra:{false,true}){
  auto altered=files;
  auto at=altered[0].text.find("ps-t2 = ResourceL");
  assert(at!=std::string::npos);
  altered[0].text.replace(at,std::strlen("ps-t2 = ResourceL"),extra?"ps-t2 = ResourceL\nps-t3 = ResourceD2":"ps-t2 = null");
  migoto::Engine guarded;guarded.load(altered,true);guarded.start();
  BoundMaterialReorders views(guarded,routes);
  migoto::DrawInfo input;input.live=true;input.materialLists=views.index[30];
  input.checks={"ib"};input.bindings["ib"]=migoto::Ref::game(0x1234abcd);
  assert(guarded.draw(input).unsupported);
 }
 // Enter through the Vulkan INI planner as well, with a cold and a warm
 // engine. A missing descriptor must not activate the material projection.
 {
  assert(texturePrograms.empty());
  TextureProgram program;auto& iniProgram=program.original.emplace();
  iniProgram.files=files;iniProgram.hashes.insert(0x1234abcd);iniProgram.reorders=routes;
  for(auto name:{"resourced","resourced2","resourcel","resourcen"})iniProgram.images[name]=name;
  texturePrograms.push_back(std::move(program));T().renderMods.push_back("material-routing");
  auto dev=std::make_unique<TintDevice>();
  TintSet set;set.shape=3;set.written=7;
  for(unsigned i=0;i<3;i++)set.images[i].imageView=fake<VkImageView>(0xa001+i);
  std::array<TintSet*,8> sets{};sets[0]=&set;
  MaterialTextureSlots slots{};
  for(unsigned i=0;i<3;i++)slots[i]=ResourceSlot{ResourceKind::Texture,0,i};
  slots.order=57;
  TintCmd bind{};
  RenderDraw call;call.indexed=true;call.instances=1;call.count=9;call.indices.push_back({0x1234abcd,0,9});
  auto run=[&](bool ready){
   TextureTargets targets;DescriptorSources descriptors;VertexSources vertices;migoto::DrawUndo undo;
   auto out=runOriginalTextureIni(fake<VkCommandBuffer>(0x123456),call,*dev,bind,0,sets,targets,descriptors,vertices,undo,{},&slots);
   assert(out&&out->unsupported!=ready);
   if(!ready)return;
   assert(out->draws.size()==2&&targets.at("ps-t0").second==0);
   assert(out->draws[0].bindings.at("ps-t0")==migoto::Ref::mod("resourced"));
   assert(out->draws[0].bindings.at("ps-t1")==migoto::Ref::mod("resourcel"));
   assert(out->draws[0].bindings.at("ps-t2")==migoto::Ref::mod("resourcen"));
   assert(!out->draws[1].bindings.count("ps-t2"));
  };
  run(true);set.images[1].imageView=VK_NULL_HANDLE;run(false);
  set.images[1].imageView=fake<VkImageView>(0xa002);run(true);
  slots.order=0;run(false);
  // A sparse height map has no resource dependency on the intervening bindings.
  set.shape=8;set.written=0x83;set.images[7].imageView=fake<VkImageView>(0xa007);
  slots[0]->binding=1;slots[1]->binding=0;slots[2]->binding=7;
  slots.order=6u|(3u<<14);
  run(false); // legacy shape 8 makes the last descriptor vertex-only
  for(unsigned slot:{4u,6u,7u,9u}){
   set.written=3u|(1u<<slot);set.shape=(slot+1)|(set.written<<16);
   set.images[slot].imageView=fake<VkImageView>(0xa000+slot);
   slots[2]->binding=slot;
   slots.order=6u|(3u<<(2*slot));
   TextureTargets targets;DescriptorSources descriptors;VertexSources vertices;migoto::DrawUndo undo;
   auto out=runOriginalTextureIni(fake<VkCommandBuffer>(0x123456),call,*dev,bind,0,sets,targets,descriptors,vertices,undo,{},&slots);
   const auto key="ps-t"+std::to_string(slot);
   assert(out&&!out->unsupported&&out->draws.size()==2&&targets.at(key).second==slot);
   assert(out->draws[0].bindings.at(key)==migoto::Ref::mod("resourcen"));
   assert(!out->draws[1].bindings.count(key));
   if(slot==4)assert(!out->draws[0].bindings.count("ps-t7"));
   undo.commit();
   set.images[slot].imageView=VK_NULL_HANDLE;run(false);
  }
  set.shape=3;set.written=7;
  // Exercise both public API spellings with disjoint reflected interfaces.
  auto& named=*texturePrograms.back().original;
  named.files[0].text=R"ini(
[ResourceD]
[ResourceD2]
[ResourceN]
[TextureOverrideMaterial]
hash = 1234abcd
Resource\GIMI\Diffuse = ref ResourceD
Resource\GIMI\NatlanGlow = ref ResourceN
Resource\GIMI\NatlanTattoo = ref ResourceD2
$\global\orfix\traveleractive = 1
run = CommandList\GIMI\SetTextures
drawindexed = 3,0,0
Resource\GIMI\Diffuse = ref ResourceD2
run = CommandList\GIMI\SetTexture
drawindexed = 6,3,0
)ini";
  named.nativeApi=true;addGimiTextureApi(named.files,true);
  dev->textureLogic.clear();
  for(bool glow:{false,true}){
   slots={};slots[0]=ResourceSlot{ResourceKind::Texture,0,0};
   if(!glow)slots[1]=ResourceSlot{ResourceKind::Texture,0,1};
   slots.order=glow?1:9;
   slots[glow?4:5]=ResourceSlot{ResourceKind::Texture,0,2};
   TextureTargets targets;DescriptorSources descriptors;VertexSources vertices;migoto::DrawUndo undo;
   auto out=runOriginalTextureIni(fake<VkCommandBuffer>(0x123456),call,*dev,bind,0,sets,targets,descriptors,vertices,undo,{},&slots);
   assert(out&&!out->unsupported&&out->draws.size()==2);
   assert(dev->textureLogic.begin()->second.engine().global("$traveleractive","global\\orfix")->value==0);
   assert(targets.at(gimiTextureSlot(glow?3:4)).second==2&&!targets.count(gimiTextureSlot(glow?4:3)));
   assert(out->draws[0].bindings.at("ps-t515")==migoto::Ref::mod("resourcen"));
   assert(out->draws[0].bindings.at("ps-t516")==migoto::Ref::mod("resourced2"));
   assert(out->draws[1].bindings.at("ps-t512")==migoto::Ref::mod("resourced2"));
  }
  T().renderMods.pop_back();texturePrograms.clear();
 }
 if(const char* paths=std::getenv("GIBOX_TEST_MATERIAL_MODULES")){
  std::ifstream input(paths);assert(input);
  unsigned matched=0,unknown=0;
  std::string path;
  while(std::getline(input,path)){
   std::ifstream f(path,std::ios::binary|std::ios::ate);assert(f);
   const auto size=size_t(f.tellg());assert(size&&size%4==0&&size<=(1u<<20));
   std::vector<uint32_t> words(size/4);f.seekg(0);f.read(reinterpret_cast<char*>(words.data()),size);assert(f);
   const auto slots=materialTextureSlots(words.data(),words.size());
   if(!slots.order||!routes.count(slots.order)){unknown++;continue;}
   for(unsigned i=0;i<3;i++)if(slots[i])assert(((slots.order>>(2*slots[i]->binding))&3)==i+1);
   test(slots.order);matched++;
  }
  std::cout<<"ORFix captured PS: "<<matched<<" material permutations, "<<unknown<<" unclassified"<<std::endl;
 }
 std::cout<<"ORFix reflected materials PASS (stock lists, ordered draws, NNFix, caller slot preservation)"<<std::endl;
}
static void defaultLibraryPackTrial(){
 const char* path=std::getenv("GIBOX_TEST_LIBRARY_PACK");
 if(!path)return;
 ms::vkhook::LibraryPacks libraries{};
 libraries[0]=ms::vkhook::readIniLibraries(path,"host-test");
 const auto& pack=libraries[0];
 assert(pack.errors.empty()&&pack.storage);
 assert(pack.namespaces.count("texfx")&&pack.namespaces.count("global\\orfix"));
 assert(ms::vkhook::texFxEffects(libraries));
 if(pack.manifest.at("gpuComponent").number==2){
  assert(pack.namespaces.count("gimiv8")&&pack.namespaces.count("global\\tracking"));
  assert(pack.namespaces.count("global\\region")&&pack.namespaces.count("global\\healthbar"));
  assert(pack.shaders.count({"customshader\\gimiv8\\rendertext","vs"}));
  const auto& formatText=pack.shaders.at({"customshader\\gimiv8\\formattext","cs"})->bindings;
  assert((formatText.localSize==std::array<uint32_t,3>{1,1,1}));
  assert(formatText.resources.at({0,113}).type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER);
  assert(formatText.resources.at({0,113}).sampledScalar==VK_FORMAT_R32_UINT);
  assert(formatText.resources.at({0,113}).format==SpvImageFormatUnknown);
  assert(hasBoundedText({'A','G','i',0}));
  assert(!hasBoundedText({'A','G','i'})&&!hasBoundedText({0}));
  assert(formatText.resources.at({0,114}).readOnly);
  assert(customShader::iniParamsBinding(120,formatText.resources.at({0,120})));
  assert(formatText.resources.at({0,256}).type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER&&!formatText.resources.at({0,256}).readOnly);
  assert(formatText.resources.at({0,256}).structureStride==16);
  assert(pack.manifest.at("gpuPublicAssets").type==ms::Json::Array);
  libraries[1].stamp="host-extension";
  libraries[1].files={
   {"global\\healthbar",{"Libraries\\Conflict.ini","namespace = global\\HealthBar\n[Constants]\nglobal $health = 1\n",true}},
   {"testextension",{"Libraries\\Extra.ini","namespace = TestExtension\n[Constants]\nglobal $extra = 2\n",true}},
   {"testextension",{"libraries\\extra.ini","namespace = TestExtension\n[Constants]\nglobal $extra = 3\n",true}}
  };
  const auto program=publicIniProgram("fixture/default-public-libraries",libraries);
  assert(program==publicIniProgram("fixture/default-public-libraries",libraries));
  assert(program->texFxComposite&&program->texFxComposite->reason.empty()&&
         program->texFxComposite->vertex&&program->texFxComposite->fragment);
  const auto& guide=program->buffers.at("resource\\gimiv8\\userguide").asset;
  assert(guide->texels&&guide->typedFormat==VK_FORMAT_R8_UINT&&guide->stride==1&&guide->bytes.size()>=4);
  assert(std::string(guide->bytes.begin(),guide->bytes.begin()+4)=="Gens");
  const auto& params=program->buffers.at("resource\\gimiv8\\userguideparams").asset;
  assert(!params->texels&&params->bytes.size()==72);
  const auto& font=program->images.at("resource\\gimiv8\\font").asset;
  const auto pixels=readSkinImages({font});
  assert(pixels[0].first==font.decodedPublic&&pixels[0].first->linear(pixels[0].second));
  assert(font.ref.w==256&&font.ref.h==96&&font.ref.mips==1&&font.ref.len==98304);
  const auto& rgba=pixels[0].first->pixels;
  assert(rgba[4*(84*256+241)]==9&&rgba[4*(84*256+247)]==11&&rgba[4*(88*256+249)]==4);
  if(pack.manifest.at("giboxCpuText").number==1){
   const auto& text=program->modelStates.at("customshader\\gimiv8\\rendertext");
   assert(text->cpuText&&text->reason.empty()&&text->vertex&&text->fragment);
   const auto& glyphBuffer=text->vertex->bindings.resources.at({0,112});
   assert(glyphBuffer.readOnly&&glyphBuffer.structureStride==sizeof(ms::gimiText::Quad));
   using namespace ms::gimiText;
   Page low,high;
   assert(layout({'A','\r','\n','A'},params->bytes,rgba,256,96,{1920,1080},Mode::Automatic,0,low));
   assert(layout({'A','\n','A'},params->bytes,rgba,256,96,{1920,1080,1920,1080,240},Mode::Automatic,0,high));
   const auto& glyphs=low.quads;
   const auto& scaled=high.quads;
   assert(glyphs.size()==3&&scaled.size()==3&&glyphs[0].texels[0]==-1);
   assert(glyphs[1].rect[0]==glyphs[2].rect[0]&&glyphs[1].rect[3]==glyphs[2].rect[1]);
   assert(scaled[1].rect[2]-scaled[1].rect[0]>glyphs[1].rect[2]-glyphs[1].rect[0]);
   std::vector<uint8_t> longGuide;
   const auto guideEnd=std::find(guide->bytes.begin(),guide->bytes.end(),0);
   for(unsigned copy=0;copy<4;++copy){longGuide.insert(longGuide.end(),guide->bytes.begin(),guideEnd);longGuide.push_back('\n');}
   for(unsigned width:{1920u,2160u,2400u,2376u})for(unsigned dpi:{160u,420u,640u}){
    Viewport viewport{width,1080,width,1080,dpi,{84,32,48,36}};
    Page first,last,recreated,notification;
    assert(layout(longGuide,params->bytes,rgba,256,96,viewport,Mode::Guide,0,first));
    assert(first.count>1&&first.buttons.size()==2);
    assert(layout(longGuide,params->bytes,rgba,256,96,viewport,Mode::Guide,100000,last));
    assert(last.index==first.count-1&&last.buttons.size()==2);
    for(const auto& quad:first.quads){
     const auto& r=quad.rect;
     assert(r[0]>=-1.f+168.f/width&&r[1]<=1.f-64.f/1080&&r[2]<=1.f-96.f/width&&r[3]>=-1.f+72.f/1080);
    }
    viewport.renderWidth/=2;viewport.renderHeight/=2;
    assert(layout(longGuide,params->bytes,rgba,256,96,viewport,Mode::Guide,0,recreated));
    assert(recreated.quads.size()==first.quads.size()&&recreated.quads.front().rect==first.quads.front().rect);
    assert(layout(longGuide,params->bytes,rgba,256,96,viewport,Mode::Notification,0,notification));
    assert(notification.count==1&&notification.buttons.empty());
   }
   Page portrait;
   assert(layout(longGuide,params->bytes,rgba,256,96,{720,1600,1080,2400,640,{0,80,0,100}},
                 Mode::Guide,0,portrait)&&portrait.count>1);
   TintDevice screen;
   screen.upload.assets={font};
   PresentAssets assets;
   assets.image=[](const auto&)->std::optional<unsigned>{return 0;};
   PresentTextSurface surface{{2376,1080,2376,1080,420,{}}};
   {
    auto panelSurface=surface;
    const auto notification=publicPanelText(screen,"Tracking ?\nhealth:? HPActive:1 unmapped\nOffset: idle",panelSurface);
    const auto lookup=[&](const auto& ref){return publicPanelBuffer(screen,ref);};
    std::string failure;
    const auto panel=presentText(screen,assets,notification,lookup,panelSurface,failure);
    assert(panel&&panel->geometry&&panel->controls.empty()&&failure.empty()&&screen.textPagers.empty());
    auto firstText=screen.auditMessage,firstParams=screen.auditStyle;
    publicPanelText(screen,"Tracking ?\nhealth:? HPActive:1 unmapped\nOffset: idle",panelSurface);
    assert(screen.auditMessage==firstText&&screen.auditStyle==firstParams);
    publicPanelText(screen,"Tracking wet:1",panelSurface);
    assert(screen.auditMessage!=firstText&&screen.auditStyle==firstParams);
   }
   auto help=migoto::Ref::mod(R"(resource\test\help)");
   help.owner=12;help.bindingVersion=1;
   surface.legacyHelp=help;
   migoto::IssuedDraw textCall;
   textCall.bindings={{"gs-t113",help},{"gs-t114",migoto::Ref::mod(R"(resource\test\params)")},
                      {"ps-t100",migoto::Ref::mod(R"(resource\gimiv8\font)")}};
   const auto open=[&](const IniGeometryAsset& content,const IniGeometryAsset& style){
    std::string reason;
    const auto result=presentText(screen,assets,textCall,[&](const auto& ref){return ref==help?content:style;},surface,reason);
    assert(result&&reason.empty());
    return *result;
   };
   const auto first=open(guide,params);
   assert(first.geometry&&!first.controls.empty());
   applyTextAction(screen,nullptr,false,{first.controls.front().rect,first.controls.front().target,unsigned(Control::Close)});
   assert(!open(guide,params).geometry);
   ++surface.legacyHelp.bindingVersion;
   const auto reopened=open(guide,params);
   assert(reopened.geometry&&reopened.controls.front().target!=first.controls.front().target);
   auto secondStyle=std::make_shared<IniGeometry>(*params);
   auto secondText=std::make_shared<IniGeometry>(*guide);
   const auto otherPanel=open(guide,secondStyle),updated=open(secondText,params);
   assert(otherPanel.geometry&&otherPanel.controls.front().target!=reopened.controls.front().target);
   assert(updated.geometry&&updated.controls.front().target!=reopened.controls.front().target);
  }
  assert(program->cpuBuffers->at("resource\\gimiv8\\userguideparams").get()==&params->bytes);
  TintDevice device;
  auto engine=publicLogic(device,program);
  assert(engine->global("$first_run","gimiv8")->value==0.f);
  startPublicLogic(*engine,*program,{{"$\\gimiv8\\first_run",1.f}});
  engine->frame(.5);
  assert(engine->global("$first_run","gimiv8")->value==0.f&&engine->global("$show_user_guide","gimiv8")->value==0.f);
  assert(engine->persistent().at("$\\gimiv8\\first_run")==0.f);
  const auto* costume=engine->global("$costume_mods","GIMIv8");
  assert(costume&&costume->value==1&&costume==engine->global("$costume_mods","global\\ORFix"));
  assert(std::none_of(engine->diag.list.begin(),engine->diag.list.end(),[](const auto& problem){
   return problem.message.find("$costume_mods")!=std::string::npos;
  }));
  engine->keySelect("Key\\GIMIv8\\ToggleMods",0);engine->frame(1.0);
  assert(costume->value==0);
  engine->keySelect("Key\\GIMIv8\\ToggleMods",1);engine->frame(1.1);
  assert(costume->value==1);
  const auto* textPosition=engine->resourceDefinition("resource\\gimiv8\\textposition");
  assert(textPosition&&textPosition->buffer&&textPosition->buffer->stride==16&&textPosition->buffer->size==65536&&
         !textPosition->buffer->error);
  assert(engine->global("$health","global\\HealthBar")->value==-1.f);
  assert(engine->global("$extra","TestExtension")->value==2.f);
  assert(engine->readPackedBuffer("resource\\gimiv8\\topnotificationparams",0)==-0.25f);
  assert(engine->readPackedBuffer("resource\\gimiv8\\topnotificationparams",72)==0.f);
  assert(engine->texFxDrawLists[0]&&engine->texFxDrawLists[1]);
  assert(engine->listSection("CommandList\\GIMIv8\\PrintText",""));
  const auto& mouse=program->modelStates.at("customshader\\mouse\\softwaremouse");
  assert(mouse->reason.empty()&&mouse->vertex&&mouse->fragment);
  migoto::Engine cursor;
  cursor.linkPublic(engine);
  cursor.load({{"",R"ini(
[ResourceColor]
filename = color.dds
[ResourceMask]
filename = mask.dds
[Present]
Resource\Mouse\Color = ref ResourceColor
Resource\Mouse\Mask = ref ResourceMask
run = CustomShader\Mouse\SoftwareMouse
)ini"}},true);
  cursor.start();
  ms::UiPointer pointer{1920,1080,300,200,300,200,true,true,true};
  pointer.apply(cursor,1920,1080);
  auto backbuffer=migoto::Ref::attached({95,12});
  migoto::DrawInfo present;present.live=present.presentGraphics=present.shaderParams=true;
  present.attachmentAt=[](const std::string&){return migoto::Ref{migoto::Ref::Null,0,{}};};
  present.backBufferAt=[&]{return backbuffer;};
  present.renderTargetSize=[](){return std::optional(std::array<uint32_t,2>{1920,1080});};
  present.describeAttachment=[](migoto::AttachmentRef){return std::optional(migoto::ImageDimensions{1920,1080,1,1});};
  migoto::DrawUndo undo;
  const auto plan=cursor.planPresentPre(present,undo);
  assert(!plan.unsupported&&plan.pointerRead&&plan.draws.size()==2);
  for(size_t i=0;i<plan.draws.size();++i){
   const auto& draw=plan.draws[i];
   assert(draw.outputs.at(0)==backbuffer&&draw.bindings.at("vs-t100").resource=="resourcemask"&&
          draw.bindings.at("ps-t101").resource=="resourcecolor");
   assert(draw.shaderParams.at({0,'x'})==300&&draw.shaderParams.at({1,'y'})==1080&&draw.shaderParams.at({1,'w'})==float(i+1));
  }
 }
 std::cout<<"Vulkan locked library package: PASS (namespace paths and compiled modules)\n";
}
static void publicRuntimeTrial(){
 const std::vector<migoto::IniFile> sources{
  {"Libraries\\Input.ini","namespace = Shared\\Input\n[Constants]\nglobal $cursor\npersist global $width = 100\n"},
  {"Libraries\\Menu.ini","namespace = Shared\\Menu\n[Present]\nif $\\Shared\\Input\\cursor < $\\Shared\\Input\\width\nrun = CommandList\\Shared\\Theme\\Apply\npreset = Preset\\Shared\\Theme\\Capture\n$pool\\Shared\\Theme\\Slots[0] = 1\nendif\n"}
 };
 assert((ms::vkhook::unresolvedPublic(sources,nullptr)==std::set<std::string>{
  "commandlist\\shared\\theme\\apply","preset\\shared\\theme\\capture","$pool\\shared\\theme\\slots"}));
 using ms::vkcap::Profiles;
 auto& tracker=ms::vkcap::tracker();
 const auto device=fake<VkDevice>(9701);
 const auto queue=fake<VkQueue>(9702);
 auto& dev=tintState().devices[device];
 dev.upload.queued=true;dev.upload.usedFamily=1;
 tintState().queues[queue]={device,1};
 auto common=std::make_shared<PublicIni>();
 common->files.push_back({"Libraries\\Shared.ini",R"ini(
namespace = Shared
[Constants]
global $starts = 0
global $ticks = 0
global $post = 0
$starts = $starts + 1
[Present]
$ticks = $ticks + 1
post $post = $ticks
)ini",true});
 const std::string local=R"ini(
[Constants]
global $ticks = 0
[Present]
$ticks = $\Shared\ticks
)ini";
 TextureProgram texture;
 texture.original.emplace();
 texture.original->files.push_back({"",local});
 texture.original->publicIni=common;
 auto model=std::make_shared<ms::LogicSpec>();
 model->files.push_back({"","",local});
 SharedSkin skin;
 skin.logic=model;skin.publicIni=common;
 assert(texturePrograms.empty()&&sharedSkins.empty());
 texturePrograms.push_back(std::move(texture));
 sharedSkins.push_back(std::move(skin));
 tracker.renderMods.push_back("CommonTexture");tracker.skinMods.push_back("CommonModel");
 const auto oldTextures=std::atomic_load(&tracker.activeRenderMods),oldModels=std::atomic_load(&tracker.activeSkins);
 const auto ready=tracker.routesReady.exchange(true);
 const auto oldPresent=logicQueuePresent.load();
 std::atomic_store(&tracker.activeRenderMods,std::make_shared<const Profiles>(Profiles{0}));
 std::atomic_store(&tracker.activeSkins,std::make_shared<const Profiles>(Profiles{0}));
 auto& running=dev.textureLogic[{textureKey(0),true}];
 syncTextureLogic(dev,running,texturePrograms.front(),0,true);
 auto& packed=dev.logic.try_emplace(model.get(),model,"",nullptr,ms::LogicDriver::Source::Live,
                                   publicLogic(dev,common)).first->second.driver;
 assert(running.engine().publicScope==dev.publicLogic);
 logicQueuePresent=+[](VkQueue,const VkPresentInfoKHR*){return VK_ERROR_OUT_OF_DATE_KHR;};
 logicOnQueuePresent(queue,nullptr);
 assert(dev.publicLogic->frameNumber==0);
 logicQueuePresent=+[](VkQueue,const VkPresentInfoKHR*){return VK_SUCCESS;};
 logicOnQueuePresent(queue,nullptr);
 assert(dev.publicLogic->frameNumber==1&&packed.value("$ticks")==1.f);
 assert(running.engine().globals.at("$ticks").value==1.f);
 assert(dev.publicLogic->globals.at("$\\shared\\post").value==1.f);
 assert(dev.publicLogic->globals.at("$\\shared\\starts").value==1.f);
 std::atomic_store(&tracker.activeRenderMods,std::make_shared<const Profiles>());
 logicOnQueuePresent(queue,nullptr);
 assert(dev.textureLogic.empty()&&packed.value("$ticks")==2.f);
 assert(dev.publicLogic->frameNumber==2&&dev.publicLogic->globals.at("$\\shared\\starts").value==1.f);
 const auto prior=dev.publicLogic;
 const auto fresh=publicLogic(dev,std::make_shared<const PublicIni>(*common));
 assert(prior!=fresh&&fresh->frameNumber==0&&packed.value("$\\shared\\ticks")==2.f);
 logicQueuePresent=oldPresent;
 tracker.routesReady=ready;
 std::atomic_store(&tracker.activeRenderMods,oldTextures);
 std::atomic_store(&tracker.activeSkins,oldModels);
 tintState().queues.erase(queue);tintState().devices.erase(device);
 texturePrograms.clear();sharedSkins.clear();
 tracker.renderMods.pop_back();tracker.skinMods.pop_back();
 std::cout<<"Vulkan public INI: PASS (one Present, both backends, preserved scope on MOD removal, new library generation)\n";
}
// Solve the 32 linear CRC32C equations for a suffix. Synthetic, never
// interpreted as actual game geometry. Only the hash is a test input.
template<size_t N=9>static std::array<uint16_t,N> observerFixture(uint32_t target){
 static_assert(N>=2);
 std::array<uint16_t,N> words{};
 const auto digest=[&](uint32_t x){
  std::memcpy(words.data()+N-2,&x,sizeof x);
  return ms::vkcap::crc32c(0,words.data(),sizeof words);
 };
 uint32_t basis[32]{},bits[32]{},base=digest(0);
 for(unsigned i=0;i<32;++i){
  auto mask=1u<<i,value=digest(mask)^base;
  while(value){
   auto pivot=__builtin_ctz(value);
   if(!basis[pivot]){basis[pivot]=value;bits[pivot]=mask;break;}
   value^=basis[pivot];mask^=bits[pivot];
  }
 }
 uint32_t mask=0;
 for(auto value=target^base;value;){
  auto pivot=__builtin_ctz(value);assert(basis[pivot]);
  value^=basis[pivot];mask^=bits[pivot];
 }
 assert(digest(mask)==target);
 return words;
}
static void publicMaskTrial(){
 using namespace ms::vkcap;
 Tracker tracker;tracker.hotReload=true;tracker.observeUniforms=true;
 constexpr uintptr_t cb=90;
 constexpr uint64_t set=4;
 std::array<float,192> data{};
 tracker.created(1,sizeof(data),0x10);tracker.bound(1,2,0);tracker.allocatedCoherent(2);
 tracker.mapped(2,0,sizeof(data),data.data());
 tracker.pipelineCreated(5,6,{});tracker.bindPipeline(cb,false,5);
 tracker.descriptorLayout(3,{{0,0},{1,0}},{{0,1},{1,1}});
 tracker.descriptorAllocated(set,7,3);
 tracker.descriptorWrite(set,0,0,{ResourceKind::Constant,1,0,16});
 tracker.descriptorWrite(set,1,0,{ResourceKind::Constant,1,0,64});
 PublicIni::Fragment shader;
 auto& mask=shader.evidence.mask.emplace();
 mask.slot={ResourceKind::Constant,0,1};mask.aspect=12;mask.translationY=20;
 auto& field=shader.evidence.fields.emplace_back();
 field.byte=4;field.slot={ResourceKind::Constant,0,0};field.count="bars";
 PublicResourceCall call;call.shader=&shader;
 PublicSamples samples;
 const auto queue=fake<VkQueue>(9);
 const auto draw=[&](unsigned row,float ratio,float x,float y,unsigned frame=10){
  uint32_t offsets[]={row*256,row*256+64};
  auto* u=data.data()+row*64;
  u[0]=u[3]=1;u[1]=ratio;
  auto* m=u+16;
  m[0]=.01f;m[5]=.12f;m[12]=x;m[13]=y;m[15]=1;
  tracker.bindDescriptors(cb,false,6,0,&set,1,offsets,2);
  call.maskTransform=std::make_unique<ObservedUniform>(tracker.observeUniform(cb,mask.slot,0));
  call.fields={tracker.observeUniform(cb,field.slot,4)};
  return observeMaskLayers(tracker,call,samples,queue,1,frame);
 };
 assert(!draw(0,.6f,2,20)&&!draw(0,.6f,0,15)&&!draw(0,1.1f,0,20));
 assert(samples.layers.empty());
 assert(draw(0,.75f,0,20)&&draw(1,.75f,0,20));
 const auto& pair=samples.layers.at("bars");
 assert(pair.consistent&&pair.count==2&&pair.ratio==.75f);
 assert(draw(2,.75f,0,20)&&pair.count==3);
 samples.layers.clear();
 assert(draw(0,.25f,0,20)&&draw(1,.5f,0,20)&&!samples.layers.at("bars").consistent);
 samples.layers.clear();
 assert(draw(0,.25f,0,20)&&draw(1,.25f,0,20,11)&&!samples.layers.at("bars").consistent);
 samples.layers.clear();
 assert(draw(0,.25f,0,20)&&draw(0,.25f,0,20)&&!samples.layers.at("bars").consistent);
 tracker.unmapped(2);tracker.mapped(2,0,sizeof(data),data.data());
 assert(!observeMaskLayers(tracker,call,samples,queue,1,10));
 std::cout<<"Public mask PASS: ordered layers, scope, divergent ratios, repeated input, new frame and remap\n";
}
static void publicUniformTrial(){
 using namespace ms::vkcap;
 Tracker t;t.hotReload=true;t.observeUniforms=true;
 constexpr uintptr_t cb=100;
 constexpr uint64_t set=20;
 const ResourceSlot slot{ResourceKind::Constant,0,7};
 t.created(1,1024,0x11);t.bound(1,10,128);t.allocatedCoherent(10);
 std::array<float,320> values{};values[88]=.25f;values[152]=.75f;
 t.mapped(10,0,sizeof(values),values.data());
 t.pipelineCreated(2,3,{});t.bindPipeline(cb,false,2);
 t.descriptorLayout(4,{{7,0}},{{7,1}});t.descriptorAllocated(set,5,4);
 const auto bind=[&](uint64_t buffer,uint32_t dyn){
  t.descriptorWrite(set,7,0,{ResourceKind::Constant,buffer,128,128});
  t.bindDescriptors(cb,false,3,0,&set,1,&dyn,1);
 };
 bind(1,0);
 const auto first=t.observeUniform(cb,slot,96);
 assert(first&&t.uniformValue(first)==.25f&&!t.observeUniform(cb,slot,128));
 bind(1,256);
 const auto second=t.observeUniform(cb,slot,96);
 assert(t.uniformValue(first)==.25f&&t.uniformValue(second)==.75f);
 values[152]=.875f;assert(t.uniformValue(second)==.875f);
 t.unmapped(10);t.mapped(10,0,sizeof(values),values.data());
 assert(!t.uniformValue(second));
 const auto current=t.observeUniform(cb,slot,96);
 t.created(6,4,0x11);t.bound(6,10,152*4);
 assert(!t.uniformCurrent(current)&&!t.observeUniform(cb,slot,96));
 t.destroyed(6);
 t.destroyed(1);t.created(1,1024,0x11);t.bound(1,10,128);
 assert(!t.uniformCurrent(current)&&!t.observeUniform(cb,slot,96));
 t.created(7,1024,0x13);t.bound(7,11,0);
 bind(7,256);
 const auto gpu=t.observeUniform(cb,slot,96);
 assert(t.canReadback(cb,gpu)&&!t.uniformValue(gpu));
 const float updated=.5f;
 t.updated(cb,7,480,4,&updated);
 assert(!t.canReadback(cb,gpu));
 auto cmd=t.observeUniform(cb,slot,96);
 assert(!t.canReadback(cb,cmd)&&t.uniformValue(cmd)==updated);
 t.descriptorReleased(set);t.descriptorAllocated(set,5,4);bind(7,256);
 assert(!t.uniformCurrent(cmd));
 std::cout<<"Public uniform PASS: offsets, changes, remap, alias, update, overwritten source, recycled handle and descriptor\n";
}
static void publicResourcesTrial(){
 using namespace ms::vkcap;
 assert((imageBlock(VK_FORMAT_R4G4B4A4_UNORM_PACK16)==std::array<unsigned,3>{1,1,2}));
 assert(!dxgiImageFormat(VK_FORMAT_R4G4B4A4_UNORM_PACK16));
 assert(imageBlock(VK_FORMAT_R8G8_SNORM)[2]==2&&imageBlock(VK_FORMAT_B10G11R11_UFLOAT_PACK32)[2]==4);
 auto& tracker=T();
 const auto device=fake<VkDevice>(9811);
 const auto command=fake<VkCommandBuffer>(9812);
 const auto queue=fake<VkQueue>(9828);
 tintState().queues[queue]={device,1};
 const auto id=gpuHandle(command);
 std::array<uint8_t,32> data{};
 for(unsigned i=0;i<data.size();i++)data[i]=uint8_t(i*3+1);
 const auto raw=crc32c(0,data.data(),16);
 const auto pc=pcVertexHash(raw,16);
 const auto android=crc32c(0,data.data()+16,16);
 auto hex=[](uint32_t value){char text[9];std::snprintf(text,sizeof text,"%08x",value);return std::string(text);};
 ms::vkhook::LibraryPacks libraries{};
 libraries[1].stamp="observer-v1";
 const auto rgba=pcTextureHash(raw,2,2,1,28,0);
 const auto prefix=pcTextureHash(crc32c(0,data.data(),4),2,2,1,28,1);
 libraries[1].files.push_back({"shared",{"Shared.ini",
  "namespace = Shared\n[Constants]\nglobal $pre = 0\nglobal $post = 0\nglobal $mapped = 0\nglobal $vb = 0\n"
  "global $pc = 0\nglobal $prefix = 0\n"
  "[TextureOverrideDesc]\nhash = "+hex(rgba)+"\n$pc = $pc + 1\n"
  "[TextureOverrideLegacy]\nhash = "+hex(prefix)+"\n$prefix = $prefix + 1\n"
  "[CommandListAdd]\n$pre = $pre * 10 + 1\n"
  "[TextureOverrideZ]\nhash = "+hex(raw)+"\nmatch_priority = -2\nmatch_vertex_count = >= 3\n"
  "if first_vertex == 1\nrun = CommandListAdd\nendif\npost $post = $post * 10 + 1\n"
  "[TextureOverrideA]\nhash = "+hex(raw)+"\nmatch_priority = 5\nmatch_first_vertex = 1\n"
  "$pre = $pre * 10 + 2\npost $post = $post * 10 + 2\n"
  "[TextureOverrideMapped]\nhash = "+hex(raw)+"\nmatch_vulkan = texture:"+hex(android)+"\n$mapped = $mapped + 1\n"
  "[TextureOverrideInvalid]\nhash = "+hex(raw)+"\nmatch_vulkan = bad\n$mapped = 99\n"
  "[TextureOverrideVertex]\nhash = "+hex(pc)+"\n$vb = $vb + 1\n",true}});
 const auto old=publicObservers;
 const auto oldPublic=tracker.publicEnabled,oldRender=tracker.renderTextures,oldHot=tracker.hotReload;
 tracker.publicEnabled=true;tracker.renderTextures=false;tracker.hotReload=true;
 publicObservers=publicIniProgram("fixture/library-raw",libraries);
 assert(publicObservers->resourceObservers.size()==5&&publicObservers->resourceObservers.at(raw).size()==2);
 assert(publicObservers->observedSections.size()==6);
 ++tracker.registryVersion;
 auto& dev=tintState().devices[device];
 tintState().commands.emplace(command,std::make_pair(device,TintCmd{}));
 auto engine=publicLogic(dev,publicObservers);
 migoto::Engine a,b;a.linkPublic(engine);b.linkPublic(engine);
 tracker.created(9813,32,1);tracker.bound(9813,9814,0);tracker.mapped(9814,0,data.size(),data.data());
 tracker.created(9815,128,0x80);tracker.bound(9815,9816,0);
 const Copy copy{0,32,16};
 tracker.copied(9813,9815,&copy,1,id);
 tracker.bindVertex(id,0,9815,32);
 tracker.imageCreated(9817,2,2,1,1,1,1,4,37,2,1,1,4,dxgiImageFormat(VK_FORMAT_R8G8B8A8_UNORM));
 tracker.imageView(9818,9817,0,0);
 VkBufferImageCopy splits[2]={
  {8,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{0,1,0},{2,1,1}},
  {0,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{0,0,0},{2,1,1}}};
 resourceImageCopies(command,fake<VkBuffer>(9813),fake<VkImage>(9817),2,splits);
 tracker.pipelineCreated(9819,9820,{});tracker.bindPipeline(id,false,9819);
 tracker.descriptorLayout(9821,{},{{0,1},{1,1}});
 tracker.descriptorAllocated(9822,9823,9821);
 const uint64_t set=9822;
 for(unsigned i=0;i<2;++i)tracker.descriptorWrite(set,i,0,{ResourceKind::Texture,9818});
 tracker.bindDescriptors(id,false,9820,0,&set,1,nullptr,0);
 // Slot values are filter_index results, not global variables or Vulkan
 // binding numbers. The INI reads before rebinding, and uses the saved value twice.
 {
  ms::LogicSpec spec;
  spec.files={{"","local.ini","[ResourceA]\n[ResourceB]\n[ResourceIB]\n[TextureOverrideTag]\nhash = "+hex(rgba)+
    "\nfilter_index = 17\n[TextureOverrideMesh]\nhash = 1111aaab\nhandling = skip\nib = ResourceIB\n"
    "local $sample = ps-t0\nif $sample == 17\nps-t0 = ResourceA\nendif\ndrawindexed = 3,0,0\n"
    "if $sample == 17\nps-t0 = ResourceB\nendif\ndrawindexed = 3,3,0\n"}};
  spec.resources={{"resourcea","file:a"},{"resourceb","file:b"},{"resourceib","file:i"}};
  spec.parts["Part"]={{"ib","Part","ib"},{"ps-t0","Part","ps-t0"}};
  spec.slotMaterials={{"file:a","first"},{"file:b","second"}};
  ms::LogicDriver driver(spec,{},ms::LogicDriver::Source::VulkanModel);
  migoto::DrawInfo input;input.live=true;input.checks={"ib"};input.bindings["ib"]=migoto::Ref::game(0x1111aaab);
  observeSkinSlots(input,id,1,driver.core());
  assert(input.bindings.at("ps-t0").hash==rgba&&!input.bindings.count("ps-t1"));
  auto plan=driver.drawLive("Part",input);
  assert(plan.packed==2&&plan.slotMaterials.at(0)[0]=="first"&&plan.slotMaterials.at(1)[0]=="second");
  assert(plan.signature.find("ps-t0=-;")!=plan.signature.npos);
  SharedSkin skin;skin.slotMaterials={{"first",{40,~0u,~0u}},{"second",{41,~0u,~0u}}};
  std::vector<SharedSkinDraw> rows(2);
  assert(bindSkinMaterials(skin,plan,rows)&&rows[0].images[0]==40&&rows[1].images[0]==41);
  input.bindings["ps-t0"]=migoto::Ref::game(android);
  auto miss=driver.drawLive("Part",input);
  assert(miss.slotMaterials.empty()&&miss.signature==plan.signature);
  bool matched=false;
  assert(!tracker.skinSamples(id,1,std::set<uint32_t>{rgba,raw},&matched)[0]&&matched);
  MaterialTextureSlots reflected{};
  reflected[0]=ResourceSlot{ResourceKind::Texture,0,5};
  reflected[1]=ResourceSlot{ResourceKind::Texture,0,3};
  TintSet set{};set.shape=6;set.written=1u<<5;
  set.images[5].imageView=fake<VkImageView>(9818);
  set.images[3].imageView=fake<VkImageView>(9819);
  migoto::DrawInfo direct,unmatched,ambiguous;
  observeSkinSlots(direct,id,1,driver.core(),&reflected,&set);
  assert(!direct.reflectedMaterials);
  {
   auto physical=reflected;physical[1]=ResourceSlot{ResourceKind::Texture,0,0};
   auto table=set;table.written|=1;table.images[0]=table.images[5];
   migoto::DrawInfo source;
   observeSkinSlots(source,id,1,driver.core(),&physical,&table);
   assert(source.sampledRoles[0]==1&&!source.reflectedMaterials);
   spec.bindBySlot=true;
   ms::LogicDriver mapped(spec,{},ms::LogicDriver::Source::VulkanModel);
   source.live=true;source.checks={"ib"};source.bindings["ib"]=migoto::Ref::game(0x1111aaab);
   const auto moved=mapped.drawLive("Part",source);
   std::vector<SharedSkinDraw> outputs(2);
   assert(bindSkinMaterials(skin,moved,outputs)&&outputs[0].images[1]==40&&outputs[1].images[1]==41);
   assert(outputs[0].images[0]==~0u&&outputs[1].images[0]==~0u);
  }
  migoto::Engine empty;
  observeSkinSlots(unmatched,id,1,empty,&reflected,&set);
  assert(unmatched.reflectedMaterials==1);
  reflected[1]=reflected[0];
  observeSkinSlots(ambiguous,id,1,empty,&reflected,&set);
  assert(!ambiguous.reflectedMaterials);
 }
 static unsigned native;
 native=0;
 auto oldDraw=gpuCmdDraw.exchange(+[](VkCommandBuffer,uint32_t,uint32_t,uint32_t,uint32_t){
  auto& logic=*tintState().devices.at(fake<VkDevice>(9811)).publicLogic;
  if(!native){
   assert(logic.global("$pre","Shared")->value==0);
   assert(logic.global("$post","Shared")->value==0);
  }
  ++native;
 });
 const auto draw=[&](unsigned count){
  resourceOnCmdDraw(command,count,1,1,0);
  submittedCommand(queue,command);
  tintBegin(command);
 };
 // One VB and two image descriptors share a hash. Pre and post each run once.
 draw(3);
 assert(engine->global("$vb","Shared")->value==1&&engine->global("$mapped","Shared")->value==0);
 assert(a.publicScope->global("$post","Shared")->value==12&&b.publicScope==engine);
 assert(engine->global("$pc","Shared")->value==1&&engine->global("$prefix","Shared")->value==1);
 tracker.bindVertex(id,0,0,0);
 draw(2); // first rule rejected by match_vertex_count, second still runs on texture
 assert(engine->global("$pre","Shared")->value==122&&engine->global("$post","Shared")->value==122);
 tracker.copiedImage(id,9813,9817,{16,0,0,0,2,2,true});
 draw(3);draw(3);
 assert(engine->global("$pre","Shared")->value==122&&engine->global("$mapped","Shared")->value==2);
 tracker.publicEnabled=false;draw(3);tracker.publicEnabled=true;
 tracker.imageView(9818,9817,0,0);draw(3); // stale descriptor, recycled view
 assert(engine->global("$mapped","Shared")->value==2);
 tracker.descriptorWrite(set,0,0,{ResourceKind::Texture,9818});
 draw(3);
 assert(engine->global("$mapped","Shared")->value==3);
 tracker.copiedImage(id,9813,9817,{16,0,0,0,1,1,false});draw(3);
 assert(engine->global("$mapped","Shared")->value==3&&native==8);
 assert(engine->global("$pc","Shared")->value==2&&engine->global("$prefix","Shared")->value==2);
 // Rebinding after recording invalidates the recorded observation.
 tracker.copiedImage(id,9813,9817,{16,0,0,0,2,2,true});
 resourceOnCmdDraw(command,3,1,1,0);
 tracker.descriptorWrite(set,0,0,{ResourceKind::Texture,0});
 submittedCommand(queue,command);
 assert(engine->global("$mapped","Shared")->value==3);
#ifdef VK_EXT_host_image_copy
 // Only successful host writes with a defined linear layout are hashable.
 tracker.beginCommands(id);
 tracker.bindPipeline(id,false,9819);
 tracker.descriptorWrite(set,0,0,{ResourceKind::Texture,9818});
 tracker.bindDescriptors(id,false,9820,0,&set,1,nullptr,0);
 const ResourceSlot slot{ResourceKind::Texture,0,0,0};
 VkMemoryToImageCopyEXT row{};
 row.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
 row.imageExtent={2,2,1};row.pHostPointer=data.data();
 VkCopyMemoryToImageInfoEXT upload{};
 upload.dstImage=fake<VkImage>(9817);upload.regionCount=1;upload.pRegions=&row;
 auto success=[](auto,auto){return VK_SUCCESS;};
 hostImageUpload(device,&upload,success);assert(tracker.boundResource(id,slot)==raw);
 row.pHostPointer=data.data()+16;
 hostImageUpload(device,&upload,[](auto,auto){return VK_ERROR_DEVICE_LOST;});
 assert(tracker.boundResource(id,slot)==raw);
 upload.flags=1;hostImageUpload(device,&upload,success);assert(!tracker.boundResource(id,slot));
 upload.flags=0;hostImageUpload(device,&upload,success);assert(tracker.boundResource(id,slot)==android);
 VkImageBlit2 blit{};blit.dstSubresource=row.imageSubresource;
 VkBlitImageInfo2 info{};info.dstImage=upload.dstImage;info.regionCount=1;info.pRegions=&blit;
 resourceTransformedImage(command,&info,[](auto,auto){});
 assert(!tracker.boundResource(id,slot));
#endif
 gpuCmdDraw=oldDraw;
 tintState().queues.erase(queue);
 tracker.beginCommands(id);tracker.unmapped(9814);
 tracker.destroyed(9813);tracker.destroyed(9815);tracker.descriptorReleased(set);
 tracker.descriptorLayoutDestroyed(9821);tracker.pipelineDestroyed(9819);
 tracker.viewDestroyed(9818);tracker.imageDestroyed(9817);
 tintState().commands.erase(command);tintState().devices.erase(device);
 publicObservers=old;tracker.publicEnabled=oldPublic;tracker.renderTextures=oldRender;tracker.hotReload=oldHot;
 ++tracker.registryVersion;
 std::cout<<"Vulkan public resources: PASS (VB and image aliases, explicit mapping, ranges, priority, pre/post, stale views)\n";
}

static void publicRegionTrial(){
 const auto* pack=std::getenv("GIBOX_TEST_LIBRARY_PACK");
 if(!pack)return;
 auto temp=(std::filesystem::temp_directory_path()/"gibox-region-XXXXXX").string();
 assert(mkdtemp(temp.data()));
 std::filesystem::create_directory_symlink(std::filesystem::absolute(pack),temp+"/.vulkan-default-libraries");
 auto& tracker=T();
 tracker.enabled=true;tracker.hotReload=true;tracker.probeOnly=true;tracker.renderTextures=true;
 tracker.allForms=true;tracker.takeTextureEvents();
 ms::vkhook::configureVulkanProbes({});
 ms::vkhook::stageVulkanRegistry(temp,{},{});
 assert(!ms::vkhook::publishVulkanRegistry(true,{},{}, "original").empty());
 assert(publicObservers&&texturePrograms.empty()&&sharedSkins.empty());
 const auto program=publicObservers;
 assert(program->observationScopes.count("global\\region"));
 assert(program->observationScopes.count("global\\healthbar"));
 assert(program->resourceObservers.count(0x7ac8df2d));
 assert(bool(program->observationScopes.count("global\\tracking"))==bool(program->trackingRules));
 assert(program->filterSections.size()>=12);
 assert(program->resourceObservers.count(0x46d6aa04)&&program->resourceObservers.count(0x8b5fc47d));
 assert(!program->resourceObservers.count(0x4ec15721)); // also mutates a binding, not a CPU observer
 size_t rules=0;
 for(const auto& item:program->resourceObservers)for(const auto& route:item.second){
  if(migoto::istarts(route.section,"TextureOverride\\global\\region\\"))++rules;
 }
 assert(rules==123);
 const auto device=fake<VkDevice>(9871);
 const auto queue=fake<VkQueue>(9872);
 const auto command=fake<VkCommandBuffer>(9873);
 const auto id=gpuHandle(command);
 auto& dev=tintState().devices[device];
 dev.upload.queued=true;dev.upload.usedFamily=1;dev.catalogVersion=tracker.registryVersion;
 tintState().queues[queue]={device,1};
 tintState().commands.emplace(command,std::make_pair(device,TintCmd{}));
 const auto oldPresent=logicQueuePresent.exchange(+[](VkQueue,const VkPresentInfoKHR*){return VK_SUCCESS;});
 static unsigned native;
 native=0;
 const auto oldDraw=cmdDrawIndexed.exchange(+[](void*,uint32_t,uint32_t,uint32_t,int32_t,uint32_t){++native;});
 // ib-hashes.txt records sizes, max16, data CRC and D3D11 CRC, not original index bytes.
 // Synthetic u16 payloads reproduce those four fields. The real tracker must
 // compute the hash, associate the bound range and invoke the public engine.
 struct Sample {unsigned bytes;uint16_t maximum;std::array<uint16_t,6> suffix;uint32_t data,hash;int expected;};
 const Sample samples[]={
  {3216,443,{34,236,254,6,0,0},0x8899e78f,0x96eef065,1},
  {32688,3363,{65,65,206,27,0,0},0xca8d4a60,0x4c968944,9},
  {10374,1620,{125,97,75,48,1,0},0xeb127d32,0xa7e5836c,7}
 };
 constexpr auto key="$\\global\\region\\regioncheck";
 const auto persistDir=temp+"/logic-persist/";
 std::filesystem::create_directory(persistDir);
 unsigned frame=0;
 for(const auto& sample:samples){
  std::vector<uint16_t> indices(sample.bytes/2);
  indices.front()=sample.maximum;
  std::copy(sample.suffix.begin(),sample.suffix.end(),indices.end()-sample.suffix.size());
  assert(ms::vkcap::crc32c(0,indices.data(),sample.bytes)==sample.data);
  assert(program->resourceObservers.count(sample.hash));
  tracker.beginCommands(id);tintBegin(command);
  tracker.created(9874,sample.bytes,0x40);tracker.bound(9874,9875,0);
  tracker.mapped(9875,0,sample.bytes,indices.data());
  tracker.indexBound(9874,0,id,0);
  tracker.unmapped(9875);
  onCmdDrawIndexed(command,indices.size(),1,0,0,0);
  if(!frame){
   assert(!dev.publicLogic);
   VkCommandBufferSubmitInfo entry{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,nullptr,command,1};
   VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2,nullptr,0,0,nullptr,1,&entry,0,nullptr};
   resourceSubmitted2(queue,VK_ERROR_DEVICE_LOST,1,&submit,0);
   assert(!dev.publicLogic);
   resourceSubmitted2(queue,VK_SUCCESS,1,&submit,0);
  }else submittedCommand(queue,command);
  assert(dev.publicLogic&&dev.publicLogic->globals.at(key).value!=sample.expected);
  assert(logicOnQueuePresent(queue,nullptr)==VK_SUCCESS);
  ++frame;
  assert(dev.publicLogic->frameNumber==frame&&dev.publicLogic->globals.at(key).value==sample.expected);
  const auto saved=tracker.savedLogic(program->persistFile,"",true);
  assert(saved&&saved->at(key)==sample.expected);
  const auto state=tracker.logicSaves(persistDir).at(program->persistFile);
  ms::write(program->persistFile,ms::logicPersistText(state->main,state->values,state->appEdits));
  tracker.logicWritten(program->persistFile,state);
  assert(ms::readLogicPersist(program->persistFile,"").at(key)==sample.expected);
  if(frame==1){
   // The same bound handle after a partial write cannot fire the old rule.
   auto* flag=dev.publicLogic->global("$mondstadt","global\\region");
   assert(flag&&flag->value==1);flag->value=0;
   const uint32_t changed=1;
   tintBegin(command);
   tracker.updated(id,9874,0,4,&changed);
   onCmdDrawIndexed(command,indices.size(),1,0,0,0);
   submittedCommand(queue,command);
   assert(flag->value==0);
  }
  tracker.destroyed(9874);
 }
 assert(native==4);
 const auto messages=tracker.takeTextureEvents();
 assert(std::count_if(messages.begin(),messages.end(),[](const auto& m){return m.first=="vulkan-public-hit";})==3);
 assert(std::count_if(messages.begin(),messages.end(),[](const auto& m){
  return m.first=="vulkan-public-change"&&m.second.find("regioncheck old=")!=std::string::npos&&
         m.second.find("submitted=1")!=std::string::npos&&m.second.find("android=")!=std::string::npos;
 })==3);
 tracker.allForms=false;
 // Recreate the shared session and present a frame without any resource hit.
 dev.publicLogic.reset();dev.publicIni.reset();
 logicOnQueuePresent(queue,nullptr);
 assert(dev.publicLogic->globals.at(key).value==7);
 assert(!program->prepared&&program->declarations.find("constants"));
 // Full capture is for diagnostics only. Normal matching still updates Region.
 const auto& first=samples[0];
 std::vector<uint16_t> normal(first.bytes/2);
 normal.front()=first.maximum;
 std::copy(first.suffix.begin(),first.suffix.end(),normal.end()-first.suffix.size());
 tracker.beginCommands(id);tintBegin(command);
 tracker.created(9874,first.bytes,0x40);tracker.bound(9874,9875,0);
 tracker.mapped(9875,0,first.bytes,normal.data());
 tracker.indexBound(9874,0,id,0);tracker.unmapped(9875);
 onCmdDrawIndexed(command,normal.size(),1,0,0,0);
 submittedCommand(queue,command);
 assert(logicOnQueuePresent(queue,nullptr)==VK_SUCCESS);
 assert(dev.publicLogic->globals.at(key).value==1&&native==5);
 for(const auto& m:tracker.takeTextureEvents())assert(m.first!="vulkan-public-hit");
 tracker.destroyed(9874);
 // Every shipped Region rule goes through actual upload classification
 // and submitted calls. These are synthetic IB aliases, not device evidence
 // about the unknown original resource types.
 const std::vector<std::string> flags={"domain","mondstadt","liyue","dragonspine","inazuma","enkanomiya","chasm",
  "sumeru_forest","sumeru_desert","fontaine","teapot","chenyu","natlan","natlan_resort","nodkrai","temple_of_space","frost_moon","snezhnaya"};
 std::array<unsigned,18> covered{};
 std::map<uint32_t,int> expectedByHash;
 auto input=[&](uint32_t target){
  tracker.beginCommands(id);tintBegin(command);
  const auto data=observerFixture(target);
  tracker.created(9874,sizeof data,0x40);tracker.bound(9874,9875,0);
  tracker.mapped(9875,0,sizeof data,data.data());tracker.indexBound(9874,0,id,0);tracker.unmapped(9875);
 };
 for(const auto& [hash,routes]:program->resourceObservers)for(const auto& rule:routes){
  if(!migoto::istarts(rule.section,"TextureOverride\\global\\region\\"))continue;
  dev.publicLogic->start({{key,-1}});
  input(hash);
  onCmdDrawIndexed(command,9,1,0,0,0);
  // A reset cancels an unsubmitted draw. Zero instances and unknown
  // conditional predicates do not prove the original actually ran.
  tintBegin(command);
  onCmdDrawIndexed(command,9,0,0,0,0);
  auto& bind=tintState().commands.at(command).second;
  bind.conditionalRendering=true;onCmdDrawIndexed(command,9,1,0,0,0);bind.conditionalRendering=false;
  submittedCommand(queue,command);
  assert(!bind.publicRecording);
  bind.pipeline=fake<VkPipeline>(9882);
  auto& recipe=dev.shaders.originals[bind.pipeline];
  if(!recipe)recipe=std::make_shared<customShader::Graphics>();
  recipe->viewport.scissorCount=1;
  recipe->scissors={VkRect2D{{0,0},{0,4}}};
  onCmdDrawIndexed(command,9,1,0,0,0);
  assert(!bind.publicRecording);
  bind.pipeline={};
  onCmdDrawIndexed(command,9,1,0,0,0);
  assert(bind.publicRecording&&bind.publicRecording->calls.size()==1);
  for(const auto& flag:flags)assert(dev.publicLogic->global("$"+flag,"global\\region")->value==0);
  submittedCommand(queue,command);
  assert(logicOnQueuePresent(queue,nullptr)==VK_SUCCESS);
  auto current=dev.publicLogic->globals.at(key).value;
  assert(current>=0&&current<flags.size()&&current==std::floor(current));
  assert(dev.publicLogic->global("$"+flags.at(size_t(current)),"global\\region")->value==1);
  ++covered[size_t(current)];expectedByHash[hash]=int(current);
  tracker.destroyed(9874);
 }
 assert((covered==std::array<unsigned,18>{2,9,15,6,12,1,3,11,7,15,2,6,10,2,7,5,3,7}));
 // Exercise the shipped guards across consecutive frames, without resetting
 // globals. Synthetic Texture2D payloads prove routing, not asset identity.
 const auto rawDraw=gpuCmdDraw.exchange(+[](VkCommandBuffer,uint32_t,uint32_t,uint32_t,uint32_t){});
 const auto teleport=[&](uint32_t hash,int expected,const std::string& asset="",bool wrongFormat=false){
  tracker.beginCommands(id);tintBegin(command);
  ms::Bytes data;
  auto synthetic=[&](const auto& words){
   data.resize(sizeof words);std::memcpy(data.data(),words.data(),data.size());
  };
  const auto root=std::getenv("GIBOX_TEST_TEXTURES");
  if(asset.empty())synthetic(observerFixture(hash));
  else if(root)data=ms::read(std::string(root)+"/"+asset+".raw");
  else synthetic(observerFixture<14792>(hash));
  assert(data.size()==(asset.empty()?18:29584)&&ms::vkcap::crc32c(0,data.data(),data.size())==hash);
  tracker.created(9891,data.size(),1);tracker.bound(9891,9892,0);
  tracker.mapped(9892,0,data.size(),data.data());
  if(asset.empty())tracker.imageCreated(9893,3,3,1,1,1,1,2,VK_FORMAT_R8G8_UNORM);
  else tracker.imageCreated(9893,256,256,1,1,6,6,16,wrongFormat?VK_FORMAT_ASTC_6x6_SRGB_BLOCK:VK_FORMAT_ASTC_6x6_UNORM_BLOCK,2,1,1,7);
  tracker.imageView(9894,9893,0,0);
  const unsigned size=asset.empty()?3:256;
  tracker.copiedImage(id,9891,9893,{0,0,0,0,size,size,true});
  tracker.pipelineCreated(9895,9896,{});tracker.bindPipeline(id,false,9895);
  tracker.descriptorLayout(9897,{},{{0,1}});
  const uint64_t set=9898;
  tracker.descriptorAllocated(set,9899,9897);
  tracker.descriptorWrite(set,0,0,{ms::vkcap::ResourceKind::Texture,9894});
  tracker.bindDescriptors(id,false,9896,0,&set,1,nullptr,0);
  resourceOnCmdDraw(command,3,1,0,0);
  submittedCommand(queue,command);
  assert(logicOnQueuePresent(queue,nullptr)==VK_SUCCESS&&dev.publicLogic->globals.at(key).value==expected);
  tracker.unmapped(9892);tracker.destroyed(9891);tracker.descriptorReleased(set);
  tracker.descriptorLayoutDestroyed(9897);tracker.pipelineDestroyed(9895);
  tracker.viewDestroyed(9894);tracker.imageDestroyed(9893);
 };
 const auto scene=[&](uint32_t hash,int expected,bool submit=true){
  input(hash);onCmdDrawIndexed(command,9,1,0,0,0);
  if(submit)submittedCommand(queue,command);
  assert(logicOnQueuePresent(queue,nullptr)==VK_SUCCESS&&dev.publicLogic->globals.at(key).value==expected);
  tracker.destroyed(9874);
 };
 dev.publicLogic->start({{key,-1}});
 scene(0x58395a4c,17);scene(0x58eb1615,17);
 scene(0xe8f1a750,17,false);scene(0xe8f1a750,4);
 teleport(0x4869caec,5);scene(0xe8f1a750,5);
 teleport(0x8686954c,13);scene(0xebee15d0,13);
 scene(0x25a134c6,0);
 const auto manifest=ms::JsonParser(ms::text(std::string(pack)+"/texture.json")).parse();
 if(manifest.at("gpuTextureAliases").type!=ms::Json::Null){
  std::set<int> verified;
  for(const auto& entry:ms::jarr(manifest,"gpuTextureAliases",1,4096)){
   const auto raw=ms::vkcap::drawHash(ms::jstr(entry,"android",8)).value();
   const auto pc=program->textureAliases.at(raw).pc;
   if(!expectedByHash.count(pc))continue;
   const auto expected=expectedByHash.at(pc);
   const auto asset=ms::jstr(entry,"asset",256);
   dev.publicLogic->start({{key,-1}});
   scene(raw,-1); // same CRC on an index buffer is not a texture
   teleport(raw,-1,asset,true);
   teleport(raw,expected,asset);
   if(expected==5)scene(0xe8f1a750,5);
   if(expected==13)scene(0xebee15d0,13);
   verified.insert(expected);
  }
  assert(verified.size()==18);
  std::cout<<"Region texture aliases: 18 PASS ("<<(std::getenv("GIBOX_TEST_TEXTURES")?"asset":"synthetic")<<" uploads)\n";
 }
 gpuCmdDraw=rawDraw;
 // Re-submit a secondary through a primary, then recycle the same IB
 // handle. Neither the stale generation nor a disabled session can replay.
 const auto parent=fake<VkCommandBuffer>(9876);
 tintState().commands.emplace(parent,std::make_pair(device,TintCmd{}));
 input(samples[0].hash);onCmdDrawIndexed(command,9,1,0,0,0);
 trackExecutedResources(parent,1,&command);
 for(int n=0;n<2;n++){
  dev.publicLogic->start();submittedCommand(queue,parent);
  assert(dev.publicLogic->global("$mondstadt","global\\region")->value==1);
 }
 tracker.destroyed(9874);input(samples[0].hash);dev.publicLogic->start();
 submittedCommand(queue,parent);
 assert(dev.publicLogic->global("$mondstadt","global\\region")->value==0);
 onCmdDrawIndexed(command,9,1,0,0,0);
 tracker.setRenderReplacement(false,{},"original");tracker.setRenderReplacement(true,{},"original");
 submittedCommand(queue,command);assert(dev.publicLogic->global("$mondstadt","global\\region")->value==0);
 tracker.destroyed(9874);tintState().commands.erase(parent);
 tracker.beginCommands(id);cmdDrawIndexed=oldDraw;logicQueuePresent=oldPresent;
 tintState().commands.erase(command);tintState().devices.erase(device);tintState().queues.erase(queue);
 std::filesystem::remove_all(temp);
 ms::vkhook::stageVulkanRegistry(temp,{},{});
 ms::vkhook::publishVulkanRegistry(false,{},{}, "original");
 assert(!publicObservers);
 std::cout<<"Vulkan public region: PASS (123 submitted synthetic rules, 3 CRC-equivalent IB uploads, DrawIndexed -> Present -> persist 1/9/7, no MOD)\n";
}

static void publicObservationTrial(){
 using ms::vkcap::Profiles;
 auto& tracker=ms::vkcap::tracker();
 const auto device=fake<VkDevice>(9711);
 const auto command=fake<VkCommandBuffer>(9712);
 const auto graphics=fake<VkPipeline>(9713),compute=fake<VkPipeline>(9714);
 constexpr std::array<uint32_t,4> module{0x07230203u,0x10000,0,1};
 char hash[9]{};
 std::snprintf(hash,sizeof hash,"%08x",ms::vkcap::crc32c(0,module.data(),sizeof(module)));
 const std::string ps=std::string("hash = 00000000\nmatch_vulkan = ps:")+hash+"\n";
 const std::string cs=std::string("hash = 00000000\nmatch_vulkan = cs:")+hash+"\n";
 ms::vkhook::LibraryPacks libraries{};
 libraries[1].stamp="observation";
 libraries[1].files.push_back({"observations",{"Libraries\\Observe.ini",
  "namespace = Observations\n[Constants]\nglobal $d = 0\nglobal $c = 0\nglobal $missing = 0\nglobal $stored = 0\nglobal $region = 0\n"
  "[ResourceObserved]\ntype = StructuredBuffer\narray = 1\ndata = R32_FLOAT 0.375\n"
  "[ShaderOverrideFilter]\n"+ps+"filter_index = 7\n"
  "[ShaderOverrideRender]\n"+ps+"if ps == 7 && draw_type == 1\n$d = vertex_count\nendif\npost $d = $d + 1\n"
  "[TextureOverrideStored]\nhash = 00000001\nmatch_vulkan = ps:"+hash+"\nstore = $stored, ResourceObserved, 0\n"
  "[TextureOverrideIndexed]\nhash = 00000002\nmatch_vulkan = ib:00123456\nmatch_first_index = 3\nmatch_index_count = 6\n$region = 2\n"
  "[ShaderOverrideUnavailable]\n"+ps+"$missing = 5\n$missing = cursor_x\n"
  "[ShaderOverrideGpu]\n"+ps+"draw = 3, 0\n"
  "[ShaderOverrideDispatch]\n"+cs+"if draw_type == 8\n$c = thread_group_count_x\nendif\npost $c = $c + 1\n",true}});
 const auto program=publicIniProgram("fixture/observation-public-libraries",libraries);
 assert(program->observedSections.size()==5&&program->indexObservers.count(0x123456));
 auto& dev=tintState().devices[device];
 tintState().commands.emplace(command,std::make_pair(device,TintCmd{}));
 const uint64_t shader=9715,layout=9716;
 tracker.shaderCreated(shader,module.data(),sizeof(module));
 tracker.pipelineCreated(gpuHandle(graphics),layout,{{VK_SHADER_STAGE_FRAGMENT_BIT,shader}});
 tracker.pipelineCreated(gpuHandle(compute),layout,{{VK_SHADER_STAGE_COMPUTE_BIT,shader}});
 tracker.bindPipeline(gpuHandle(command),false,gpuHandle(graphics));
 tracker.bindPipeline(gpuHandle(command),true,gpuHandle(compute));
 const auto old=publicObservers;
 const bool oldPublic=tracker.publicEnabled;tracker.publicEnabled=true;
 const auto oldTextures=std::atomic_load(&tracker.activeRenderMods);
 const auto oldDraw=gpuCmdDraw.load();
 const auto oldDispatch=upCmdDispatch.load();
 const bool oldRender=tracker.renderTextures,oldSkin=tracker.skinnedModel;
 tracker.renderTextures=false;tracker.skinnedModel=false;
 publicObservers=program;
 std::atomic_store(&tracker.activeRenderMods,std::make_shared<const Profiles>(Profiles{0}));
 gpuCmdDraw=+[](VkCommandBuffer,uint32_t,uint32_t,uint32_t,uint32_t){
  const auto& engine=tintState().devices.at(fake<VkDevice>(9711)).publicLogic;
  assert(engine&&engine->global("$d","Observations")->value==6.f&&engine->global("$missing","Observations")->value==0.f);
 };
 upCmdDispatch=+[](VkCommandBuffer,uint32_t,uint32_t,uint32_t){
  const auto& engine=tintState().devices.at(fake<VkDevice>(9711)).publicLogic;
  assert(engine&&engine->global("$c","Observations")->value==4.f);
 };
 resourceOnCmdDraw(command,6,1,0,0);
 skinOnCmdDispatch(command,4,1,1);
 assert(dev.textureLogic.empty()&&dev.logic.empty());
 assert(dev.publicLogic->global("$d","Observations")->value==7.f&&dev.publicLogic->global("$c","Observations")->value==5.f);
 assert(dev.publicLogic->global("$stored","Observations")->value==0.375f);
 const auto warnings=tracker.takeTextureEvents();
 assert(std::count_if(warnings.begin(),warnings.end(),[](const auto& event){
  return event.first=="vulkan-public-observation"&&event.second.find("cursor_x")!=std::string::npos;
 })==1);
 tracker.bindPipeline(gpuHandle(command),false,0);
 assert(!PublicPass(command,false).observed);
 const auto queue=fake<VkQueue>(9788);
 tintState().queues[queue]={device,1};
 const auto oldHot=tracker.hotReload;tracker.hotReload=true;
 auto indices=observerFixture(0x123456);
 tracker.created(9700,sizeof indices,0x40);tracker.bound(9700,9701,0);
 tracker.mapped(9701,0,sizeof indices,indices.data());tracker.indexBound(9700,0,gpuHandle(command),0);
 {PublicPass pass(command,false);pass.draw({true,6,1,0,0,0,{{0x123456,0,9}}});pass.emitted();}
 submittedCommand(queue,command);
 assert(dev.publicLogic->global("$region","Observations")->value==0.f);
 {PublicPass pass(command,false);pass.draw({true,6,1,3,0,0,{{0x123456,3,9}}});pass.emitted();}
 assert(dev.publicLogic->global("$region","Observations")->value==0.f);
 submittedCommand(queue,command);
 tracker.hotReload=oldHot;tracker.unmapped(9701);tracker.destroyed(9700);tintState().queues.erase(queue);
 assert(dev.publicLogic->global("$region","Observations")->value==2.f);
 publicObservers.reset();
 auto savedPrograms=std::move(texturePrograms);
 TextureProgram local;
 local.original.emplace();
 local.original->files.push_back({"","[ShaderOverrideLocal]\n"+cs+
  "if draw_type == 9 && indirect_offset == 16\n handling = skip\n draw = from_caller\nendif\npost draw = from_caller\n"});
 TextureRoute route;route.terms=*ms::vkcap::resourceMatches(std::string("cs:")+hash);
 local.original->shaders.emplace_back("ShaderOverrideLocal",std::move(route));
 texturePrograms.push_back(std::move(local));indexTextureHashes();
 tintState().commands.at(command).second.compute=compute;
 static unsigned nativeDispatches=0,nativeBarriers=0;
 const auto originalIndirect=gpuCmdDispatchIndirect.exchange(+[](VkCommandBuffer cmd,VkBuffer buffer,VkDeviceSize offset){
  assert(cmd==fake<VkCommandBuffer>(9712)&&buffer==fake<VkBuffer>(9717)&&offset==16);
  ++nativeDispatches;
 });
 const auto originalBarrier=upCmdPipelineBarrier.exchange(+[](VkCommandBuffer,VkPipelineStageFlags source,VkPipelineStageFlags target,
  VkDependencyFlags,uint32_t count,const VkMemoryBarrier* barriers,uint32_t,const VkBufferMemoryBarrier*,uint32_t,const VkImageMemoryBarrier*){
  assert(count==1&&(source&VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT)&&(target&VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT));
  assert(barriers[0].dstAccessMask&VK_ACCESS_INDIRECT_COMMAND_READ_BIT);++nativeBarriers;
 });
 resourceOnCmdDispatchIndirect(command,fake<VkBuffer>(9717),16);
 assert(nativeDispatches==2&&nativeBarriers==1);
 upCmdPipelineBarrier=originalBarrier;gpuCmdDispatchIndirect=originalIndirect;
 texturePrograms=std::move(savedPrograms);indexTextureHashes();
 publicObservers=old;tracker.publicEnabled=oldPublic;
 gpuCmdDraw=oldDraw;upCmdDispatch=oldDispatch;
 tracker.renderTextures=oldRender;tracker.skinnedModel=oldSkin;
 std::atomic_store(&tracker.activeRenderMods,oldTextures);
 tracker.pipelineDestroyed(gpuHandle(graphics));tracker.pipelineDestroyed(gpuHandle(compute));
 tracker.shaderDestroyed(shader);
 tracker.beginCommands(gpuHandle(command));
 tintState().commands.erase(command);tintState().devices.erase(device);
 std::cout<<"Vulkan public observation: PASS (draw and dispatch without a MOD match, pre/post, unknown host value rollback)\n";
}
static void pcRouteTrial(){
 using namespace ms;
 pcdb::Mesh mesh;mesh.mesh="Body";mesh.avatar="avatar_test";mesh.vertices=100;mesh.subs={{0,120},{120,240}};
 pcdb::DeviceMap device;pcdb::Db db;pcdb::Component component;
 component.avatar=10000107;component.indexes={0,120};component.counts={120,240};
 db.byIb["11223344"]={0};db.comps.push_back(component);
 PartSummary part;part.sourceDraws={{"11223344",0,0,120},{"11223344",1,120,240}};
 assert(ms::vkhook::pcSkinHashes(part,{},mesh,device,db,10000107)==std::set<uint32_t>{0x11223344});
 part.sourceDraws[1].count=239;
 assert(ms::vkhook::pcSkinHashes(part,{},mesh,device,db,10000107).empty());
 part.sourceDraws[1].count=240;
 device.byIb["11223344"]=mesh;device.byIb["11223344"].avatar="avatar_other";
 assert(ms::vkhook::pcSkinHashes(part,{},mesh,device,db,10000107).empty());
 device.byIb["11223344"]=mesh;part.sourceDraws.clear();
 LogicSpec legacy;legacy.passes={{"BodyA",{{"ib",0x11223344}},{},{{"first_index",0}}},
                                 {"BodyB",{{"ib",0x11223344}},{},{{"first_index",120}}}};
 assert(ms::vkhook::pcSkinHashes(part,legacy,mesh,device,db,10000107)==std::set<uint32_t>{0x11223344});
 assert(ms::vkhook::pcSkinHashes(part,legacy,mesh,pcdb::DeviceMap{},db,10000107).empty());
 legacy.passes.pop_back();
 assert(ms::vkhook::pcSkinHashes(part,legacy,mesh,device,db,10000107).empty());
}
static void vertexLayoutTrial(){
 std::array<VkVertexInputBindingDescription,3> bindings{{{0,40,VK_VERTEX_INPUT_RATE_VERTEX},
  {1,12,VK_VERTEX_INPUT_RATE_VERTEX},{2,0,VK_VERTEX_INPUT_RATE_VERTEX}}};
 std::array<VkVertexInputAttributeDescription,5> attributes{{{0,0,VK_FORMAT_R32G32B32_SFLOAT,0},
  {6,1,VK_FORMAT_R8G8B8A8_UNORM,0},{2,1,VK_FORMAT_R32G32_SFLOAT,4},
  {3,1,VK_FORMAT_R32G32_SFLOAT,4},{4,2,VK_FORMAT_R8G8B8A8_UNORM,12}}};
 VkPipelineVertexInputStateCreateInfo vertex{};
 vertex.vertexBindingDescriptionCount=bindings.size();vertex.pVertexBindingDescriptions=bindings.data();
 vertex.vertexAttributeDescriptionCount=attributes.size();vertex.pVertexAttributeDescriptions=attributes.data();
 VkPipelineInputAssemblyStateCreateInfo assembly{};assembly.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
 VkGraphicsPipelineCreateInfo pipeline{};pipeline.pVertexInputState=&vertex;pipeline.pInputAssemblyState=&assembly;
 auto packed=skinDrawLayout(pipeline,nullptr);
 assert(packed.bindings==3&&packed.attributes.stride==12&&!packed.attributes.packed());
 ms::VulkanSkinPayload mesh;mesh.vertices=2;
 for(unsigned b=0;b<40;b++)mesh.attributes.push_back(uint8_t(b+1));
 auto repacked=packSkinAttributes(mesh,packed.attributes);
 assert(repacked.size()==24&&repacked[0]==1&&repacked[11]==12&&repacked[12]==21&&repacked[23]==32);
 vertex.vertexAttributeDescriptionCount=2;
 auto colorOnly=skinDrawLayout(pipeline,nullptr);
 assert(colorOnly.attributes.bytes!=packed.attributes.bytes);
 assert(colorOnly.storage(20).bytes==packed.storage(20).bytes);
 assert(packSkinAttributes(mesh,colorOnly.storage(20))==repacked);
 vertex.vertexAttributeDescriptionCount=attributes.size();
 bindings[1].stride=24;
 auto padded=skinDrawLayout(pipeline,nullptr);
 assert(padded.bindings==3&&padded.attributes.stride==24&&packSkinAttributes(mesh,padded.attributes)[23]==0);
 assert(padded.storage(20).fits(mesh)&&padded.storage(20).bytes==padded.attributes.bytes);
 bindings[1].stride=8;attributes[1]={2,1,VK_FORMAT_R32G32_SFLOAT,0};vertex.vertexAttributeDescriptionCount=2;
 std::array<uint8_t,32> semantics{};semantics[2]=5;
 auto uvOnly=skinDrawLayout(pipeline,&semantics);
 assert(uvOnly.bindings==3&&uvOnly.attributes.stride==8&&packSkinAttributes(mesh,uvOnly.attributes)[8]==25);
 assert(!skinDrawLayout(pipeline,nullptr).bindings);
 {
  // A wider model may use a narrow depth pass and duplicate the last UV at two shader locations.
  ms::VulkanSkinPayload wide;wide.vertices=2;wide.attributeStride=28;
  for(unsigned b=0;b<56;++b)wide.attributes.push_back(uint8_t(b+1));
  auto narrow=packSkinAttributes(wide,packed.attributes);
  assert(narrow.size()==24&&narrow[12]==29&&narrow[23]==40);
  semantics[2]=7;
  auto third=skinDrawLayout(pipeline,&semantics);
  assert(packSkinAttributes(wide,third.attributes)[8]==49&&packSkinAttributes(mesh,third.attributes).empty());
  std::array<VkVertexInputAttributeDescription,7> extended{{attributes[0],{1,2,VK_FORMAT_R32G32B32_SFLOAT,0},
   {2,1,VK_FORMAT_R8G8B8A8_UNORM,0},{3,1,VK_FORMAT_R32G32_SFLOAT,4},{4,1,VK_FORMAT_R32G32_SFLOAT,12},
   {5,1,VK_FORMAT_R32G32_SFLOAT,20},{6,1,VK_FORMAT_R32G32_SFLOAT,20}}};
  vertex.pVertexAttributeDescriptions=extended.data();vertex.vertexAttributeDescriptionCount=extended.size();
  bindings[1].stride=28;
  for(unsigned history:{0u,40u}){
   bindings[2].stride=history;auto layout=skinDrawLayout(pipeline,nullptr);
   assert(layout.bindings==(history?7u:3u)&&layout.attributes.packed(wide.attributeStride));
   assert(packSkinAttributes(wide,layout.attributes)==wide.attributes&&!layout.attributes.fits(mesh));
  }
  // Compact auxiliary streams need semantics and may reorder the original UVs.
  auto compact=extended;
  compact[2]={2,1,VK_FORMAT_R32G32_SFLOAT,0};compact[3]={3,1,VK_FORMAT_R32G32_SFLOAT,8};
  vertex.pVertexAttributeDescriptions=compact.data();vertex.vertexAttributeDescriptionCount=4;
  bindings[1].stride=16;semantics[2]=7;semantics[3]=5;
  auto mapped=skinDrawLayout(pipeline,&semantics);
  assert(mapped.storage(28).bytes==mapped.attributes.bytes);
  auto pairs=packSkinAttributes(wide,mapped.attributes);
  assert(pairs.size()==32&&pairs[0]==21&&pairs[8]==5&&pairs[16]==49&&pairs[24]==33);
  assert(!skinDrawLayout(pipeline,nullptr).bindings);
  vertex.pVertexAttributeDescriptions=extended.data();vertex.vertexAttributeDescriptionCount=extended.size();
  bindings[1].stride=28;
  extended.back().offset=28;assert(!skinDrawLayout(pipeline,nullptr).bindings);
  bindings[1].stride=36;auto four=skinDrawLayout(pipeline,nullptr);
  assert(four.attributes.packed(36)&&!four.attributes.fits(wide));
  extended.back().offset=24;assert(!skinDrawLayout(pipeline,nullptr).bindings);
  extended.back().offset=28;extended.back().format=VK_FORMAT_R32G32_UINT;assert(!skinDrawLayout(pipeline,nullptr).bindings);
  vertex.pVertexAttributeDescriptions=attributes.data();bindings[2].stride=0;
 }
 bindings[1].stride=12;attributes[1]={6,1,VK_FORMAT_R8G8B8A8_UNORM,0};vertex.vertexAttributeDescriptionCount=attributes.size();
 bindings[0].stride=32;assert(!skinDrawLayout(pipeline,nullptr).bindings);bindings[0].stride=40;
 attributes[0].offset=12;assert(!skinDrawLayout(pipeline,nullptr).bindings);attributes[0].offset=0;
 const VkDynamicState topology=VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY;
 VkPipelineDynamicStateCreateInfo dynamic{};dynamic.dynamicStateCount=1;dynamic.pDynamicStates=&topology;
 pipeline.pDynamicState=&dynamic;assert(!skinDrawLayout(pipeline,nullptr).bindings);pipeline.pDynamicState=nullptr;
 VkPipelineShaderStageCreateInfo stage{};stage.stage=VK_SHADER_STAGE_VERTEX_BIT;stage.module=fake<VkShaderModule>(71);stage.pName="main";
 pipeline.stageCount=1;pipeline.pStages=&stage;
 const auto device=fake<VkDevice>(72);VkPipeline handle{};
 tintCreateGraphicsPipelines=+[](VkDevice,VkPipelineCache,uint32_t,const VkGraphicsPipelineCreateInfo*,const VkAllocationCallbacks*,VkPipeline* out){
  *out=fake<VkPipeline>(73);return VK_SUCCESS;
 };
 T().allSkins=true;
 assert(tintOnCreateGraphicsPipelines(device,{},1,&pipeline,nullptr,&handle)==VK_SUCCESS);
 auto& tracked=tintState().devices.at(device);
 assert(tracked.skin.drawLayouts.at(handle).bindings==3&&tracked.pipelines.empty());
 tintState().devices.erase(device);T().allSkins=false;
}
static void descriptorSets2Trial(){
 const auto indexDesc=bufferDescription({1024,VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_INDEX_BUFFER_BIT});
 assert(indexDesc.bindFlags==2&&indexDesc.knownBindFlags==0x8f);
 const auto opaque=bufferDescription({1024,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_INDEX_BUFFER_BIT});
 assert(opaque.bindFlags==2&&opaque.knownBindFlags==7);
 assert(bufferDescription({1024,0}).knownBindFlags==0);
#ifdef VK_KHR_maintenance6
 static unsigned coreCalls,khrCalls;
 const auto core=tintCmdBindDescriptorSets2.exchange(+[](VkCommandBuffer,const VkBindDescriptorSetsInfo*){++coreCalls;});
 const auto khr=tintCmdBindDescriptorSets2KHR.exchange(+[](VkCommandBuffer,const VkBindDescriptorSetsInfo*){++khrCalls;});
 const char* ext[]={"VK_KHR_maintenance6","VK_EXT_shader_object","VK_EXT_descriptor_buffer","VK_KHR_push_descriptor"};
 VkDeviceCreateInfo create{};create.ppEnabledExtensionNames=ext;create.enabledExtensionCount=3;
 assert(!unsupportedDescriptorState(create,VK_API_VERSION_1_3));
#ifdef VK_VERSION_1_4
 assert(!unsupportedDescriptorState(create,VK_API_VERSION_1_4));
 VkPhysicalDeviceVulkan14Features features{};features.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES;
 features.pushDescriptor=true;create.pNext=&features;
 assert(unsupportedDescriptorState(create,VK_API_VERSION_1_4));create.pNext=nullptr;
#endif
#ifdef VK_EXT_descriptor_buffer
 VkPhysicalDeviceDescriptorBufferFeaturesEXT descriptors{};
 descriptors.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT;
 create.pNext=&descriptors;assert(!unsupportedDescriptorState(create,VK_API_VERSION_1_3));
 descriptors.descriptorBuffer=true;assert(unsupportedDescriptorState(create,VK_API_VERSION_1_3));
 create.pNext=nullptr;
#endif
#ifdef VK_EXT_shader_object
 VkPhysicalDeviceShaderObjectFeaturesEXT objects{};
 objects.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_OBJECT_FEATURES_EXT;
 create.pNext=&objects;assert(!unsupportedDescriptorState(create,VK_API_VERSION_1_3));
 objects.shaderObject=true;assert(unsupportedDescriptorState(create,VK_API_VERSION_1_3));
 create.pNext=nullptr;
#endif
 create.enabledExtensionCount=4;assert(unsupportedDescriptorState(create,VK_API_VERSION_1_3));
 const auto device=fake<VkDevice>(9021);
 const auto command=fake<VkCommandBuffer>(9022);
 auto& state=tintState();state.devices.try_emplace(device);
 state.commands[command]={device,TintCmd{}};
 auto& cmd=state.commands.at(command).second;
 const bool oldSkin=T().skinnedModel,oldTextures=T().renderTextures;
 T().skinnedModel=true;T().renderTextures=true;
 VkDescriptorSet sets[]{fake<VkDescriptorSet>(9023),fake<VkDescriptorSet>(9024)};
 VkBindDescriptorSetsInfo info{};
 info.sType=VK_STRUCTURE_TYPE_BIND_DESCRIPTOR_SETS_INFO_KHR;info.layout=fake<VkPipelineLayout>(9025);
 info.descriptorSetCount=2;info.pDescriptorSets=sets;info.stageFlags=VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_COMPUTE_BIT;
 tintOnCmdBindDescriptorSets2(command,&info);
 assert(coreCalls==1&&cmd.set==sets[0]&&cmd.sampledSets[1]==sets[1]&&cmd.computeSets[1]==sets[1]);
 info.stageFlags=VK_SHADER_STAGE_FRAGMENT_BIT;info.firstSet=1;info.descriptorSetCount=1;
 tintOnCmdBindDescriptorSets2KHR(command,&info);
 assert(khrCalls==1&&cmd.sampledSets[1]==sets[0]&&cmd.computeSets[1]==sets[1]);
 info.layout={};tintOnCmdBindDescriptorSets2KHR(command,&info);
 assert(khrCalls==2&&!cmd.sampledSets[1]&&!cmd.set&&cmd.computeSets[1]==sets[1]);
 info.stageFlags=VK_SHADER_STAGE_COMPUTE_BIT;tintOnCmdBindDescriptorSets2(command,&info);
 assert(coreCalls==2&&!cmd.computeSets[1]&&cmd.computeRestoreUnknown);
 state.commands.erase(command);state.devices.erase(device);
 T().skinnedModel=oldSkin;T().renderTextures=oldTextures;
 tintCmdBindDescriptorSets2=core;tintCmdBindDescriptorSets2KHR=khr;
#endif
}
static void tintTrial(){
 const auto d=fake<VkDevice>(1);const auto c=fake<VkCommandBuffer>(2);const auto p=fake<VkPipeline>(3);
 const auto layout=fake<VkPipelineLayout>(4);const auto original=fake<VkDescriptorSet>(5);const auto a=fake<VkImageView>(6),b=fake<VkImageView>(7);
 auto& dev=tintState().devices[d];dev.pipelineLayouts[layout]={2};dev.pipelines[p]=layout;
 tintState().commands[c]={d,TintCmd{}};
 TintSet& game=dev.sets[original];game.shape=2;game.written=3;
 game.images[0]={fake<VkSampler>(8),a,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
 game.images[1]={fake<VkSampler>(9),b,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
 dev.images[a].info.image=fake<VkImage>(10);dev.images[a].info.components.a=VK_COMPONENT_SWIZZLE_A;dev.images[a].generation=1;
 static std::vector<uintptr_t> call;static unsigned creates=0,updates=0;
 tintCreateDescriptorPool=+[](VkDevice,const VkDescriptorPoolCreateInfo*,const VkAllocationCallbacks*,VkDescriptorPool* out){*out=fake<VkDescriptorPool>(11);return VK_SUCCESS;};
 tintCreateDescriptorSetLayout=+[](VkDevice,const VkDescriptorSetLayoutCreateInfo* info,const VkAllocationCallbacks*,VkDescriptorSetLayout* out){assert(tintShape(*info)==2);*out=fake<VkDescriptorSetLayout>(12);return VK_SUCCESS;};
 tintCreateImageView=+[](VkDevice,const VkImageViewCreateInfo* info,const VkAllocationCallbacks*,VkImageView* out){
  assert(info->image==fake<VkImage>(10)&&info->components.a==VK_COMPONENT_SWIZZLE_A);
  assert((creates==0&&info->components.r==VK_COMPONENT_SWIZZLE_ZERO&&info->components.g==VK_COMPONENT_SWIZZLE_ONE&&info->components.b==VK_COMPONENT_SWIZZLE_ZERO)||
         (creates==1&&info->components.r==VK_COMPONENT_SWIZZLE_ONE&&info->components.g==VK_COMPONENT_SWIZZLE_ZERO&&info->components.b==VK_COMPONENT_SWIZZLE_ONE));
  *out=fake<VkImageView>(20+creates++);return VK_SUCCESS;};
 tintAllocateDescriptorSets=+[](VkDevice,const VkDescriptorSetAllocateInfo*,VkDescriptorSet* out){*out=fake<VkDescriptorSet>(30+updates);return VK_SUCCESS;};
 tintUpdateDescriptorSets=+[](VkDevice,uint32_t n,const VkWriteDescriptorSet* writes,uint32_t copies,const VkCopyDescriptorSet*){
  assert(n==2&&!copies&&writes[0].dstSet==fake<VkDescriptorSet>(30+updates));
  assert(writes[0].pImageInfo->imageView==fake<VkImageView>(20+updates)&&writes[0].pImageInfo->sampler==fake<VkSampler>(8));
  assert(writes[1].pImageInfo->imageView==fake<VkImageView>(7)&&writes[1].pImageInfo->sampler==fake<VkSampler>(9));++updates;};
 tintCmdBindPipeline=+[](VkCommandBuffer,VkPipelineBindPoint,VkPipeline){};
 tintCmdBindDescriptorSets=+[](VkCommandBuffer,VkPipelineBindPoint,VkPipelineLayout l,uint32_t first,uint32_t n,const VkDescriptorSet* sets,uint32_t offsets,const uint32_t*){
  assert(l==fake<VkPipelineLayout>(4)&&first==0&&n==1&&!offsets);call.push_back(reinterpret_cast<uintptr_t>(*sets));};
 cmdDrawIndexed=+[](void* cm,uint32_t n,uint32_t inst,uint32_t first,int32_t vertex,uint32_t fi){
  assert(cm==fake<VkCommandBuffer>(2)&&!vertex&&!fi&&inst==1&&((n==26226&&!first)||(n==4386&&first==26226)));call.push_back(100+first);};
 tintOnCmdBindPipeline(c,VK_PIPELINE_BIND_POINT_GRAPHICS,p);
 tintOnCmdBindDescriptorSets(c,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&original,0,nullptr);call.clear();
 // Synthetic buffer with the known CRC-32C variant. It is never sent to a driver or interpreted as geometry.
 std::vector<uint8_t> data(61224);const uint32_t tail=0x86c821d5;std::memcpy(data.data()+data.size()-4,&tail,4);
 T().allForms=false;T().probeOnly=true;T().setDrawHashes({ms::vkcap::paimonBodyHash});T().tintHooks=true;T().tintOn=true;
 T().created(40,data.size(),0x40);T().bound(40,41,0);T().mapped(41,0,data.size(),data.data());T().indexBound(40,0,reinterpret_cast<uintptr_t>(c),0);
 onCmdDrawIndexed(c,26226,1,0,0,0);onCmdDrawIndexed(c,4386,1,26226,0,0);onCmdDrawIndexed(c,26226,1,0,0,0);
 assert((call==std::vector<uintptr_t>{30,100,5,31,26326,5,30,100,5})&&creates==2&&updates==2&&T().tintDraws[0]==2&&T().tintDraws[1]==1);
 assert(game.images[0].imageView==a&&game.images[1].imageView==b);
 call.clear();T().setPaimonReplacement(false,true,"");onCmdDrawIndexed(c,26226,1,0,0,0);assert((call==std::vector<uintptr_t>{100}));
 call.clear();T().setPaimonReplacement(true,true,"");tintBegin(c);onCmdDrawIndexed(c,26226,1,0,0,0);assert((call==std::vector<uintptr_t>{100})&&T().tintMisses[0]==1);
 // Real views are substituted only after upload and only for the queue family that owns the images.
 tintOnCmdBindPipeline(c,VK_PIPELINE_BIND_POINT_GRAPHICS,p);
 tintOnCmdBindDescriptorSets(c,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&original,0,nullptr);call.clear();
 game.cache={};T().paimonTextureMod="sample";T().setPaimonReplacement(true,false,"sample");
 onCmdDrawIndexed(c,26226,1,0,0,0);assert((call==std::vector<uintptr_t>{100}));
 dev.upload.queued=true;dev.upload.usedFamily=8;dev.upload.images[0].view=fake<VkImageView>(22);dev.upload.images[1].view=fake<VkImageView>(23);
 dev.families[VkCommandPool{}]=9;call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);assert((call==std::vector<uintptr_t>{100}));
 dev.families[VkCommandPool{}]=8;call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);onCmdDrawIndexed(c,4386,1,26226,0,0);
 assert((call==std::vector<uintptr_t>{32,100,5,33,26326,5})&&creates==2&&updates==4);
 T().setPaimonReplacement(true,true,"other");call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);assert((call==std::vector<uintptr_t>{100}));
 // A skin draw changes all geometry bindings but restores them before returning to the game's recorder.
 T().skinnedModel=true;T().setPaimonReplacement(true,false,"sample");
 auto& state=tintState().commands[c].second;state.index=fake<VkBuffer>(101);state.indexType=VK_INDEX_TYPE_UINT16;
 state.vertex={fake<VkBuffer>(102),fake<VkBuffer>(103),fake<VkBuffer>(104)};
 auto& skin=dev.skin;skin.ready=true;skin.graphics[p]=3;
 skin.input[Attributes].buffer=fake<VkBuffer>(105);skin.input[Indices].buffer=fake<VkBuffer>(106);
 skin.output[state.vertex[0]]={{fake<VkBuffer>(107),{},10000},true};
 skin.output[state.vertex[2]]={{fake<VkBuffer>(108),{},10000},true};
 paimonSkin.slots[0]={6,120};
 upCmdBindVertexBuffers=+[](VkCommandBuffer,uint32_t first,uint32_t n,const VkBuffer* buffers,const VkDeviceSize*){
  assert(first==0&&n==3);auto id=reinterpret_cast<uintptr_t>(buffers[0]);
  assert((id==107&&buffers[1]==fake<VkBuffer>(105)&&buffers[2]==fake<VkBuffer>(108))||
    (id==102&&buffers[1]==fake<VkBuffer>(103)&&buffers[2]==fake<VkBuffer>(104)));call.push_back(id);};
 cmdBindIndexBuffer=+[](void*,uint64_t buffer,uint64_t offset,int32_t type){assert(!offset&&type==VK_INDEX_TYPE_UINT16);call.push_back(buffer);};
 cmdDrawIndexed=+[](void*,uint32_t n,uint32_t i,uint32_t start,int32_t v,uint32_t inst){assert(n==120&&i==1&&start==6&&!v&&!inst);call.push_back(120);};
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert((call==std::vector<uintptr_t>{32,107,106,120,101,102,5}));
 // Different mesh profiles learn independent input buffers from the confirmed graphics draw, not from a name or shape alone.
 T().allSkins=true;T().skinMods={"Alpha","Beta"};T().setSkinReplacement(true,true,{"Alpha","Beta"});
 skin.drawLayouts[p]={7,{20,{}}};
 sharedSkins.resize(2);skin.profiles.resize(2);
 TextureExecution position;
 assert(position.passive());
 position.originalIni=true;position.originalPipeline=p;position.pipeline=fake<VkPipeline>(9001);
 position.callerOffset.emplace().params[0]=.125f;
 position.bindings.push_back({1,{},fake<VkDescriptorSet>(9002),{},{},{},fake<VkPipelineLayout>(9003)});
 assert(position.offsetOnly()&&!position.passive());
 for(unsigned i=0;i<2;i++){
  auto& profile=sharedSkins[i];profile.originalVertices=123+i;profile.bones=10+i;profile.mesh->slots[0]={6+i,120+i*3};
  profile.images={~0u,~0u};auto& gpu=skin.profiles[i];gpu.ready=true;
  gpu.input[Indices].buffer=fake<VkBuffer>((i+1)*1000);gpu.input[Attributes].buffer=fake<VkBuffer>((i+1)*1000+1);
  state.vertex[0]=fake<VkBuffer>((i+1)*100);state.vertex[2]=fake<VkBuffer>((i+1)*100+1);
  const auto rest=fake<VkBuffer>((i+1)*100+2),weights=fake<VkBuffer>((i+1)*100+3);
  skin.seenOutputs[state.vertex[0]]={rest,weights,profile.originalVertices,profile.bones};
  assert(!tintDraw(c,0,{i,0}).replacement&&skin.sourceProfiles.at({rest,weights})==Profiles{i});
  skin.sharedOutput[{state.vertex[0],i}]={{fake<VkBuffer>((i+1)*100+4),{},120},true};
  auto plan=tintDraw(c,0,{i,0});assert(plan.replacement==original&&plan.slot.count==120+i*3&&plan.newIndex==gpu.input[Indices].buffer);
  const auto shifted=tintDraw(c,0,{i,0},0,nullptr,1,{},true,&position);
  assert(shifted.callerShader.pipeline==position.pipeline&&shifted.slot.count==plan.slot.count);
  assert(!tintDraw(c,0,{i,0}).callerShader.pipeline);
 }
 auto& profile=sharedSkins[1];profile.originalVertices=0;profile.bones=0;profile.mesh->requiredBones=21;
 profile.iniDraws={{{{8,6},{},{}},{{14,9},{},{}}}};
 for(auto& row:profile.iniDraws[0])row.images={~0u,~0u,~0u};
 profile.variants.vars={{"$vision",{0,1}}};profile.variants.defaults={{"$vision",1}};
 profile.replaceWhen.vars={"$vision"};profile.replaceWhen.allow={{0}};
 assert(!tintDraw(c,0,{1,0}).replacement);
 assert(T().skinBoneErrors[1]==(21u<<16|11u));
 skin.seenOutputs[state.vertex[0]].bones=21;
 assert(!tintDraw(c,0,{1,0}).replacement); // Default keeps the game's draw.
 T().setSkinChoices({{"Beta",{{"$vision",0}}}});
 auto generic=tintDraw(c,0,{1,0});assert(generic.replacement==original&&generic.draws.size()==2&&generic.draws[0].range.start==8&&generic.draws[1].range.count==9);
 {
  // A split IB can have an authored slot with no packed replacement row.
  // Its live decision is independent of the adjacent material's geometry.
  auto spec=std::make_shared<ms::LogicSpec>();
  const uint32_t hash=0x12345678;
  spec->files.push_back({"","",R"ini(
[TextureOverrideAll]
hash = 12345678
match_priority = 1
handling = skip
if first_index != 36
 drawindexed = auto
endif
[TextureOverrideSurface]
hash = 12345678
match_first_index = 0
ib = ResourceMesh
[TextureOverrideEmpty]
hash = 12345678
match_first_index = 18
if index_count == 9
 ib = null
endif
ps-t0 = ResourcePaint
[TextureOverrideUnsafe]
hash = 12345678
match_first_index = 27
ib = ResourceMesh
drawindexed = 3,0,0
ib = null
[TextureOverrideConditional]
hash = 12345678
match_first_index = 36
ib = ResourceMesh
if index_count == 9
 drawindexed = 3,0,0
else if index_count == 6
 drawindexed = 0,0,0
endif
[ResourceMesh]
[ResourcePaint]
)ini"});
  spec->parts["Surface"]={{"ib","Surface","ib"}};
  spec->passes.push_back({"Surface",{{"ib",hash}},{"ib"},{{"first_index",0}}});
  migoto::Engine definitions;
  definitions.load({{"",spec->files[0].text}},true);
  auto starts=ms::vkhook::unpackedSkinSegments(definitions,hash);
  assert(starts.erase(0)&&starts==std::set<uint32_t>({18,27,36}));
  profile.logic=spec;profile.logicPasses.resize(1);
  profile.logicPasses[0].pass=&spec->passes.front();
  ms::vkcap::SkinHit missing{1,0,18,9,hash,false,true};
  const auto suppressed=tintDraw(c,0,missing);
  assert(suppressed.skip&&!suppressed.replacement&&suppressed.draws.empty());
  assert(!tintDraw(c,0,missing,0,nullptr,1,{},false).skip);
  missing.count=6;
  assert(!tintDraw(c,0,missing).skip);
  missing.first=27;
  assert(!tintDraw(c,0,missing).skip);
  missing.first=36;
  assert(tintDraw(c,0,missing).skip);
  missing.count=3;
  assert(tintDraw(c,0,missing).skip);
  missing.count=9;
  assert(!tintDraw(c,0,missing).skip);
  dev.logic.erase(profile.logic.get());
  profile.logic.reset();profile.logicPasses.clear();
  std::cout<<"Vulkan split IB: PASS (null, zero and absent draws, live conditional fallback, earlier draw preserved)\n";
 }
 {
  auto shifted=[&]{return tintDraw(c,0,{1,0},0,nullptr,1,{},true,&position);};
  auto rows=shifted();assert(rows.draws.size()==2);
  for(const auto& row:rows.draws)assert(row.shader.pipeline==position.pipeline);
  profile.offsetRegex=true;assert(!shifted().draws.at(0).shader.pipeline);profile.offsetRegex=false;
  position.writesStorage=true;assert(!shifted().draws.at(0).shader.pipeline);position.writesStorage=false;
  position.originalPipeline={};assert(!shifted().draws.at(0).shader.pipeline);position.originalPipeline=p;
 }
 {
  auto spec=std::make_shared<ms::LogicSpec>();
  const uint32_t ibHash=0x12345678;
  spec->files.push_back({"","",R"ini(
[ResourceIB]
[TextureOverrideMesh]
hash = 12345678
handling = skip
draw = from_caller
ib = ResourceIB
drawindexedinstanced = 6, 2, 0, 0, FIRST_INSTANCE + 1
drawindexedinstanced = auto
)ini"});
  spec->resources={{"resourceib","mod-geometry"}};
  spec->parts["Mesh"]={{"ib","Mesh","ib"}};
  spec->passes.push_back({"Mesh",{{"ib",ibHash}},{"ib"},{}});
  spec->ordered=true;
  profile.logic=spec;
  profile.logicPasses.resize(1);
  auto& match=profile.logicPasses[0];match.pass=&spec->passes.front();
  const std::string signature="kind=drawindexed;count=6;start=0;base=0;ib=mod-geometry;|kind=drawindexed;count=auto;start=0;base=0;ib=mod-geometry;|";
  match.rows.emplace(signature,std::vector<size_t>{0,1});
  const ms::vkcap::SkinHit hit{1,0,0,9,ibHash};
  // A prevalidated hash-wide skip must not replay this slot's INI draws.
  auto omitted=hit;omitted.first=12;omitted.skipRemainder=true;
  const auto hidden=tintDraw(c,0,omitted);
  assert(hidden.skip&&hidden.draws.empty()&&!hidden.replacement);
  assert(!tintDraw(c,0,omitted,0,nullptr,1,{},false).skip);
  skin.seenOutputs[state.vertex[0]].bones=11;
  assert(!tintDraw(c,0,omitted).skip);
  skin.seenOutputs[state.vertex[0]].bones=21;
  const auto active=tintDraw(c,0,hit,5,nullptr,3);
  assert(active.replacement==original&&active.draws.size()==3);
  assert(active.draws[0].instances.callerGeometry&&active.draws[0].instances.first==5&&active.draws[0].instances.count==3);
  assert(active.draws[1].range.start==8&&active.draws[1].instances.count==2&&active.draws[1].instances.first==6);
  assert(active.draws[2].range.start==14&&active.draws[2].instances.count==3&&active.draws[2].instances.first==5);
  const auto shifted=tintDraw(c,0,hit,5,nullptr,3,{},true,&position);
  assert(shifted.draws.size()==active.draws.size());
  for(const auto& draw:shifted.draws)assert(draw.shader.pipeline==position.pipeline);
  const auto gate=skinGateArguments(shifted,{true,15,3,0,5},true,true);
  assert(gate&&gate->size()==4);
  assert(!tintDraw(c,0,hit,5,nullptr,2).replacement);
  std::cout<<"Vulkan Offset overlay: PASS (live, static, per-call isolation, gate slots and authored priority)\n";
  dev.logic.erase(profile.logic.get());
  profile.logic.reset();profile.logicPasses.clear();
 }

 const auto output=state.vertex[0],bones=fake<VkBuffer>(901);
 const auto seen=skin.seenOutputs.at(output);
 const std::array<VkDescriptorBufferInfo,4> job{{{seen.rest,0,40ull*seen.vertices},{seen.weights,0,32ull*seen.vertices},
                                                {bones,0,64ull*seen.bones},{output,0,40ull*seen.vertices}}};
 skin.storage=fake<VkDescriptorSetLayout>(906);skin.uniform=fake<VkDescriptorSetLayout>(907);skin.pool=fake<VkDescriptorPool>(908);
 auto& gpu=skin.profiles[1];gpu.count=fake<VkDescriptorSet>(902);
 skin.sharedRemaps[{output,bones,1,0,64ull*seen.bones,0,0,0,1}]=fake<VkDescriptorSet>(909);
 upCmdPipelineBarrier=+[](VkCommandBuffer,VkPipelineStageFlags,VkPipelineStageFlags,VkDependencyFlags,uint32_t,const VkMemoryBarrier*,uint32_t,const VkBufferMemoryBarrier*,uint32_t,const VkImageMemoryBarrier*){};
 static unsigned dispatches=0;
 upCmdDispatch=+[](VkCommandBuffer,uint32_t x,uint32_t y,uint32_t z){assert(x==1&&y==1&&z==1);++dispatches;};
 tintCmdBindDescriptorSets=+[](VkCommandBuffer,VkPipelineBindPoint,VkPipelineLayout,uint32_t,uint32_t,const VkDescriptorSet*,uint32_t,const uint32_t*){};
 profile.mesh->vertices=30;
 sharedSkinDispatch(d,c,state,dev,job,{},(seen.vertices+63)/64,[]{});
 assert(dispatches==1&&skin.sharedOutput.at({output,1}).revision==state.skinSources.at(output).revision);
 T().iniSkinRules[ms::vkcap::paimonBodyHash]={{1,0,0,26226}};
 upCmdBindVertexBuffers=+[](VkCommandBuffer,uint32_t,uint32_t n,const VkBuffer* buffers,const VkDeviceSize*){
  assert(n==3);call.push_back(reinterpret_cast<uintptr_t>(buffers[0]));};
 cmdBindIndexBuffer=+[](void*,uint64_t b,uint64_t o,int32_t){assert(!o);call.push_back(b);};
 cmdDrawIndexed=+[](void*,uint32_t count,uint32_t,uint32_t first,int32_t,uint32_t){call.push_back(first+count);};
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert((call==std::vector<uintptr_t>{204,2000,14,23,101,200})&&dispatches==1);
 auto shortJob=job;shortJob[2].range=20*64;
 sharedSkinDispatch(d,c,state,dev,shortJob,{},(seen.vertices+63)/64,[]{});
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert((call==std::vector<uintptr_t>{26226})&&dispatches==1);
 profile.rigid=true;skin.drawLayouts[p].bindings=3;state.vertex[0]=fake<VkBuffer>(800);
 gpu.input[Rest].buffer=fake<VkBuffer>(801);
 upCmdBindVertexBuffers=+[](VkCommandBuffer,uint32_t,uint32_t n,const VkBuffer* buffers,const VkDeviceSize*){
  assert(n==2);call.push_back(reinterpret_cast<uintptr_t>(buffers[0]));};
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert((call==std::vector<uintptr_t>{801,2000,14,23,101,800})&&dispatches==1);
 // An original depth or material pass without a supported texture descriptor can still use the skinned streams.
 profile.rigid=false;skin.drawLayouts[p].bindings=5;state.vertex[0]=output;state.set={};dev.pipelines.erase(p);
 sharedSkinDispatch(d,c,state,dev,job,{},(seen.vertices+63)/64,[]{});
 upCmdBindVertexBuffers=+[](VkCommandBuffer,uint32_t first,uint32_t n,const VkBuffer* buffers,const VkDeviceSize*){
  assert(n==1&&(first==0||first==2));call.push_back(reinterpret_cast<uintptr_t>(buffers[0]));};
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert((call==std::vector<uintptr_t>{204,204,2000,14,23,101,200,201})&&dispatches==2);
 // A pass can sample the lightmap alone. Use its named slot and preserve the other game sampler and the next draw.
 state.set=original;dev.pipelines[p]=layout;dev.textureSlots[p][1]=ms::vkcap::ResourceSlot{ResourceKind::Texture,0,1};profile.iniDraws[0][0].images={0,1,~0u};
 tintUpdateDescriptorSets=+[](VkDevice,uint32_t n,const VkWriteDescriptorSet* writes,uint32_t copies,const VkCopyDescriptorSet*){
  assert(n==2&&!copies&&writes[0].dstSet==fake<VkDescriptorSet>(34));
  assert(writes[0].pImageInfo->imageView==fake<VkImageView>(6)&&writes[0].pImageInfo->sampler==fake<VkSampler>(8));
  assert(writes[1].pImageInfo->imageView==fake<VkImageView>(23)&&writes[1].pImageInfo->sampler==fake<VkSampler>(9));++updates;
 };
 tintCmdBindDescriptorSets=+[](VkCommandBuffer,VkPipelineBindPoint point,VkPipelineLayout l,uint32_t first,uint32_t n,const VkDescriptorSet* sets,uint32_t,const uint32_t*){
  assert(point==VK_PIPELINE_BIND_POINT_GRAPHICS&&l==fake<VkPipelineLayout>(4)&&!first&&n==1);
  call.push_back(reinterpret_cast<uintptr_t>(*sets));
 };
 const auto expected=std::vector<uintptr_t>{34,204,204,2000,14,5,23,101,200,201};
 for(unsigned i=0;i<2;i++){
  if(i==1)dev.demandOnlySkins.insert(1); // No reservation: still bind the resident material.
  call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
  assert(call==expected&&updates==5&&dispatches==2&&T().lightMapDraws==i+1);
 }
 // A texture absent from the upload requests only the sampled role and leaves the game draw intact.
 sharedImages.resize(2);auto lightView=dev.upload.images[1].view;dev.upload.images[1].view={};
 refreshWarmSelection(dev);
 assert(dev.upload.warm==std::set<unsigned>{1});
 assert((dev.upload.protectedWarm==std::set<unsigned>{0,1}));
 dev.demandOnlySkins.insert(1);
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert((call==std::vector<uintptr_t>{26226})&&dev.upload.requested==std::set<unsigned>{1});
 dev.upload.images[1].view=lightView;dev.upload.requested.clear();dev.upload.warm.clear();sharedImages.clear();
 dev.demandOnlySkins.clear();
 // The same draw executor can select its model by a Vulkan shader and vertex upload without a PC IB rule.
 T().iniSkinRules.clear();
 const uint32_t code[]={0x07230203u,0x10000u,0u,8u,0u};const unsigned usedVertex=203;
 const auto hash=ms::vkcap::crc32c(0,code,sizeof code);const auto command=reinterpret_cast<uintptr_t>(c);
 T().resourceRules.push_back({{1,0,0,26226},{{{ms::vkcap::ResourceKind::Vertex,0,1},hash},{{ms::vkcap::ResourceKind::Shader,0,16},hash}}});
 T().created(usedVertex,sizeof code,0x80);T().bound(usedVertex,111,0);T().mapped(111,0,sizeof code,code);state.vertex[1]=fake<VkBuffer>(usedVertex);
 T().bindVertex(command,1,usedVertex,0);T().shaderCreated(210,code,sizeof code);
 T().pipelineCreated(gpuHandle(p),gpuHandle(layout),{{16,210}});T().bindPipeline(command,false,gpuHandle(p));
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);assert(call==expected&&T().lightMapDraws==3);
 // Packed GIMI effect channels share the ordinary descriptor cache and restore
 // the caller, without writing the unrelated game sampler.
 const auto savedSlots=dev.textureSlots.at(p);
 auto& rowImages=profile.iniDraws[0][0].images;
 const auto savedImages=rowImages;
 for(bool glow:{false,true}){
  auto& roles=dev.textureSlots.at(p);roles={};
  roles[glow?4:5]=ms::vkcap::ResourceSlot{ResourceKind::Texture,0,1};
  rowImages={};rowImages[glow?3:4]=1;rowImages[glow?4:3]=~0u;
  call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
  assert(call==expected&&T().lightMapDraws==3);
 }
 rowImages=savedImages;dev.textureSlots.at(p)=savedSlots;
 T().pipelineDestroyed(gpuHandle(p));call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);assert((call==std::vector<uintptr_t>{26226}));
 // A live draw runs the INI with the tracked IB, VB and call arguments. Present advances it once, then the
 // replacement draws bracket the game's own draw and restore its actual bindings before it runs.
 T().resourceRules.clear();T().iniSkinRules[ms::vkcap::paimonBodyHash]={{1,0,0,26226}};
 auto logic=std::make_shared<ms::LogicSpec>();logic->ordered=true;
 char hashes[80];std::snprintf(hashes,sizeof hashes,"hash=%08x\n",ms::vkcap::paimonBodyHash);
 std::string ini=R"ini(
[Constants]
global $ready = 0
global $inputs = 0
global $scope = 0
global $graphics_resources = 0
global persist $mode = 0
[Present]
post $inputs = 0
$ready = 1
[KeyMode]
key = k
type = cycle
$mode = 1
[ResourceMod]
[ResourceGame]
[ResourcePosition]
[ResourceBlend]
[ResourceColor]
[ResourceDepth]
[ResourceParams]
type = IniParams
[CommandListReplacement]
ResourceGame = ref ib
ib = ResourceMod
if $scope == 1
 run = CustomShaderOuter
else if $scope == 6 || $scope == 7
 run = CustomShaderOuter
 if $scope == 6
  drawindexed = 6, 0, 0
 else
  drawindexed = 6, 3, 0
 endif
else if $scope == 2
 run = CustomShaderStage
else if $scope == 3
 run = CustomShaderProcedural
 drawindexed = 6, 0, 0
else if $scope == 4
 handling = skip
 run = CustomShaderProcedural
else if $scope == 5
 handling = skip
 $mode = 1
 draw = auto
else
 drawindexed = 6, 0, 0
endif
ib = ResourceGame
[CustomShaderOuter]
cull = none
run = CustomShaderInner
[CustomShaderInner]
blend = add one one
post drawindexed = 6, 0, 0
[CustomShaderStage]
ps = Other.hlsl
$mode = 1
if $graphics_resources
 handling = skip
 ps-t17 = ref ResourceColor
 ps-t18 = ref ResourceDepth
 ps-cb19 = ResourceParams
 x0 = $graphics_resources / 4
endif
drawindexed = 6, 0, 0
[CustomShaderProcedural]
vs = Procedural.hlsl
$mode = 1
draw = 3, 2
drawinstanced = 6, 5, 7, 9
post draw = 9, 1
[CommandListAfter]
if !$graphics_resources && $scope != 4 && $scope != 5
 ib = ResourceMod
 if $mode == 1
  drawindexed = 3, 15, 0
 else
  drawindexed = 9, 6, 0
 endif
endif
[TextureOverrideBody]
)ini";
 ini+=hashes;
 ini+=R"ini(match_first_index=0
if $ready && index_count == 26226 && vertex_count == 124 && vb1 == 42
run = CommandListReplacement
post run = CommandListAfter
endif
[TextureOverrideVertex]
)ini";
 std::snprintf(hashes,sizeof hashes,"hash=%08x\nfilter_index=42\n",hash);ini+=hashes;
 ini+="[TextureOverridePosition]\nhash=11223344\n$inputs = $inputs + 1\nvb0=ResourcePosition\n"
      "[TextureOverrideBlend]\nhash=55667788\nvb1=ResourceBlend\nhandling=skip\ndraw=100000,0\nvb1=null\n";
 ini+="[TextureOverrideOtherGpu]\n";
 std::snprintf(hashes,sizeof hashes,"hash=%08x\n",ms::vkcap::paimonBodyHash);
 ini+=hashes;ini+="match_vulkan = vb0:12345678\nhandling = skip\n";
 logic->files.push_back({"","",ini});logic->resources["resourcemod"]="modib";
 logic->resources["resourceposition"]="rest";logic->resources["resourceblend"]="weights";
 logic->keys={{0,"KeyMode","cycle",false}};
 logic->passes={{"skin",{{"vb0",0x11223344},{"vb1",0x55667788}},{"vb0","vb1"},{}},
                {"Body",{{"ib",ms::vkcap::paimonBodyHash}},{"ib"},{{"first_index",0}}}};
 logic->parts["Body"]={{"ib","Body","ib"},{"position","skin","vb0"},{"blend","skin","vb1"}};
 logic->assignments={{{"$vision",0}}};
 logic->choices={{{"Body","original|kind=drawindexed;count=6;start=0;base=0;ib=modib;position=rest;blend=weights;|"
                          "kind=drawindexed;count=9;start=6;base=0;ib=modib;position=rest;blend=weights;|"}}};
 char bodyHash[9];std::snprintf(bodyHash,sizeof bodyHash,"%08x",ms::vkcap::paimonBodyHash);
 profile.logic=logic;profile.logicPasses={ms::vkhook::findSkinLogicPass(*logic,{bodyHash,0,0})};
 assert(profile.logicPasses.front().inputPass==&logic->passes.front());
 profile.persistFile="fixture/logic-persist/Beta.json";
 profile.variants.vars.push_back({"$mode",{0,1}});
 T().setSkinChoices({{"Beta",{{"$mode",0}}}},{{"Beta",{{"$mode",1}}}});
 profile.iniDraws[0][0].images={~0u,~0u,~0u};
 std::swap(profile.iniDraws[0][0],profile.iniDraws[0][1]); // Row order inherited from another outfit.
 indexLogicRows(profile.logicPasses.front(),*logic,profile.iniDraws.front());
 T().logicResources=true;
 const auto queue=fake<VkQueue>(999);
 tintState().queues[queue]={d,8};
 logicQueuePresent=+[](VkQueue,const VkPresentInfoKHR*){return VK_SUCCESS;};
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);assert((call==std::vector<uintptr_t>{26226}));
 logicOnQueuePresent(queue,nullptr);
 // Position can drive a sibling before this IB is drawn. A missing or
 // mismatched Blend must leave the INI untouched, even with a learned profile.
 auto producer=state.skinSources.at(output);
 producer.restIdentity={1,1,40ull*producer.vertices,0x11223344};
 producer.blendIdentity={2,1,32ull*producer.vertices,0x55667789};
 auto& session=dev.logic.at(logic.get());
 observeRecordedSkinInput(dev,1,producer);
 assert(session.driver.value("$inputs")==0&&session.skinPasses.empty());
 producer.blendIdentity.hash=0x55667788;
 observeRecordedSkinInput(dev,1,producer);
 observeRecordedSkinInput(dev,1,producer);
 assert(session.driver.value("$inputs")==1&&session.skinPasses.size()==1);
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert((call==std::vector<uintptr_t>{204,204,2000,14,101,200,201,26226,204,204,2000,23,101,200,201}));
 assert(session.driver.value("$inputs")==1);
 // Identical sibling draws share the committed input, but a provisional
 // selection must invalidate it even when the provisional draw rolls back.
 const auto inputKey=session.skinPasses.begin()->first;
 assert(session.appliedInput==inputKey);
 const auto expectedCalls=call;
 T().perf.enabled=true;
 const auto reused=T().perf.counts[RenderPerf::SkinInputReuse].load();
 const auto waiting=T().perf.counts[RenderPerf::MissingUpload].load();
 dev.upload.queued=false;
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert(call==std::vector<uintptr_t>{26226}&&T().perf.counts[RenderPerf::MissingUpload]==waiting+1);
 dev.upload.queued=true;
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert(call==expectedCalls&&session.driver.value("$inputs")==1);
 assert(T().perf.counts[RenderPerf::SkinInputReuse]==reused+1);
 T().perf.enabled=false;
 session.useInput(*std::get<2>(inputKey),{});
 assert(!session.appliedInput);
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert(session.appliedInput==inputKey&&call==expectedCalls&&session.driver.value("$inputs")==1);
 // The key's next result was never converted. Retain the complete original draw.
 T().queueSkinKeys({{"Beta","KeyMode",0}});
 logicOnQueuePresent(queue,nullptr);
 assert(!session.appliedInput&&session.driver.value("$inputs")==0&&session.skinPasses.empty());
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);assert((call==std::vector<uintptr_t>{26226}));
 auto saves=T().logicSaves("fixture/logic-persist/");
 assert(saves.size()==1&&saves.at(profile.persistFile)->values.at("$mode")==1&&saves.at(profile.persistFile)->appEdits.at("$mode")==1);
 T().logicWritten(profile.persistFile,saves.at(profile.persistFile));
 assert(T().logicStatus().at("Beta").keys.front().current==0);
 T().setSkinReplacement(true,false,{"Beta"});logicOnQueuePresent(queue,nullptr);
 assert(dev.logic.empty());
 T().setSkinReplacement(true,true,{"Beta"});onCmdDrawIndexed(c,26226,1,0,0,0);logicOnQueuePresent(queue,nullptr);
 assert(dev.logic.at(logic.get()).driver.restoredCount()==1);
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);assert((call==std::vector<uintptr_t>{26226}));
 T().setSkinChoices({{"Beta",{{"$mode",0}}}},{{"Beta",{{"$mode",2}}}});
 logicOnQueuePresent(queue,nullptr);
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert((call==std::vector<uintptr_t>{204,204,2000,14,101,200,201,26226,204,204,2000,23,101,200,201}));
 // The live model draws with both nested states, restores the caller pipeline, and issues its post draw.
 auto& driver=dev.logic.at(logic.get()).driver;
 profile.modelStates=std::make_shared<const ModelShaderStates>(ms::vkhook::modelShaderStates(driver.core().ini));
 const auto outer=profile.modelShader("customshaderouter"),inner=profile.modelShader("customshaderinner");
 assert(outer&&inner&&outer->state.rasterTouched&&inner->state.blendTouched);
 auto recipe=std::make_shared<customShader::Graphics>();
 dev.shaders.originals[p]=recipe;
 assert(driver.set("$scope",1));
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert((call==std::vector<uintptr_t>{26226})&&!dev.shaders.pending.empty());
 const auto& requested=dev.shaders.pending.back();
 assert((requested.shaders==std::vector<customShader::ShaderPtr>{outer,inner}));
 auto& cached=dev.shaders.cached.at(requested.key);
 cached.done=true;cached.variant.handle=fake<VkPipeline>(551);
 tintCmdBindPipeline=+[](VkCommandBuffer,VkPipelineBindPoint point,VkPipeline pipeline){
  assert(point==VK_PIPELINE_BIND_POINT_GRAPHICS);call.push_back(gpuHandle(pipeline));
 };
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert((call==std::vector<uintptr_t>{204,204,2000,551,14,3,101,200,201,26226,204,204,2000,23,101,200,201}));
 assert(state.gpuPipelines.count(fake<VkPipeline>(551)));
 // A second pass reuses the converted range, with the original pipeline restored between passes.
 assert(driver.set("$scope",6));
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 const auto customPass=std::find(call.begin(),call.end(),551u);
 assert(customPass!=call.end());
 const auto restored=std::find(customPass+1,call.end(),3u);
 assert(restored!=call.end()&&std::count(customPass+1,restored,14u)==1);
 const auto caller=std::find(restored+1,call.end(),26226u);
 assert(caller!=call.end()&&std::count(restored+1,caller,14u)==1&&std::count(caller+1,call.end(),23u)==1);
 assert(driver.set("$scope",7)); // Same count and bindings, different firstIndex.
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert((call==std::vector<uintptr_t>{26226}));
 assert(driver.set("$scope",2));call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert((call==std::vector<uintptr_t>{26226})&&driver.value("$mode")==0);
 const auto warnings=T().takeTextureEvents();
 assert(std::any_of(warnings.begin(),warnings.end(),[](const auto& event){
  return event.first=="vulkan-ini-unsupported"&&event.second.find("ps = Other.hlsl")!=std::string::npos;
 }));
 // Once the model converter supplies a compatible stage, use it for that nested draw only.
 const auto replacement=std::make_shared<customShader::Stage>();
 replacement->code={0x07230203};
 ms::vkhook::GraphicsStages compiledModelStages;
 for(const auto& [name,section]:driver.core().ini.sections){
  for(const auto& line:section.lines){
   if(migoto::lower(line.key)=="ps"&&line.val=="Other.hlsl"){compiledModelStages.emplace(std::make_pair(name,"ps"),replacement);}
  }
 }
 assert(compiledModelStages.size()==1);
 const auto compiledName=compiledModelStages.begin()->first.first;
 profile.modelStates=std::make_shared<const ModelShaderStates>(ms::vkhook::modelShaderStates(driver.core().ini,&compiledModelStages));
 assert(profile.modelShader(compiledName)->fragment==replacement);
 const std::string stageSignature="original|kind=drawindexed;count=6;start=0;base=0;ib=modib;position=rest;blend=weights;|"
                                  "kind=drawindexed;count=3;start=15;base=0;ib=modib;position=rest;blend=weights;|";
 profile.iniDraws.front().push_back({{23,3},{},{~0u,~0u,~0u}});
 profile.logicPasses.front().rows.emplace(stageSignature,std::vector<size_t>{1,2});
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert((call==std::vector<uintptr_t>{26226}));
 const auto& replacing=dev.shaders.pending.back();
 assert(replacing.shaders.back()->fragment==replacement);
 auto& compiledPass=dev.shaders.cached.at(replacing.key);
 compiledPass.done=true;compiledPass.variant.handle=fake<VkPipeline>(552);
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert(std::count(call.begin(),call.end(),552u)==1&&std::count(call.begin(),call.end(),26226u)==1);
 assert(driver.value("$mode")==1&&driver.set("$mode",0));
 compiledPass.variant.extra={{0,VK_SHADER_STAGE_FRAGMENT_BIT,{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,0,SpvDim2D,0,0,0,0}}};
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert((call==std::vector<uintptr_t>{26226})&&driver.value("$mode")==0);
 const auto extraWarnings=T().takeTextureEvents();
 assert(std::any_of(extraWarnings.begin(),extraWarnings.end(),[](const auto& event){
  return event.first=="vulkan-ini-unsupported"&&event.second.find("独立图形资源缺少 INI 快照")!=std::string::npos;
 }));
 // The same compiled stage can sample both kinds of detached attachments and get per-draw parameters.
 auto assets=std::make_shared<ShaderResourceAssets>();
 assets->parameterBuffers.insert("resourceparams");profile.shaderAssets=assets;
 const auto temporary=[&](uintptr_t id,VkFormat format,VkImageAspectFlags aspect,VkImageUsageFlags usage){
  const auto image=fake<VkImage>(id);
  const auto view=fake<VkImageView>(id+1);
  VkImageCreateInfo info{};
  info.imageType=VK_IMAGE_TYPE_2D;info.format=format;info.extent={8,8,1};
  info.samples=VK_SAMPLE_COUNT_1_BIT;info.mipLevels=info.arrayLayers=1;
  info.usage=usage|VK_IMAGE_USAGE_SAMPLED_BIT;
  dev.targets.image(image,info);
  const VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,nullptr,0,image,VK_IMAGE_VIEW_TYPE_2D,
                                 format,{}, {aspect,0,1,0,1}};
  dev.targets.view(view,vi);
  dev.filterableTemporaryAttachments.insert(format);
  auto ref=migoto::Ref::attached({gpuHandle(view),dev.targets.views.at(view).generation});
  ref.attachmentLease=std::make_shared<char>(0);
  assert(!managedAttachment(dev,ref));
  dev.temporaryImageLeases[view]=ref.attachmentLease;
  assert(managedAttachment(dev,ref));
  return ref;
 };
 const auto color=temporary(600,VK_FORMAT_R8G8B8A8_UNORM,VK_IMAGE_ASPECT_COLOR_BIT,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
 const auto depth=temporary(602,VK_FORMAT_D24_UNORM_S8_UINT,VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT,
                            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
 dev.temporaryDepthViews.emplace(fake<VkImageView>(603),fake<VkImageView>(604));
 driver.core().customResources["resourcecolor"]=color;
 driver.core().customResources["resourcedepth"]=depth;
 const std::string scopedSignature="kind=drawindexed;count=6;start=0;base=0;ib=modib;position=rest;blend=weights;|";
 profile.logicPasses.front().rows.emplace(scopedSignature,std::vector<size_t>{1});
 assert(driver.set("$graphics_resources",1));
 compiledPass.variant.set=1;compiledPass.variant.layout=fake<VkPipelineLayout>(605);
 compiledPass.variant.setLayout=fake<VkDescriptorSetLayout>(606);
 compiledPass.variant.extra={
  {17,VK_SHADER_STAGE_FRAGMENT_BIT,{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,0,SpvDim2D,0,0,0,0}},
  {18,VK_SHADER_STAGE_FRAGMENT_BIT,{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,0,SpvDim2D,0,0,0,0}},
  {19,VK_SHADER_STAGE_FRAGMENT_BIT,{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,16,0,0,0,0,0}}
 };
 compiledPass.variant.extra[1].resource.sampledScalar=VK_FORMAT_R32_SFLOAT;
 // While the parameter buffer is pending the whole draw falls back and the INI transaction does not commit.
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert((call==std::vector<uintptr_t>{26226})&&driver.value("$mode")==0);
 static unsigned allocatedGraphics=0;
 allocatedGraphics=0;
 tintAllocateDescriptorSets=+[](VkDevice,const VkDescriptorSetAllocateInfo* info,VkDescriptorSet* result){
  assert(*info->pSetLayouts==fake<VkDescriptorSetLayout>(606));
  *result=fake<VkDescriptorSet>(607+allocatedGraphics++);return VK_SUCCESS;
 };
 tintUpdateDescriptorSets=+[](VkDevice,uint32_t size,const VkWriteDescriptorSet* writes,uint32_t,const VkCopyDescriptorSet*){
  assert(size==3&&writes[0].dstBinding==17&&writes[1].dstBinding==18&&writes[2].dstBinding==19);
  assert(writes[0].pImageInfo->imageView==fake<VkImageView>(601)&&writes[0].pImageInfo->imageLayout==VK_IMAGE_LAYOUT_GENERAL);
  assert(writes[1].pImageInfo->imageView==fake<VkImageView>(604)&&writes[1].pImageInfo->imageLayout==VK_IMAGE_LAYOUT_GENERAL);
  assert(writes[2].pBufferInfo->buffer==fake<VkBuffer>(609+allocatedGraphics)&&writes[2].pBufferInfo->range==16);
 };
 tintCmdBindDescriptorSets=+[](VkCommandBuffer,VkPipelineBindPoint,VkPipelineLayout layout,uint32_t first,uint32_t n,
                               const VkDescriptorSet* sets,uint32_t offsets,const uint32_t*){
  assert(layout==fake<VkPipelineLayout>(605)&&first==1&&n==1&&!offsets);
  call.push_back(gpuHandle(*sets));
 };
 for(unsigned i=1;i<=2;i++){
  const std::array<float,4> params{float(i)/4,0,0,0};
  ms::Bytes bytes(sizeof params);std::memcpy(bytes.data(),params.data(),bytes.size());
  dev.iniBuffers[shaderParameters(dev,bytes)]={fake<VkBuffer>(609+i),{},16,16};
  assert(driver.set("$graphics_resources",float(i)));
  call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
  assert(std::count(call.begin(),call.end(),606u+i)==1&&std::count(call.begin(),call.end(),26226u)==0);
 }
 assert(allocatedGraphics==2&&state.attachmentPins.count(color.attachmentLease)&&state.attachmentPins.count(depth.attachmentLease));
 assert(state.gpuSets.count(fake<VkDescriptorSet>(607))&&state.gpuSets.count(fake<VkDescriptorSet>(608)));
 // A vertex-ID shader needs neither the packed indices selected by the INI nor the caller's instance range.
 auto procedural=std::make_shared<customShader::Stage>();
 procedural->code={0x07230203};
 compiledModelStages.emplace(std::make_pair("customshaderprocedural","vs"),procedural);
 profile.modelStates=std::make_shared<const ModelShaderStates>(ms::vkhook::modelShaderStates(driver.core().ini,&compiledModelStages));
 static std::vector<std::array<uint32_t,4>> nonIndexed;
 const auto previousDraw=gpuCmdDraw.load();
 gpuCmdDraw=+[](VkCommandBuffer,uint32_t count,uint32_t instances,uint32_t first,uint32_t firstInstance){
  nonIndexed.push_back({count,instances,first,firstInstance});
  call.push_back(616);
 };
 assert(driver.set("$scope",3)&&driver.set("$graphics_resources",0)&&driver.set("$mode",0));
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert(nonIndexed.empty()&&(call==std::vector<uintptr_t>{26226})&&driver.value("$mode")==0);
 const auto& proceduralRequest=dev.shaders.pending.back();
 assert(proceduralRequest.shaders.front()->vertex==procedural);
 auto& proceduralPipeline=dev.shaders.cached.at(proceduralRequest.key);
 proceduralPipeline.done=true;proceduralPipeline.variant.handle=fake<VkPipeline>(615);
 const std::vector<std::array<uint32_t,4>> expectedProcedural{{3,1,2,0},{6,5,7,9},{9,1,1,0}};
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert(nonIndexed==expectedProcedural);
 assert((call==std::vector<uintptr_t>{615,616,3,615,616,3,615,616,3,204,204,2000,14,101,200,201,26226,204,204,2000,26,101,200,201}));
 assert(driver.value("$mode")==1&&driver.set("$mode",0)&&driver.set("$scope",4));
 nonIndexed.clear();call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert(nonIndexed==expectedProcedural&&(call==std::vector<uintptr_t>{615,616,3,615,616,3,615,616,3}));
 procedural->bindings.input.emplace(customShader::Interface::Slot{0,0},VK_FORMAT_R32G32B32_SFLOAT);
 assert(driver.set("$mode",0));nonIndexed.clear();call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert(nonIndexed.empty()&&(call==std::vector<uintptr_t>{26226})&&driver.value("$mode")==0);
 // The original indexed call's count differs from the vertex count of its current VB0 view.
 assert(driver.set("$scope",5));
 const auto nativeVertex=gpuHandle(state.vertex[0]);
 dev.vertexFormats[p]={{0,{40,VK_VERTEX_INPUT_RATE_VERTEX,{{0,VK_FORMAT_R32G32B32_SFLOAT}}}}};
 T().created(nativeVertex,40*11,VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
 T().bindVertex(command,0,nativeVertex,0,40*7);
 call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert((nonIndexed==std::vector<std::array<uint32_t,4>>{{7,1,0,0}})&&
        (call==std::vector<uintptr_t>{616})&&driver.value("$mode")==1);
 T().destroyed(nativeVertex);
 assert(driver.set("$mode",0));nonIndexed.clear();call.clear();onCmdDrawIndexed(c,26226,1,0,0,0);
 assert(nonIndexed.empty()&&(call==std::vector<uintptr_t>{26226})&&driver.value("$mode")==0);
 gpuCmdDraw=previousDraw;
 T().takeTextureEvents();
 std::cout<<"Vulkan draw replacement: PASS (scoped textures, skinned vertex and index rebind, queue ownership, restoration and master switch)\n";
}
static void ordinaryTextureTrial(){
 using namespace ms::vkcap;
 const auto device=fake<VkDevice>(501);
 const auto command=fake<VkCommandBuffer>(502);
 const auto ui=fake<VkPipeline>(503),other=fake<VkPipeline>(504);
 const auto layout=fake<VkPipelineLayout>(505);
 const auto original=fake<VkDescriptorSet>(506),clone=fake<VkDescriptorSet>(507);
 const auto gameView=fake<VkImageView>(508),modView=fake<VkImageView>(509);
 const auto sampler=fake<VkSampler>(510);
 const auto cmd=gpuHandle(command);
 auto& tracker=T();
 tracker.enabled=true;tracker.allSkins=false;tracker.skinnedModel=false;tracker.renderTextures=true;
 tracker.renderResourceContexts=true;tracker.tintOn=false;
 tracker.renderMods={"texture-trial"};
 auto& dev=tintState().devices[device];
 const VkDescriptorSetLayoutBinding mixed[]={{3,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
                                            {5,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_VERTEX_BIT,nullptr},
                                            {6,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_VERTEX_BIT,nullptr}};
 const VkDescriptorSetLayoutCreateInfo mixedLayout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,3,mixed};
 const auto shape=mixedShape(dev,mixedLayout);assert(shape&&mixedShape(dev,mixedLayout)==shape);
 dev.pipelineLayouts[layout].sets[1]=shape;
 dev.pipelines[ui]=dev.pipelines[other]=layout;
 dev.upload.queued=true;dev.upload.images[0].view=modView;
 dev.families[{}]=0;
 tintState().commands[command]={device,TintCmd{}};
 auto& set=dev.sets[original];set.shape=shape;set.mixed=dev.mixedLayouts.at(shape);
 const auto written=(1u<<3)|(1u<<5)|(1u<<6);set.written=written;
 set.images[3]={sampler,gameView,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
 set.buffers[5]={fake<VkBuffer>(521),0,16};
 set.buffers[6]={fake<VkBuffer>(524),16,32};
 std::array<uint8_t,20> bytes{};
 bytes[0]=1;bytes[16]=2;bytes[17]=3;
 const auto hash=crc32c(0,bytes.data(),16),shader=crc32c(0,bytes.data()+16,4);
 tracker.created(511,bytes.size(),1);tracker.bound(511,512,0);tracker.mapped(512,0,bytes.size(),bytes.data());
 tracker.imageCreated(513,2,2,1,1,1,1,4);tracker.imageView(gpuHandle(gameView),513,0,0);
 tracker.copiedImage(0,511,513,{0,0,0,0,2,2,true});
 tracker.shaderCreated(514,bytes.data()+16,4);tracker.shaderCreated(515,bytes.data(),4);
 tracker.pipelineCreated(gpuHandle(ui),gpuHandle(layout),{{16,514}});
 tracker.pipelineCreated(gpuHandle(other),gpuHandle(layout),{{16,515}});
 const auto copiedFrom=fake<VkDescriptorSet>(525);
 tracker.created(521,16,0x10);tracker.created(524,48,0x10);
 tracker.descriptorLayout(516,{},{{3,1},{5,1},{6,1}});tracker.descriptorAllocated(gpuHandle(original),517,516);
 tracker.descriptorAllocated(gpuHandle(copiedFrom),517,516);
 tracker.descriptorWrite(gpuHandle(copiedFrom),3,0,{ResourceKind::Texture,gpuHandle(gameView)});
 tracker.descriptorWrite(gpuHandle(copiedFrom),5,0,{ResourceKind::Constant,521,0,16});
 tracker.descriptorWrite(gpuHandle(copiedFrom),6,0,{ResourceKind::Constant,524,16,32});
 dev.sets.emplace(copiedFrom,set);set.written=0;
 const VkCopyDescriptorSet descriptorCopies[]={
  {VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET,nullptr,copiedFrom,3,0,original,3,0,1},
  {VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET,nullptr,copiedFrom,5,0,original,5,0,1},
  {VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET,nullptr,copiedFrom,6,0,original,6,0,1}};
 tintUpdateDescriptorSets=+[](VkDevice,uint32_t,const VkWriteDescriptorSet*,uint32_t,const VkCopyDescriptorSet*){};
 tintOnUpdateDescriptorSets(device,0,nullptr,3,descriptorCopies);
 assert(set.written==written);
 TextureProgram program;
 program.ini="[Constants]\nglobal persist $enabled = 1\n[ResourceColor]\n";
 program.defaults["$enabled"]=1;program.vars["$enabled"]={0,1};
 program.persistFile="texture-trial";
 program.images["resourcecolor"].push_back({0,0,0});
 TextureRoute sampled;sampled.thisSet=1;sampled.thisBinding=3;sampled.vertices=6;sampled.ui=AvatarTexture;
 sampled.terms={{{ResourceKind::Texture,1,3},hash},{{ResourceKind::Shader,0,16},shader}};
 ms::vkhook::appendTextureRule(program,sampled,"if $enabled\nthis = ResourceColor\nendif\n");
 TextureRoute card=sampled;card.vertices=8;card.ui=NamecardTexture;
 ms::vkhook::appendTextureRule(program,card,"this = ResourceColor\n");
 TextureRoute indexed=sampled;indexed.vertices=-1;indexed.ib=paimonBodyHash;indexed.first=0;indexed.count=26226;
 indexed.thisBinding=~0u;indexed.terms.clear();indexed.total=30612;indexed.ui=0;
 dev.textureSlots[ui][0]=ResourceSlot{ResourceKind::Texture,1,3};
 ms::vkhook::appendTextureRule(program,indexed,"ps-t20 = ResourceColor\n");
 texturePrograms={std::move(program)};explicitTexturePrograms={0};textureIBPrograms[paimonBodyHash]={0};
 tracker.setSkinChoices({});tracker.setRenderReplacement(true,{"texture-trial"},"original");
 assert(tracker.ownsRenderMod("texture-trial"));
 static std::vector<uintptr_t> calls;
 tintCmdBindDescriptorSets=+[](VkCommandBuffer,VkPipelineBindPoint point,VkPipelineLayout,uint32_t first,uint32_t n,const VkDescriptorSet* bound,uint32_t offsets,const uint32_t*){
  assert(point==VK_PIPELINE_BIND_POINT_GRAPHICS&&first==1&&n==1&&!offsets);calls.push_back(gpuHandle(*bound));};
 tintCreateDescriptorSetLayout=+[](VkDevice,const VkDescriptorSetLayoutCreateInfo* info,const VkAllocationCallbacks*,VkDescriptorSetLayout* out){
  assert(info->bindingCount==3&&info->pBindings[0].binding==3&&info->pBindings[1].binding==5&&info->pBindings[2].binding==6);
  *out=fake<VkDescriptorSetLayout>(518);return VK_SUCCESS;};
 tintAllocateDescriptorSets=+[](VkDevice,const VkDescriptorSetAllocateInfo*,VkDescriptorSet* out){*out=fake<VkDescriptorSet>(507);return VK_SUCCESS;};
 tintUpdateDescriptorSets=+[](VkDevice,uint32_t n,const VkWriteDescriptorSet* writes,uint32_t copies,const VkCopyDescriptorSet*){
  assert(n==3&&!copies&&writes[0].dstBinding==3&&writes[0].pImageInfo->imageView==fake<VkImageView>(509)&&writes[0].pImageInfo->sampler==fake<VkSampler>(510));
  assert(writes[1].dstBinding==5&&writes[1].descriptorType==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER&&writes[1].pBufferInfo->buffer==fake<VkBuffer>(521));};
 gpuCmdDraw=+[](VkCommandBuffer,uint32_t n,uint32_t,uint32_t,uint32_t){calls.push_back(n);};
 cmdDrawIndexed=+[](void*,uint32_t n,uint32_t,uint32_t,int32_t,uint32_t){calls.push_back(n);};
 tintOnCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,1,1,&original,0,nullptr);
 tintOnCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_GRAPHICS,ui);
 calls.clear();resourceOnCmdDraw(command,6,1,0,0);
 assert((calls==std::vector<uintptr_t>{gpuHandle(clone),6,gpuHandle(original)}));
 assert(tracker.renderedUi[0].load()==AvatarTexture);
 calls.clear();resourceOnCmdDraw(command,8,1,0,0);
 assert((calls==std::vector<uintptr_t>{gpuHandle(clone),8,gpuHandle(original)}));
 assert(tracker.renderedUi[0].load()==(AvatarTexture|NamecardTexture));
 calls.clear();resourceOnCmdDraw(command,12,1,0,0);
 tintOnCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_GRAPHICS,other);
 resourceOnCmdDraw(command,6,1,0,0);assert((calls==std::vector<uintptr_t>{12,6}));
 tracker.setSkinChoices({{"texture-trial",{{"$enabled",0}}}});
 tintOnCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_GRAPHICS,ui);
 calls.clear();resourceOnCmdDraw(command,6,1,0,0);assert((calls==std::vector<uintptr_t>{6}));
 assert(tracker.savedLogic("texture-trial","",true)->at("$enabled")==0);
 std::vector<uint8_t> index(61224);const uint32_t tail=0x86c821d5;std::memcpy(index.data()+index.size()-4,&tail,4);
 tracker.setDrawHashes({paimonBodyHash});
 tracker.created(519,index.size(),0x40);tracker.bound(519,520,0);tracker.mapped(520,0,index.size(),index.data());
 tracker.indexBound(519,0,cmd,0);
 calls.clear();onCmdDrawIndexed(command,26226,1,0,0,0);onCmdDrawIndexed(command,4386,1,26226,0,0);
 assert((calls==std::vector<uintptr_t>{gpuHandle(clone),26226,gpuHandle(original),4386}));
 tracker.setRenderReplacement(false,{"texture-trial"},"original");
 calls.clear();onCmdDrawIndexed(command,26226,1,0,0,0);assert((calls==std::vector<uintptr_t>{26226}&&set.images[3].imageView==gameView));
 // The raw host binds actual resources. Shader command lists can decide when to run the original texture override.
 auto rawHash=[](uint32_t value){char s[9];std::snprintf(s,sizeof s,"%08x",value);return std::string(s);};
 auto& direct=texturePrograms[0];direct.rules.clear();direct.original.emplace();auto& ini=*direct.original;
 // A static original-hash rule uses the same descriptor clone without starting the INI engine.
 ini.hashes={hash};ini.staticTextures={{hash,0}};
 indexTextureHashes();dev.textureLogic.clear();
 tracker.setRenderReplacement(true,{"texture-trial"},"original");
 calls.clear();resourceOnCmdDraw(command,6,1,0,0);
 assert((calls==std::vector<uintptr_t>{gpuHandle(clone),6,gpuHandle(original)}));
 assert(dev.textureLogic.empty()&&set.images[3].imageView==gameView);
 ini.staticTextures.clear();
 // A different PC image hash can target only the reflected descriptor on
 // a whole, identified mesh. A raw match on the same descriptor wins.
 ini.hashes={0x87654321};ini.images={{"resourcecolor","resourcecolor"}};
 ini.files={{"","[ResourceColor]\nfilename = a.dds\n[TextureOverrideDiffuse]\nhash = 87654321\nthis = ResourceColor\n"
                "[TextureOverrideDirect]\nhash = "+rawHash(hash)+"\nif 0\nthis = ResourceColor\nendif\n"}};
 ini.diffuseAliases[paimonBodyHash]={0x87654321,uint32_t(index.size()/2),"TextureOverrideDiffuse"};
 indexTextureHashes();
 auto whole=[&](){calls.clear();onCmdDrawIndexed(command,uint32_t(index.size()/2),1,0,0,0);};
 whole();
 assert((calls==std::vector<uintptr_t>{gpuHandle(clone),index.size()/2,gpuHandle(original)}));
 ini.diffusePeers[0x12345321]=30;indexTextureHashes();
 ms::vkcap::RenderDraw peer{true,30,1,0,0,0};
 peer.indices.push_back({0x12345321,0,30});
 const auto primarySlot=dev.textureSlots[ui][0];dev.textureSlots[ui][0].reset();
 const auto peerPlan=planTextureDraw(command,peer);
 assert(peerPlan&&peerPlan->originalIni&&!peerPlan->bindings.empty());
 peer.indices.front().observable=false;
 const auto stalePlan=planTextureDraw(command,peer);
 assert(!stalePlan||stalePlan->bindings.empty());
 ini.diffusePeers.clear();dev.textureSlots[ui][0]=primarySlot;
 ini.hashes.insert(hash);indexTextureHashes();whole();
 assert((calls==std::vector<uintptr_t>{index.size()/2}));
 ini.diffuseAliases.clear();dev.textureLogic.clear();
 ini.hashes={0x88881111};
 ini.files={{"","[TextureOverrideHideTrim]\nhash = 88881111\nhandling = skip\n"}};
 ini.hideAliases[paimonBodyHash]={0x88881111,uint32_t(index.size()/2),"TextureOverrideHideTrim"};
 indexTextureHashes();whole();assert(calls.empty());
 calls.clear();onCmdDrawIndexed(command,6,1,0,0,0);assert((calls==std::vector<uintptr_t>{6}));
 ini.hideAliases.clear();dev.textureLogic.clear();
 const auto sampledSlot="ps-t"+std::to_string(32+tintBindings+3);
 const auto vertexHash=crc32c(0,bytes.data(),bytes.size());
 ini.hashes={hash,paimonBodyHash,vertexHash};ini.images={{"resourcecolor","resourcecolor"},{"resourcebody","resourcebody"}};
 // A PC material slot may refer to a different Vulkan set and binding.
 ini.materialWrites[paimonBodyHash].push_back({"TextureOverrideIndex","ps-t0","resourcecolor",26226,4386,0});
 direct.images["resourcebody"].push_back({1,1,1});
 const std::string source="[Constants]\nglobal persist $rejected = 0\n"
  "[ResourceColor]\n[ResourceBody]\n[ResourceAlias]\n[CommandListReplace]\nResourceAlias = ref ResourceColor\nthis = ref ResourceAlias\n"
  "[TextureOverrideRaw]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 6\nrun = CommandListReplace\n"
  "[TextureOverrideIndex]\nhash = "+rawHash(paimonBodyHash)+"\nmatch_first_index = 26226\nps-t0 = ResourceColor\n"
  "[TextureOverrideVertex]\nhash = "+rawHash(vertexHash)+"\nmatch_vertex_count = 12\n"
  "Resource\\GIMI\\Diffuse = ref ResourceColor\nrun = CommandList\\GIMI\\SetTextures\n"
  "[TextureOverrideUnmappedSlot]\nhash = "+rawHash(vertexHash)+"\nmatch_vertex_count = 14\n"
  "Resource\\GIMI\\Diffuse = ref ResourceBody\nrun = CommandList\\GIMI\\SetTextures\nps-t5 = ResourceBody\n"
  "[TextureOverrideFace]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 14\nthis = ResourceColor\n"
  "[TextureOverrideReplay]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 16\n"
  "handling = skip\nthis = ResourceColor\ndraw = from_caller\nthis = ResourceBody\n"
  "[TextureOverrideMulti]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 18\n"
  "ResourceAlias = ref this\nthis = ResourceColor\ndraw = 7, 0\nthis = ref ResourceAlias\ndrawinstanced = 5, 1, 7, 0\n"
  "[TextureOverrideAfter]\nhash = "+rawHash(vertexHash)+"\nmatch_vertex_count = 18\npost draw = 6, 12\n"
  "[TextureOverrideRejectedRange]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 20\n"
  "handling = skip\n$rejected = 1\nthis = ResourceColor\ndraw = from_caller\ndraw = 21, 0\n"
  "[TextureOverrideRejectedCopy]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 22\n"
  "handling = skip\ndraw = 2, 0\nResourceAlias = copy this\ndraw = from_caller\n"
  "[TextureOverrideIndexedDraws]\nhash = "+rawHash(paimonBodyHash)+"\nmatch_index_count = 24\n"
  "handling = skip\ndrawindexedinstanced = 6, 2, 0, -3, 1\ndrawindexedinstanced = 18, 1, 6, -3, 2\n"
  "[TextureOverrideUniform]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 26\n"
  "ResourceAlias = ref vs-cb49\nvs-cb49 = ref vs-cb50\ndraw = 9, 0\nvs-cb49 = ref ResourceAlias\n"
  "[ResourceTemporaryUniform]\n[TextureOverrideTemporaryUniform]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 27\n"
  "ResourceAlias = ref vs-cb49\nvs-cb49 = ref ResourceTemporaryUniform\ndraw = 8, 0\nvs-cb49 = ref ResourceAlias\n"
  "[TextureOverrideVertexRef]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 28\n"
  "ResourceAlias = ref vb0\nvb0 = ref vb1\ndraw = 10, 0\nvb0 = ref ResourceAlias\n"
  "[TextureOverrideClear]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 30\n"
  "draw = 7, 0\npre clear = o0 0.25\ndraw = 5, 7\npost clear = o0 0.75\n"
  "[TextureOverrideClearRejected]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 31\n"
  "handling = skip\n$rejected = 1\ndraw = 6, 0\npre clear = o0 0.25\ndraw = 32, 0\n"
  "[ResourceAttachment]\n"
  "[TextureOverrideSaveAttachment]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 32\n"
  "pre ResourceAttachment = ref o0\npre ResourceAttachment = ref o1 unless_null\n"
  "[TextureOverrideClearAttachment]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 33\n"
  "pre $rejected = 1\nif ResourceAttachment !== null\nclear = ResourceAttachment 0.25\nendif\n"
  "[TextureOverrideResetAttachment]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 34\n"
  "pre ResourceAttachment = ref o1\n"
  "[ResourceTemporaryDepth]\n"
  "[TextureOverrideSampleTemporaryDepth]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 35\n"
  "handling = skip\n$rejected = 1\n"+sampledSlot+" = ref ResourceTemporaryDepth\ndraw = from_caller\n"
  "[TextureOverrideEye]\nhash = 12345678\nmatch_vulkan = texture:"+rawHash(hash)+"\nmatch_vertex_count = 15\nrun = CommandList\\PaintLib\\Apply\n"
  "[ShaderOverrideExplicit]\nhash = 0102030405060708\nmatch_vulkan = ps:"+rawHash(shader)+"\nchecktextureoverride = "+sampledSlot+"\n";
 ini.files={{"",source},{"helper\\Paint.ini","namespace = PaintLib\n[CommandListApply]\nthis = ref ResourceColor\n"}};
 addGimiTextureApi(ini.files);
 dev.textureSlots[other][0]=ResourceSlot{ResourceKind::Texture,1,3};
 TextureRoute eye;eye.vertices=15;
 ini.overrides.push_back({0x12345678,"TextureOverrideEye",eye,{ResourceKind::Texture},hash});
 TextureRoute shaderRoute;shaderRoute.vertices=6;shaderRoute.terms={{{ResourceKind::Shader,0,16},shader}};
 ini.shaders={{"ShaderOverrideExplicit",shaderRoute}};
 indexTextureHashes();
 tracker.setRenderReplacement(true,{"texture-trial"},"original");
 tintOnCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_GRAPHICS,ui);
 calls.clear();resourceOnCmdDraw(command,6,1,0,0);
 assert((calls==std::vector<uintptr_t>{gpuHandle(clone),6,gpuHandle(original)}));
 tintOnCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_GRAPHICS,other);
 calls.clear();resourceOnCmdDraw(command,6,1,0,0);
 assert((calls==std::vector<uintptr_t>{gpuHandle(clone),6,gpuHandle(original)}));
 tracker.created(522,bytes.size(),0x80);tracker.bound(522,523,0);
 const Copy upload{0,0,bytes.size()};tracker.copied(511,522,&upload,1);tracker.bindVertex(cmd,0,522,0);
 calls.clear();resourceOnCmdDraw(command,12,1,0,0);
 assert((calls==std::vector<uintptr_t>{gpuHandle(clone),12,gpuHandle(original)}));
 calls.clear();resourceOnCmdDraw(command,14,1,0,0);
 assert((calls==std::vector<uintptr_t>{gpuHandle(clone),14,gpuHandle(original)}));
 calls.clear();resourceOnCmdDraw(command,16,1,0,0);
 assert((calls==std::vector<uintptr_t>{gpuHandle(clone),16,gpuHandle(original)}));
 calls.clear();onCmdDrawIndexed(command,26226,1,0,0,0);onCmdDrawIndexed(command,4386,1,26226,0,0);
 assert((calls==std::vector<uintptr_t>{26226,gpuHandle(clone),4386,gpuHandle(original)}));
 assert(tracker.renderedOriginalIni[0].load());
 dev.upload.assets={{std::make_shared<SkinImageFile>(SkinImageFile{"/models/texture-trial","v2",0,"texture.json"}),
                     {2,2,0,16},false,"textures/0.rgba"}};
 dev.upload.imageKeys={imageKey(dev.upload.assets[0])};
 auto& uploaded=dev.upload.images[0];
 uploaded.format=VK_FORMAT_BC1_RGBA_SRGB_BLOCK;uploaded.mips=2;uploaded.payload=16;uploaded.submittedAt=textureNow();
 calls.clear();resourceOnCmdDraw(command,15,1,0,0);resourceOnCmdDraw(command,15,1,0,0);
 assert((calls==std::vector<uintptr_t>{gpuHandle(clone),15,gpuHandle(original),gpuHandle(clone),15,gpuHandle(original)}));
 const auto events=tracker.takeTextureEvents();
 assert(events.size()==1&&events[0].first=="vulkan-texture-first-bind"&&events[0].second.find("format=BC1_RGBA_SRGB_BLOCK mips=2 upload_bytes=16")!=std::string::npos&&
        events[0].second.find("route=original-ini set=1 binding=3")!=std::string::npos&&events[0].second.find("match_to_bind_us=")!=std::string::npos);
 calls.clear();resourceOnCmdDraw(command,18,1,0,0);
 assert((calls==std::vector<uintptr_t>{gpuHandle(clone),7,gpuHandle(original),5,18,6}));
 calls.clear();resourceOnCmdDraw(command,20,1,0,0);resourceOnCmdDraw(command,22,1,0,0);
 assert((calls==std::vector<uintptr_t>{20,22}));
 const auto rejected=tracker.takeTextureEvents();
 assert(rejected.size()==2&&rejected[0].second.find("绘制参数或几何范围未通过校验")!=std::string::npos&&
        rejected[1].second.find("ResourceAlias = copy this")!=std::string::npos);
 assert(dev.textureLogic.at({0,true}).engine().global("$rejected","")->value==0);
 static std::vector<std::array<int,5>> indexedCalls;
 cmdDrawIndexed=+[](void*,uint32_t n,uint32_t i,uint32_t start,int32_t base,uint32_t instance){
  indexedCalls.push_back({int(n),int(i),int(start),base,int(instance)});
 };
 onCmdDrawIndexed(command,24,2,0,-3,1);
 assert((indexedCalls==std::vector<std::array<int,5>>{{6,2,0,-3,1},{18,1,6,-3,2}}));
 tintAllocateDescriptorSets=+[](VkDevice,const VkDescriptorSetAllocateInfo*,VkDescriptorSet* out){*out=fake<VkDescriptorSet>(526);return VK_SUCCESS;};
 tintUpdateDescriptorSets=+[](VkDevice,uint32_t n,const VkWriteDescriptorSet* writes,uint32_t,const VkCopyDescriptorSet*){
  assert(n==3&&writes[0].pImageInfo->imageView==fake<VkImageView>(508)&&writes[1].dstBinding==5);
  const auto& cb=*writes[1].pBufferInfo;
  assert(cb.buffer==fake<VkBuffer>(524)&&cb.offset==16&&cb.range==32);
 };
 calls.clear();resourceOnCmdDraw(command,26,1,0,0);
 assert((calls==std::vector<uintptr_t>{526,9,gpuHandle(original),26}));
 const auto temporary=fake<VkBuffer>(548);
 auto& transient=dev.temporaryBuffers[{1,"resourcetemporaryuniform",32,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT}];
 transient.gpu={temporary,{},32,32,17};
 transient.usage=VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
 transient.reference.kind=migoto::Ref::Buffer;
 transient.reference.hashKnown=false;
 transient.reference.buffer={gpuHandle(temporary),17,0,32};
 transient.reference.bufferLease=std::make_shared<char>(0);
 dev.temporaryBuffersByHandle.emplace(temporary,&transient);
 dev.textureLogic.at({0,true}).engine().customResources["resourcetemporaryuniform"]=transient.reference;
 tintAllocateDescriptorSets=+[](VkDevice,const VkDescriptorSetAllocateInfo*,VkDescriptorSet* out){*out=fake<VkDescriptorSet>(549);return VK_SUCCESS;};
 tintUpdateDescriptorSets=+[](VkDevice,uint32_t n,const VkWriteDescriptorSet* writes,uint32_t,const VkCopyDescriptorSet*){
  assert(n==3&&writes[1].dstBinding==5);
  const auto& bound=*writes[1].pBufferInfo;
  assert(bound.buffer==fake<VkBuffer>(548)&&bound.offset==0&&bound.range==16);
 };
 calls.clear();resourceOnCmdDraw(command,27,1,0,0);
 assert((calls==std::vector<uintptr_t>{549,8,gpuHandle(original),27}));
 assert(tintState().commands.at(command).second.gpuBuffers.count(temporary));
 const VkVertexInputBindingDescription streams[]={{0,12,VK_VERTEX_INPUT_RATE_VERTEX},{1,12,VK_VERTEX_INPUT_RATE_VERTEX}};
 const VkVertexInputAttributeDescription attributes[]={{0,0,VK_FORMAT_R32G32B32_SFLOAT,0},{1,1,VK_FORMAT_R32G32B32_SFLOAT,0}};
 const VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,nullptr,0,2,streams,2,attributes};
 VkGraphicsPipelineCreateInfo pipeline{};pipeline.pVertexInputState=&input;
 dev.vertexFormats[other]=fixedVertexFormats(pipeline);
 const VkBuffer vertices[]={fake<VkBuffer>(528),fake<VkBuffer>(529)};
 const VkDeviceSize offsets[]={16,32};
 tracker.created(528,512,0x80);tracker.created(529,528,0x80);
 recordVertexBindings(command,0,2,vertices,offsets);
 upCmdBindVertexBuffers=+[](VkCommandBuffer,uint32_t first,uint32_t n,const VkBuffer* buffers,const VkDeviceSize* offsets){
  assert(first==0&&n==1);calls.push_back(gpuHandle(*buffers));calls.push_back(*offsets);
 };
 calls.clear();resourceOnCmdDraw(command,28,1,0,0);
 assert((calls==std::vector<uintptr_t>{529,32,10,528,16,28}));
 dev.vertexFormats[other][1].stride=20;
 calls.clear();resourceOnCmdDraw(command,28,1,0,0);
 assert((calls==std::vector<uintptr_t>{28}));
 tracker.destroyed(524);skinForgetBuffer(device,fake<VkBuffer>(524));
 assert(!dev.clones.at(fake<VkDescriptorSet>(526)).valid);
 calls.clear();resourceOnCmdDraw(command,26,1,0,0);
 assert((calls==std::vector<uintptr_t>{26}));
 const auto clearImage=fake<VkImage>(539);
 const auto clearView=fake<VkImageView>(540);
 const auto clearPass=fake<VkRenderPass>(541);
 const auto clearFramebuffer=fake<VkFramebuffer>(542);
 auto& targetCatalog=dev.targets;
 const auto colorFormat=VK_FORMAT_R8G8B8A8_UNORM;
 const auto samples=VK_SAMPLE_COUNT_1_BIT;
 const auto attachmentLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
 targetCatalog.images.emplace(clearImage,attachments::Image{colorFormat,{8,8},VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,samples,1,1,1});
 targetCatalog.views.emplace(clearView,attachments::View{clearImage,colorFormat,{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1},2,1});
 attachments::RenderPass pass;
 pass.generation=3;
 pass.attachments.push_back({0,colorFormat,samples,VK_ATTACHMENT_LOAD_OP_LOAD,VK_ATTACHMENT_STORE_OP_STORE,
  VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,attachmentLayout,attachmentLayout});
 pass.subpasses.emplace_back().color[0]={0,attachmentLayout};
 targetCatalog.passes.emplace(clearPass,std::move(pass));
 targetCatalog.framebuffers.emplace(clearFramebuffer,attachments::Framebuffer{{{clearView,2}},{8,8},1,4});
 auto& commandState=tintState().commands.at(command).second;
 commandState.targets={clearPass,clearFramebuffer,{{0,0},{8,8}},3,4,0,true};
 dev.unprotectedPools.insert(commandState.pool);
 const auto oldClear=gpuCmdClearAttachments.load();
 gpuCmdClearAttachments=+[](VkCommandBuffer,uint32_t count,const VkClearAttachment* clear,uint32_t rects,const VkClearRect* rect){
  assert(count==1&&rects==1&&clear->aspectMask==VK_IMAGE_ASPECT_COLOR_BIT&&clear->colorAttachment==0);
  assert(rect->rect.extent.width==8&&rect->rect.extent.height==8&&rect->layerCount==1);
  const float value=clear->clearValue.color.float32[0];
  assert(value==.25f||value==.75f);
  calls.push_back(value==.25f?6001:6002);
 };
 calls.clear();resourceOnCmdDraw(command,30,1,0,0);
 assert((calls==std::vector<uintptr_t>{7,6001,5,30,6002}));
 calls.clear();resourceOnCmdDraw(command,31,1,0,0);
 assert((calls==std::vector<uintptr_t>{31}));
 assert(dev.textureLogic.at({0,true}).engine().global("$rejected","")->value==0);
 commandState.conditionalRendering=true;
 calls.clear();resourceOnCmdDraw(command,30,1,0,0);
 assert((calls==std::vector<uintptr_t>{30}));
 commandState.conditionalRendering=false;
 auto& clearLogic=dev.textureLogic.at({0,true}).engine();
 auto* changed=clearLogic.global("$rejected","");
 calls.clear();resourceOnCmdDraw(command,32,1,0,0);resourceOnCmdDraw(command,33,1,0,0);
 assert((calls==std::vector<uintptr_t>{32,6001,33})&&changed->value==1);
 assert(clearLogic.customResources.at("resourceattachment")==migoto::Ref::attached({gpuHandle(clearView),2}));
 calls.clear();resourceOnCmdDraw(command,34,1,0,0);resourceOnCmdDraw(command,33,1,0,0);
 assert((calls==std::vector<uintptr_t>{34,33}));
 assert(clearLogic.customResources.at("resourceattachment").kind==migoto::Ref::Null);
 calls.clear();resourceOnCmdDraw(command,32,1,0,0);
 changed->value=0;
 // A still-live view on a different framebuffer attachment is not the current o0.
 const auto otherView=fake<VkImageView>(543);
 targetCatalog.views.emplace(otherView,attachments::View{clearImage,colorFormat,{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1},5,1});
 auto& currentView=targetCatalog.framebuffers.at(clearFramebuffer).views[0];
 currentView={otherView,5};
 resourceOnCmdDraw(command,33,1,0,0);
 assert((calls==std::vector<uintptr_t>{32,33})&&changed->value==0);
 // Reuse the handle with a new view generation and reject the stale alias.
 targetCatalog.views.at(clearView).generation=6;
 currentView={clearView,6};
 calls.clear();resourceOnCmdDraw(command,33,1,0,0);
 assert((calls==std::vector<uintptr_t>{33})&&changed->value==0);
 const auto nativeDepth=fake<VkImage>(550),layerDepth=fake<VkImage>(551);
 const auto layerView=fake<VkImageView>(552),depthSample=fake<VkImageView>(553);
 const auto depthFormat=VK_FORMAT_D24_UNORM_S8_UINT;
 const auto depthLayout=VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL;
 const auto depthUsage=VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
 targetCatalog.images.emplace(nativeDepth,attachments::Image{depthFormat,{8,8},depthUsage,samples,1,1,7});
 targetCatalog.images.emplace(layerDepth,attachments::Image{depthFormat,{8,8},depthUsage,samples,1,1,8});
 targetCatalog.views.emplace(gameView,attachments::View{nativeDepth,depthFormat,{VK_IMAGE_ASPECT_DEPTH_BIT,0,1,0,1},9,7});
 targetCatalog.views.emplace(layerView,attachments::View{layerDepth,depthFormat,
  {VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT,0,1,0,1},10,8});
 dev.temporaryDepthViews.emplace(layerView,depthSample);
 auto depthRef=migoto::Ref::attached({gpuHandle(layerView),10});
 depthRef.attachmentLease=std::make_shared<char>(0);
 dev.temporaryImageLeases[layerView]=depthRef.attachmentLease;
 clearLogic.customResources["resourcetemporarydepth"]=depthRef;
 set.images[3].imageLayout=depthLayout;
 dev.samplers[sampler]={};
 static unsigned writesToDepth;
 writesToDepth=0;
 tintAllocateDescriptorSets=+[](VkDevice,const VkDescriptorSetAllocateInfo*,VkDescriptorSet* out){*out=fake<VkDescriptorSet>(554);return VK_SUCCESS;};
 tintUpdateDescriptorSets=+[](VkDevice,uint32_t n,const VkWriteDescriptorSet* writes,uint32_t copies,const VkCopyDescriptorSet*){
  assert(n==3&&!copies&&writes[0].dstBinding==3);
  const auto& image=*writes[0].pImageInfo;
  assert(image.imageView==fake<VkImageView>(553)&&image.imageLayout==VK_IMAGE_LAYOUT_GENERAL&&image.sampler==fake<VkSampler>(510));
  ++writesToDepth;
 };
 calls.clear();resourceOnCmdDraw(command,35,1,0,0);resourceOnCmdDraw(command,35,1,0,0);
 assert((calls==std::vector<uintptr_t>{554,35,gpuHandle(original),554,35,gpuHandle(original)}));
 assert(writesToDepth==1&&changed->value==1&&set.images[3].imageView==gameView&&set.images[3].imageLayout==depthLayout);
 assert(commandState.attachmentPins.count(depthRef.attachmentLease));
 changed->value=0;
 dev.samplers[sampler].magFilter=VK_FILTER_LINEAR; // This depth format is nearest-only in the fixture.
 calls.clear();resourceOnCmdDraw(command,35,1,0,0);
 assert((calls==std::vector<uintptr_t>{35})&&changed->value==0&&writesToDepth==1);
 dev.samplers[sampler].magFilter=VK_FILTER_NEAREST;
 currentView={layerView,10}; // Reading the active output through an alias must never record a draw.
 calls.clear();resourceOnCmdDraw(command,35,1,0,0);
 assert((calls==std::vector<uintptr_t>{35})&&changed->value==0&&writesToDepth==1);
 currentView={clearView,6};
 set.images[3].imageLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
 commandState.targets={};
 dev.unprotectedPools.erase(commandState.pool);
 gpuCmdClearAttachments=oldClear;
 assert(tracker.takeTextureEvents().size()>=2);
 std::cout<<"Vulkan INI attachment clear: PASS (between draws, caller order and atomic fallback)\n";
 // Each original INI replay uses its own buffer bindings and restores the caller's offsets and index format.
 dev.vertexFormats[other][1].stride=12;
 dev.vertexFormats[other][1].rate=VK_VERTEX_INPUT_RATE_INSTANCE;
 skinBoundIndex(command,fake<VkBuffer>(519),2,VK_INDEX_TYPE_UINT16);
 cmdBindIndexBuffer=+[](void*,uint64_t buffer,uint64_t offset,int32_t type){
  calls.insert(calls.end(),{uintptr_t(buffer),uintptr_t(offset),uintptr_t(type)});
 };
 cmdDrawIndexed=+[](void*,uint32_t n,uint32_t i,uint32_t start,int32_t base,uint32_t instance){
  calls.push_back(n);
  indexedCalls.push_back({int(n),int(i),int(start),base,int(instance)});
 };
 auto rawVertices=std::make_shared<IniGeometry>(),rawIndices=std::make_shared<IniGeometry>();
 rawVertices->stride=12;rawVertices->bytes.resize(8*12);
 rawVertices->typedFormat=VK_FORMAT_R32G32B32_SFLOAT;
 rawIndices->indexWidth=4;rawIndices->stride=4;
 rawIndices->bytes={0,0,0,0, 1,0,0,0, 7,0,0,0, 2,0,0,0};
 rawIndices->buildIndexRanges();
 ini.shaders.clear();ini.overrides.clear();ini.hashes={hash};
 ini.buffers={{"resourcenewvb",rawVertices},{"resourcenewib",rawIndices}};
 dev.iniBuffers[rawVertices]={fake<VkBuffer>(530),{},96,96};
 dev.iniBuffers[rawIndices]={fake<VkBuffer>(531),{},16,16};
 const auto rawBindings="ResourceAlias = ref ResourceNewVB\nvb0 = ref ResourceAlias\nib = ref ResourceNewIB\n";
 ini.files={{"","[ResourceAlias]\n[ResourceNewVB]\n[ResourceNewIB]\n[ResourceSavedVB]\n"
  "[TextureOverrideGeometry]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 6\nhandling = skip\n"+rawBindings+
  "drawindexedinstanced = 3, 2, 1, -1, 3\ndraw = 2, 6\n"
  "[TextureOverrideRejectGeometry]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 7\nhandling = skip\n"+rawBindings+
  "drawindexed = 3, 1, 0\ndrawindexed = 4, 1, 0\n"
  "[TextureOverrideAutoGeometry]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 8\nhandling = skip\n"+rawBindings+
  "drawindexedinstanced = auto\n"
  "[TextureOverrideAutoVB]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 9\nhandling = skip\n"
  "draw = auto\nvb0 = ref ResourceNewVB\ndraw = auto\n"
  "[TextureOverrideAliasedVB]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 10\nhandling = skip\n"
  "vb0 = ref vb1\ndraw = auto\n"
  "[TextureOverrideNullVB]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 11\nhandling = skip\n"
  "vb0 = null\ndraw = auto\n"
  "[TextureOverrideStreamOutput]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 13\nhandling = skip\n"
  "drawauto = 1\n"
  "[TextureOverrideSavedVB]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 14\nhandling = skip\n"
  "vb0 = ref ResourceSavedVB\ndraw = auto\n"}};
 indexTextureHashes();dev.textureLogic.clear();
 indexedCalls.clear();calls.clear();resourceOnCmdDraw(command,6,1,0,0);
 assert((indexedCalls==std::vector<std::array<int,5>>{{3,2,1,-1,3}}));
 assert((calls==std::vector<uintptr_t>{530,0,531,0,VK_INDEX_TYPE_UINT32,3,519,2,VK_INDEX_TYPE_UINT16,528,16,
                                      530,0,531,0,VK_INDEX_TYPE_UINT32,2,519,2,VK_INDEX_TYPE_UINT16,528,16}));
 const auto& pins=tintState().commands.at(command).second.gpuBuffers;
 assert(pins.count(fake<VkBuffer>(530))&&pins.count(fake<VkBuffer>(531)));
 gpuCmdBindIndexBuffer2=+[](VkCommandBuffer,VkBuffer buffer,VkDeviceSize offset,VkDeviceSize size,VkIndexType type){
  calls.insert(calls.end(),{uintptr_t(gpuHandle(buffer)),uintptr_t(offset),uintptr_t(type),uintptr_t(size)});
 };
 resourceOnCmdBindIndexRange<gpuCmdBindIndexBuffer2>(command,fake<VkBuffer>(519),2,18,VK_INDEX_TYPE_UINT16);
 indexedCalls.clear();calls.clear();resourceOnCmdDraw(command,6,1,0,0);
 assert((calls==std::vector<uintptr_t>{530,0,531,0,VK_INDEX_TYPE_UINT32,3,519,2,VK_INDEX_TYPE_UINT16,18,528,16,
                                      530,0,531,0,VK_INDEX_TYPE_UINT32,2,519,2,VK_INDEX_TYPE_UINT16,18,528,16}));
 indexedCalls.clear();calls.clear();resourceOnCmdDraw(command,7,1,0,0);
 assert(indexedCalls.empty()&&(calls==std::vector<uintptr_t>{7}));
 calls.clear();resourceOnCmdDraw(command,8,3,0,2);
 assert((indexedCalls==std::vector<std::array<int,5>>{{4,3,0,0,2}}));
 indexedCalls.clear();
 calls.clear();resourceOnCmdDraw(command,9,3,4,2);
 assert((calls==std::vector<uintptr_t>{41,530,0,8,528,16}));
 dev.vertexFormats[other][1].rate=VK_VERTEX_INPUT_RATE_VERTEX;
 tracker.bindVertex(cmd,1,529,32,12*20);
 calls.clear();resourceOnCmdDraw(command,9,1,0,0);
 assert((calls==std::vector<uintptr_t>{9})); // The other stream cannot supply all 41 vertices.
 calls.clear();resourceOnCmdDraw(command,10,1,0,0);
 assert((calls==std::vector<uintptr_t>{529,32,20,528,16}));
 calls.clear();resourceOnCmdDraw(command,11,1,0,0);
 assert(calls.empty());
 calls.clear();resourceOnCmdDraw(command,13,1,0,0);
 assert((calls==std::vector<uintptr_t>{13}));
 dev.vertexFormats[other][1].rate=VK_VERTEX_INPUT_RATE_INSTANCE;
 tracker.bindVertex(cmd,1,529,32);
 const auto originalVB=vertexSources(command,dev,commandState).at("vb0");
 auto savedVB=migoto::Ref::game(0);
 savedVB.resource=originalVB.identity;savedVB.buffer=storeBufferRef(originalVB.buffer);
 dev.textureLogic.at({0,true}).engine().customResources["resourcesavedvb"]=std::move(savedVB);
 tracker.bindVertex(cmd,0,528,16,12*31);
 calls.clear();resourceOnCmdDraw(command,14,1,0,0);
 assert((calls==std::vector<uintptr_t>{14})); // A saved reference cannot inherit a new range on the same handle.
 tracker.bindVertex(cmd,0,528,16);
 dev.vertexFormats[other][0].stride=16;
 calls.clear();resourceOnCmdDraw(command,6,1,0,0);
 assert(indexedCalls.empty()&&(calls==std::vector<uintptr_t>{6}));

 // A CustomShader must keep the caller until every replay can execute, then restore the pipeline after each draw.
 ini.buffers.clear();
 ini.files={{"","[TextureOverrideShader]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 12\nhandling = skip\n"
  "run = CustomShaderScoped\n[CustomShaderScoped]\ncull = none\ndraw = 6, 0\ndraw = 6, 6\n"}};
 auto effect=std::make_shared<customShader::Shader>();
 effect->version=1;
 effect->state.rasterTouched=true;effect->state.cull=VK_CULL_MODE_NONE;
 ini.customShaders.emplace("customshaderscoped",effect);
 auto recipe=std::make_shared<customShader::Graphics>();
 auto module=std::make_shared<customShader::Stage>();module->code={0x07230203};
 for(auto& stage:recipe->stages){stage.module=module;}
 dev.shaders.originals.emplace(other,recipe);
 tintCreateShaderModule=+[](VkDevice,const VkShaderModuleCreateInfo*,const VkAllocationCallbacks*,VkShaderModule* out){
  *out=fake<VkShaderModule>(532);return VK_SUCCESS;
 };
 tintDestroyShaderModule=+[](VkDevice,VkShaderModule,const VkAllocationCallbacks*){};
 tintCreateGraphicsPipelines=+[](VkDevice,VkPipelineCache,uint32_t n,const VkGraphicsPipelineCreateInfo* p,
                                 const VkAllocationCallbacks*,VkPipeline* out){
  assert(n==1&&p->pRasterizationState->cullMode==VK_CULL_MODE_NONE);
  *out=fake<VkPipeline>(533);return VK_SUCCESS;
 };
 tintDestroyPipeline=+[](VkDevice,VkPipeline,const VkAllocationCallbacks*){};
 tintCmdBindPipeline=+[](VkCommandBuffer,VkPipelineBindPoint,VkPipeline p){calls.push_back(gpuHandle(p));};
 indexTextureHashes();dev.textureLogic.clear();
 calls.clear();resourceOnCmdDraw(command,12,1,0,0);
 assert((calls==std::vector<uintptr_t>{12})&&dev.shaders.pending.size()==1);
 serviceCustomShaders(device,dev);dev.shaders.running.wait();serviceCustomShaders(device,dev);
 calls.clear();resourceOnCmdDraw(command,12,1,0,0);
 assert((calls==std::vector<uintptr_t>{533,6,504,533,6,504}));
 assert(dev.shaders.pending.empty()&&tintState().commands.at(command).second.gpuPipelines.count(fake<VkPipeline>(533)));
 auto& extended=dev.shaders.cached.begin()->second.variant;
 extended.set=2;extended.layout=fake<VkPipelineLayout>(534);extended.setLayout=fake<VkDescriptorSetLayout>(535);
 extended.extra={{24,VK_SHADER_STAGE_FRAGMENT_BIT,{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,0,SpvDim2D,0,0,0,0}}};
 ini.files[0].text+="[ResourceColor]\n";
 // Bind before the first replay, with the same snapshot reused by the second.
 const auto insert=ini.files[0].text.find("draw = 6, 0");
 ini.files[0].text.insert(insert,"ps-t24 = ref ResourceColor\n");
 dev.textureLogic.clear();
 tintAllocateDescriptorSets=+[](VkDevice,const VkDescriptorSetAllocateInfo* info,VkDescriptorSet* out){
  assert(*info->pSetLayouts==fake<VkDescriptorSetLayout>(535));*out=fake<VkDescriptorSet>(536);return VK_SUCCESS;
 };
 tintUpdateDescriptorSets=+[](VkDevice,uint32_t n,const VkWriteDescriptorSet* writes,uint32_t,const VkCopyDescriptorSet*){
  assert(n==1&&writes[0].dstBinding==24&&writes[0].pImageInfo->imageView==fake<VkImageView>(509));
 };
 tintCmdBindDescriptorSets=+[](VkCommandBuffer,VkPipelineBindPoint,VkPipelineLayout layout,uint32_t first,uint32_t n,
                               const VkDescriptorSet* sets,uint32_t offsets,const uint32_t*){
  assert(layout==fake<VkPipelineLayout>(534)&&first==2&&n==1&&!offsets);
  calls.push_back(gpuHandle(*sets));
 };
 calls.clear();resourceOnCmdDraw(command,12,1,0,0);
 assert((calls==std::vector<uintptr_t>{533,536,6,504,533,536,6,504}));
 assert(tintState().commands.at(command).second.gpuSets.count(fake<VkDescriptorSet>(536)));
 // A detached color attachment is sampled with its tracked layout, and its lease survives INI rollback or reload.
 const auto temporaryImage=fake<VkImage>(540);
 const auto temporaryView=fake<VkImageView>(541);
 VkImageCreateInfo temp{};
 temp.imageType=VK_IMAGE_TYPE_2D;temp.format=VK_FORMAT_R8G8B8A8_UNORM;temp.extent={16,16,1};
 temp.samples=VK_SAMPLE_COUNT_1_BIT;temp.mipLevels=temp.arrayLayers=1;
 temp.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
 dev.targets.image(temporaryImage,temp);
 const VkImageViewCreateInfo tv{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,nullptr,0,temporaryImage,VK_IMAGE_VIEW_TYPE_2D,
                               temp.format,{}, {VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}};
 dev.targets.view(temporaryView,tv);
 dev.filterableTemporaryAttachments.insert(temp.format);
 auto sampledAttachment=migoto::Ref::attached({gpuHandle(temporaryView),dev.targets.views.at(temporaryView).generation});
 sampledAttachment.attachmentLease=std::make_shared<char>(0);
 dev.temporaryImageLeases[temporaryView]=sampledAttachment.attachmentLease;
 auto& iniState=dev.textureLogic.at({textureKey(0),true}).engine();
 iniState.customResources["resourcecolor"]=sampledAttachment;
 tintAllocateDescriptorSets=+[](VkDevice,const VkDescriptorSetAllocateInfo*,VkDescriptorSet* out){
  *out=fake<VkDescriptorSet>(542);return VK_SUCCESS;
 };
 tintUpdateDescriptorSets=+[](VkDevice,uint32_t n,const VkWriteDescriptorSet* writes,uint32_t,const VkCopyDescriptorSet*){
  assert(n==1&&writes[0].dstBinding==24&&writes[0].pImageInfo->imageView==fake<VkImageView>(541));
  assert(writes[0].pImageInfo->imageLayout==VK_IMAGE_LAYOUT_GENERAL);
 };
 calls.clear();resourceOnCmdDraw(command,12,1,0,0);
 assert((calls==std::vector<uintptr_t>{533,542,6,504,533,542,6,504}));
 assert(commandState.attachmentPins.count(sampledAttachment.attachmentLease));
 migoto::IssuedDraw feedback;
 feedback.outputs.emplace(0,sampledAttachment);
 VkImageView rejectedView{};
 assert(sampleTemporaryAttachment(dev,commandState,feedback,sampledAttachment,extended.extra.front().resource,rejectedView)&&!rejectedView);
 // An already bound game set past the original layout prefix prevents any takeover.
 tintState().commands.at(command).second.graphicsSetsUsed=3;
 calls.clear();resourceOnCmdDraw(command,12,1,0,0);
 assert((calls==std::vector<uintptr_t>{12}));
 // Rebinding zero only releases higher game sets when the captured prefixes prove disturbance.
 tintCmdBindDescriptorSets=+[](VkCommandBuffer,VkPipelineBindPoint,VkPipelineLayout,uint32_t,uint32_t,const VkDescriptorSet*,uint32_t,const uint32_t*){};
 const auto wide=fake<VkPipelineLayout>(537);
 auto firstLayout=std::make_shared<customShader::SetLayout>();
 auto wideInfo=std::make_shared<customShader::PipelineLayout>();
 wideInfo->sets={firstLayout,firstLayout,firstLayout};
 auto narrowInfo=std::make_shared<customShader::PipelineLayout>();
 narrowInfo->sets={std::make_shared<customShader::SetLayout>()};
 dev.shaders.layouts[wide]=wideInfo;
 dev.shaders.layouts[layout]=narrowInfo;
 const VkDescriptorSet many[]={original,original,original};
 tintOnCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_GRAPHICS,wide,0,3,many,0,nullptr);
 tintOnCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,many,0,nullptr);
 auto& bound=tintState().commands.at(command).second;
 assert(bound.graphicsSetsUsed==3); // distinct handles, identical prefix
 tintOnCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_GRAPHICS,wide,0,3,many,0,nullptr);
 auto incompatible=std::make_shared<customShader::PipelineLayout>(*narrowInfo);
 incompatible->push={{VK_SHADER_STAGE_FRAGMENT_BIT,0,4}};
 dev.shaders.layouts[layout]=incompatible;
 tintOnCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,many,0,nullptr);
 assert(bound.graphicsSetsUsed==1);

 // INI render-state lists leave the original shaders active, so they can share one pipeline with a ShaderRegex patch.
 tintOnCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,1,1,&original,0,nullptr);
 ini.shaderRegex=true;
 ini.files={{"","[TextureOverrideShader]\nhash = "+rawHash(hash)+"\nmatch_vertex_count = 12\nhandling = skip\n"
   "w69 = 1\nrun = CustomShaderScoped\n[CustomShaderScoped]\ncull = none\nrun = CustomShaderInner\n"
   "[CustomShaderInner]\nblend = add one one\ndraw = from_caller\n"}};
 auto inner=std::make_shared<customShader::Shader>();
 inner->version=2;inner->state.blendTouched=true;
 ini.customShaders.emplace("customshaderinner",inner);
 indexTextureHashes();dev.textureLogic.clear();
 recipe->attachments.color={VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_SRGB,VK_FORMAT_R8G8B8A8_SRGB};
 const auto stateOnly=fake<VkPipeline>(545),combined=fake<VkPipeline>(546);
 const auto statePair=std::vector<uint64_t>{effect->version,inner->version};
 dev.shaders.cached.emplace(ShaderPipelines::Key{other,statePair,{}},
                            ShaderPipelines::Cached{recipe,{stateOnly,""},0,true});
 const auto draw=ms::vkcap::RenderDraw{false,12,1,0,0,0};
 dev.demandOnlyTextures.insert(0);
 const auto waiting=planTextureDraw(command,draw);
 dev.demandOnlyTextures.clear();
 assert(waiting&&waiting->skip&&waiting->before.size()==1);
 assert(dev.shaders.pending.size()==2);
 const auto& requested=dev.shaders.pending.back();
 assert(requested.shaders.size()==3&&requested.shaders[0]==effect&&requested.shaders[1]==inner&&
        requested.shaders.back()->regexEffect==customShader::regex::ScalarCutout);
 auto& combinedPlan=dev.shaders.cached.at(requested.key);
 combinedPlan.done=true;combinedPlan.variant.handle=combined;
 combinedPlan.variant.set=2;combinedPlan.variant.layout=fake<VkPipelineLayout>(547);
 combinedPlan.variant.setLayout=fake<VkDescriptorSetLayout>(548);
 combinedPlan.variant.regexChannels=customShader::regex::cutoutChannel;
 combinedPlan.variant.extra={{customShader::regex::paramsBinding,VK_SHADER_STAGE_FRAGMENT_BIT,
                              {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,32,0,0,0,0,0}}};
 const std::array<float,8> snapshot{0,1,1,1,0,0,0,0};
 ms::Bytes values(sizeof snapshot);std::memcpy(values.data(),snapshot.data(),values.size());
 dev.iniBuffers[shaderParameters(dev,values)]={fake<VkBuffer>(549),{},32,32};
 tintAllocateDescriptorSets=+[](VkDevice,const VkDescriptorSetAllocateInfo* info,VkDescriptorSet* out){
  assert(*info->pSetLayouts==fake<VkDescriptorSetLayout>(548));*out=fake<VkDescriptorSet>(550);return VK_SUCCESS;
 };
 tintUpdateDescriptorSets=+[](VkDevice,uint32_t n,const VkWriteDescriptorSet* writes,uint32_t,const VkCopyDescriptorSet*){
  assert(n==1&&writes[0].dstBinding==customShader::regex::paramsBinding&&writes[0].pBufferInfo->buffer==fake<VkBuffer>(549));
 };
 tintCmdBindDescriptorSets=+[](VkCommandBuffer,VkPipelineBindPoint,VkPipelineLayout pipelineLayout,uint32_t first,uint32_t n,
                               const VkDescriptorSet* sets,uint32_t offsets,const uint32_t*){
  assert(pipelineLayout==fake<VkPipelineLayout>(547)&&first==2&&n==1&&!offsets);calls.push_back(gpuHandle(*sets));
 };
 calls.clear();resourceOnCmdDraw(command,12,1,0,0);
 assert((calls==std::vector<uintptr_t>{546,550,12,504}));
 inner->version=3;inner->fragment=module;
 dev.shaders.cached.emplace(ShaderPipelines::Key{other,{effect->version,inner->version},{}},
                            ShaderPipelines::Cached{recipe,{stateOnly,""},0,true});
 calls.clear();resourceOnCmdDraw(command,12,1,0,0);
 // Keep the unpatched custom PS while its distinct combined variant is queued.
 assert((calls==std::vector<uintptr_t>{545,12,504})&&dev.shaders.pending.size()==4);
 const auto& nextPatch=dev.shaders.pending.back().shaders;
 assert(nextPatch.size()==3&&nextPatch[1]->fragment==module&&nextPatch.back()->regexEffect==customShader::regex::ScalarCutout);
 // Removing a color slot preserves the game's encoding at the other locations and needs a distinct pipeline.
 recipe->samples.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
 auto target=std::make_shared<customShader::RenderTarget>();
 target->layout.formats=recipe->attachments;target->layout.formats.color[1]=VK_FORMAT_UNDEFINED;
 target->pass=fake<VkRenderPass>(554);
 migoto::ShaderRegexInputs alpha;alpha.params=snapshot;
 auto patch=[&]{
  return planShaderRegex(device,dev,bound,alpha,"fixture",[](unsigned,const std::string&)->std::optional<unsigned>{return {};},
                         false,{},target);
 };
 const auto queued=dev.shaders.pending.size();
 target->layout.formats.color[0]=VK_FORMAT_R8G8B8A8_SRGB;
 assert(!patch().pipeline&&dev.shaders.pending.size()==queued);
 target->layout.formats.color[0]=recipe->attachments.color[0];
 target->layout.samples=VK_SAMPLE_COUNT_4_BIT;
 assert(!patch().pipeline&&dev.shaders.pending.size()==queued);
 target->layout.samples=VK_SAMPLE_COUNT_1_BIT;
 assert(!patch().pipeline&&dev.shaders.pending.size()>queued);
 const auto& request=dev.shaders.pending.back();
 assert(request.target==target&&request.shaders.back()->regexEffect==customShader::regex::ScalarCutout);
 auto& partial=dev.shaders.cached.at(request.key);
 partial.done=true;partial.variant=combinedPlan.variant;partial.variant.handle=fake<VkPipeline>(555);
 const auto planned=patch();
 assert(planned.pipeline==partial.variant.handle&&planned.descriptor.replacement&&bound.gpuPipelines.count(planned.pipeline));
 // Material transparency needs a detached reverse-depth target and a new linear coverage attachment.
 const auto beforeLayer=dev.shaders.pending.size();
 alpha.params[3]=0;alpha.params[4]=-20;
 assert(!patch().pipeline&&dev.shaders.pending.size()==beforeLayer);
 recipe->attachments.depth=VK_FORMAT_D16_UNORM;
 target->layout.formats.depth=recipe->attachments.depth;
 target->layout.formats.color[1]=recipe->attachments.color[1];
 target->layout.formats.color.push_back(VK_FORMAT_R8G8B8A8_SRGB);
 assert(!patch().pipeline&&dev.shaders.pending.size()==beforeLayer);
 target->layout.detached=true;
 assert(!patch().pipeline&&dev.shaders.pending.size()==beforeLayer);
 target->layout.formats.color.back()=VK_FORMAT_R8G8B8A8_UNORM;
 assert(!patch().pipeline&&dev.shaders.pending.size()==beforeLayer+1);
 assert(dev.shaders.pending.back().shaders.back()->regexEffect==customShader::regex::FrontScalarLayer);
 std::cout<<"Vulkan CustomShader: PASS (background variant, ShaderRegex with nested state, all-pass fallback and restoration)\n";
 std::cout<<"Vulkan ordinary textures: PASS (both draw calls, atlas context, INI choices and persistence, original descriptor restoration, no model)\n";
}
static void registryReloadTrial(){
 auto temp=(std::filesystem::temp_directory_path()/"gibox-reload-XXXXXX").string();
 const auto* root=mkdtemp(temp.data());
 assert(root);
 const std::string shared(root);
 auto& tracker=T();tracker.hotReload=true;tracker.enabled=true;tracker.probeOnly=true;
 std::vector<uint8_t> data(61224);const uint32_t tail=0x86c821d5;std::memcpy(data.data()+data.size()-4,&tail,4);
 tracker.created(7001,data.size(),0x40);tracker.bound(7001,7002,0);tracker.mapped(7002,0,data.size(),data.data());
 tracker.indexBound(7001,0,7003,0);tracker.unmapped(7002);
 std::vector<uint32_t> probes;
 for(uint32_t i=0;i<90;i++){probes.push_back(1000+i);}
 ms::vkhook::configureVulkanProbes(probes);
 std::vector<std::string> selected;
 auto write=[&](const std::string& name,const std::string& generation){
  const auto dir=shared+"/models/"+name;
  std::filesystem::create_directories(dir+"/textures");
  ms::write(dir+"/textures/0.rgba",std::string(4,'c'));
  const std::string doc=R"json({"format":"gibox-texture-mod","version":1,"name":")json"+name+
    R"json(","generation":")json"+generation+R"json(","character":{"id":1},"variants":{},"textures":[
    {"resource":"color","file":"textures/0.rgba","width":1,"height":1}],
    "diag":{"format":"gibox-texture-diag","version":1,"rules":[{"section":"Color","kind":"segment",
    "hash":"5b4cdc9c","first":0,"textures":[{"slot":"ps-t0","resource":"color","role":"diffuse"}]}]}})json";
  ms::write(dir+"/texture.json",doc);
 };
 for(unsigned i=0;i<70;i++){
  selected.push_back("Texture"+std::to_string(i));write(selected.back(),"first");
 }
 ms::vkhook::stageVulkanRegistry(shared,selected,{});
 assert(!tracker.ownsRenderMod("Texture69"));
 assert(!ms::vkhook::publishVulkanRegistry(true,selected,{},"cover").empty());
 assert(tracker.ownsRenderMod("Texture69")&&std::atomic_load(&tracker.activeRenderMods)->count(69));
 assert(tracker.drawStats().size()==91&&tracker.takeIndexUploads().second.count(69));
 std::vector<ms::vkcap::IndexIdentity> identities;
 tracker.drawIndexed(7003,26226,1,0,0,0,nullptr,&identities);
 assert(std::any_of(identities.begin(),identities.end(),[](const auto& id){return id.hash==ms::vkcap::paimonBodyHash;}));
 ms::vkcap::Tracker meshTracker;meshTracker.hotReload=true;meshTracker.allSkins=true;
 meshTracker.created(7101,data.size(),0x40);meshTracker.bound(7101,7102,0);meshTracker.mapped(7102,0,data.size(),data.data());
 meshTracker.indexBound(7101,0,7103,0);meshTracker.unmapped(7102);
 ms::vkcap::Registration modelRules;
 for(unsigned i=0;i<72;i++){modelRules.skinMods.push_back("Part"+std::to_string(i));}
 modelRules.iniSkinRules[ms::vkcap::paimonBodyHash]={{71,0,0,26226}};
 meshTracker.publishRegistration(std::move(modelRules),{ms::vkcap::paimonBodyHash});
 meshTracker.setSkinReplacement(true,true,{"Part71"});
 ms::vkcap::SkinHit hit;
 meshTracker.drawIndexed(7103,26226,1,0,0,0,&hit);
 assert(hit&&hit.profile==71&&meshTracker.profileDraws.size()==72);
 // Two components of one bundle have the same IB and draw range.
 meshTracker.skinMods[70]="Part71";
 meshTracker.iniSkinRules[ms::vkcap::paimonBodyHash].push_back({70,0,0,26226});
 meshTracker.setSkinReplacement(true,true,{"Part71"});
 for(unsigned selected:{70u,71u,72u}){
  auto frame=std::make_shared<ms::vkcap::SkinFrameSelection>();
  frame->version=meshTracker.skinVersion;frame->excluded.resize(72);
  frame->excluded[70]=selected!=70;frame->excluded[71]=selected!=71;
  meshTracker.skinFrames=frame;
  meshTracker.indexBound(7101,0,7104+selected,0);
  hit={};meshTracker.drawIndexed(7104+selected,26226,1,0,0,0,&hit);
  assert(selected==72?!hit:hit&&hit.profile==selected);
 }
 const auto version=tracker.registryVersion;
 const auto unchanged=sharedImages.front().file;
 write(selected.back(),"second-version");
 ms::vkhook::stageVulkanRegistry(shared,selected,{});
 const auto pending=std::atomic_load(&stagedCatalog);
 assert(pending&&pending->replaceTextures.count(69));
 tracker.textureUpload=1;
 assert(ms::vkhook::publishVulkanRegistry(true,selected,{},"original").empty());
 pending->gpuPrepared=true;
 assert(!ms::vkhook::publishVulkanRegistry(true,selected,{},"original").empty());
 tracker.textureUpload=0;
 assert(tracker.registryVersion==version+1&&sharedImages.front().file==unchanged&&sharedImages.back().file->generation=="second-version");
 std::filesystem::remove_all(shared+"/models/"+selected.back());
 ms::vkhook::stageVulkanRegistry(shared,selected,{});
 assert(!ms::vkhook::publishVulkanRegistry(true,selected,{},"original").empty());
 assert(!tracker.ownsRenderMod("Texture69")&&tracker.ownsRenderMod("Texture68"));
 ms::vkhook::stageVulkanRegistry(shared,{},{});
 ms::vkhook::publishVulkanRegistry(false,{},{}, "original");
 assert(std::atomic_load(&tracker.activeRenderMods)->empty()&&sharedImages.empty());
 std::filesystem::remove_all(shared);
 std::cout<<"Vulkan live registry: PASS (preexisting uploads, more than 64 rules and mods, GPU preparation, reconvert and delete)\n";
}
static void partialTextureTrial(){
 using namespace ms;
 auto temp=(std::filesystem::temp_directory_path()/"gibox-textures-XXXXXX").string();
 const auto* root=mkdtemp(temp.data());assert(root);
 const std::string shared(root),name="Mixed",dir=shared+"/models/"+name,ui=shared+"/models/Profile",loading=shared+"/models/Loading";
 std::filesystem::create_directories(dir+"/textures");std::filesystem::create_directories(ui+"/images");
 std::filesystem::create_directories(loading+"/images");
 std::filesystem::create_directories(dir+"/gpu");std::filesystem::create_directories(ui+"/gpu");
 write(dir+"/textures/0.rgba",std::string(16,'c'));write(dir+"/textures/1.rgba",std::string(16,'d'));
 write(dir+"/textures/0.mips",std::string(4,'m'));write(dir+"/textures/0.blocks",std::string(16,'b'));
 write(dir+"/gpu/t-0-10.bin",std::string(32,'s'));write(ui+"/gpu/ui-avatar-9.bin",std::string(32,'s'));
 write(ui+"/images/avatar.rgba",std::string(16,'a'));
 write(loading+"/images/0.rgba",std::string(16,'l'));
 write(shared+"/pc-hashes.json",R"json({"format":"gibox-pc-hashes","version":1,"characters":[
  {"name":"Example","avatar":10000107,"components":[
   {"name":"Body","ib":"5b4cdc9c","indexes":[0,26226],"counts":[26226,4386],"textures":[[["Diffuse","12345678"]],[["LightMap","12345678"]]]},
   {"name":"Face","counts":[6],"textures":[[["Diffuse","12345678"]]]}
  ]}]})json");
 write(dir+"/texture.json",R"json({"format":"gibox-texture-mod","version":1,"name":"Mixed","generation":"g1","character":{"id":10000107},
  "variants":{},"textures":[{"resource":"color","file":"textures/0.rgba","width":2,"height":2,"mips":2,"mipFile":"textures/0.mips",
  "colorSpace":2,"blocks":{"file":"textures/0.blocks","width":2,"height":2,"mips":2,"colorSpace":2,"format":1},
  "gpu":[{"file":"gpu/t-0-10.bin","width":2,"height":2,"mips":2,"colorSpace":2,"format":10}]},
  {"resource":"unused","file":"textures/1.rgba","width":2,"height":2}],"diag":{"format":"gibox-texture-diag","version":1,"rules":[
   {"section":"A broken binding","kind":"segment","hash":"5b4cdc9c","first":0,"textures":[
    {"slot":"ps-t0","resource":"unused","role":"diffuse"},{"slot":"ps-t2","resource":"missing","role":"normal"}]},
   {"section":"Color by PC texture","kind":"hash-unknown","hash":"12345678","textures":[{"slot":"this","resource":"color","role":"diffuse"}]},
   {"section":"Unknown PC texture","kind":"hash-unknown","hash":"cafebeef","textures":[{"slot":"this","resource":"color","role":"diffuse"}]}
  ]}})json");
 write(ui+"/profile.json",R"json({"format":"gibox-profile-images","version":1,"generation":"g2",
  "avatar":{"file":"images/avatar.rgba","width":2,"height":2,"gpu":[{"file":"gpu/ui-avatar-9.bin","width":2,"height":2,"mips":2,"colorSpace":2,"format":9}],
  "vulkan":{"matchVulkan":"tex1.3:12345678,ps:23456789","vertexCount":6}},
  "namecard":{"file":"images/namecard.rgba","width":2,"height":2}})json");
 write(loading+"/loading.json",R"json({"format":"gibox-loading-images","version":1,"generation":"g3","images":[
  {"file":"images/0.rgba","width":2,"height":2}],"vulkan":{"matchVulkan":"tex1.3:12345678,ps:23456789","vertexCount":6,"aspect":2}})json");
 const std::vector<std::string> selected{name,"Profile","Loading"};
 vkhook::stageVulkanRegistry(shared,selected,{});
 const auto notes=vkhook::publishVulkanRegistry(true,selected,{},"original");
 auto contains=[&](const auto& token){return std::any_of(notes.begin(),notes.end(),[&](const auto& row){return row.find(token)!=row.npos;});};
 assert(T().ownsRenderMod(name)&&T().ownsRenderMod("Profile")&&T().ownsRenderMod("Loading"));
 assert(T().textureLodSegments.empty()); // rejected segment and unrelated hashes on the same IB
 assert(contains("A broken binding：转换包缺少贴图 missing")&&contains("Face diffuse：PC 贴图对应的部件缺少原始 IB")&&
        contains("Unknown PC texture")&&contains("namecard"));
 assert(texturePrograms.size()==3&&texturePrograms[0].rules.size()==2&&texturePrograms[1].rules.size()==1&&sharedImages.size()==6);
 assert(texturePrograms[1].rules[0].ui==vkcap::AvatarTexture&&texturePrograms[2].rules[0].ui==vkcap::LoadingTexture);
 const auto& body=texturePrograms[0];
 assert(body.rules[0].ib==ms::vkcap::paimonBodyHash&&body.rules[0].first==0&&body.rules[0].count==26226&&body.rules[0].total==30612);
 assert(body.rules[1].first==26226&&body.rules[1].count==4386&&body.rules[1].total==30612);
 assert(!sharedImages[0].linear&&sharedImages[1].linear&&sharedImages[2].circle&&body.ini.find("ps-t21")!=body.ini.npos);
 const auto fallback=readSkinImages({sharedImages[0]})[0].first;
 const auto compressed=readSkinImages({sharedImages[0]},{VK_FORMAT_BC1_RGBA_SRGB_BLOCK,VK_FORMAT_ASTC_6x6_SRGB_BLOCK})[0].first;
 const auto astc=readSkinImages({sharedImages[0],sharedImages[2]},{VK_FORMAT_ASTC_6x6_SRGB_BLOCK,VK_FORMAT_ASTC_4x4_SRGB_BLOCK});
 assert(fallback&&fallback->storage==TextureStorage::Rgba8&&fallback->pixels.size()==20&&fallback->pixels.back()=='m'&&fallback->mips==2);
 assert(compressed&&compressed->storage==TextureStorage::BC1&&compressed->pixels==Bytes(16,uint8_t('b'))&&compressed->mips==2);
 assert(astc[0].first->storage==TextureStorage::Astc6x6&&astc[1].first->storage==TextureStorage::Astc4x4);
 assert(astc[0].first->pixels.size()==32&&astc[1].first->mips==2);
 // Mip offsets must follow the actual ASTC footprint, including non-aligned dimensions.
 for(auto storage:{TextureStorage::Astc4x4,TextureStorage::Astc5x5,TextureStorage::Astc6x6,
                   TextureStorage::Astc8x8,TextureStorage::Astc10x10,TextureStorage::Astc12x12}){
  for(bool linear:{false,true}){
   const auto format=uploadFormat(storage,linear);
   const Bytes data(textureBytes(113,69,7,storage));
   const SampledUpload input{data,113,69,7,format,VK_IMAGE_TYPE_2D,4,16};
   uint64_t offset=0;
   for(unsigned level=0;level<7;level++){
    offset+=input.levelBytes(113>>level,69>>level);
    assert(offset==textureBytes(113,69,level+1,storage));
   }
   assert(offset==data.size());
  }
 }
 write(dir+"/gpu/t-0-10.bin","truncated");
 const auto invalid=readSkinImages({sharedImages[0]},{VK_FORMAT_ASTC_6x6_SRGB_BLOCK})[0].first;
 assert(invalid&&invalid->storage==TextureStorage::Rgba8&&invalid->pixels==fallback->pixels);
 vkhook::stageVulkanRegistry(shared,{},{});
 vkhook::publishVulkanRegistry(false,{},{}, "original");
 write(dir+"/texture.json",R"json({"format":"gibox-texture-mod","version":2,"name":"Mixed","generation":"g4","character":{"id":1},
  "gpuIni":"source.ini","gpuIncludes":[{"file":"source-1.ini","path":"helper.ini"}],"variants":{},
  "textures":[{"resource":"resource\\paintlib\\color","file":"textures/0.rgba","width":2,"height":2}],
  "diag":{"format":"gibox-texture-diag","version":1,"rules":[{"section":"TextureOverrideExact","kind":"hash-unknown","hash":"98765432",
  "textures":[{"slot":"this","resource":"resourcealias","role":"unknown"}]}]}})json");
 write(dir+"/source.ini","[TextureOverrideExact]\nhash = 98765432\nmatch_vulkan = texture:12345678\nrun = CommandList\\PaintLib\\Apply\n");
 write(dir+"/source-1.ini","namespace = PaintLib\n[CommandListApply]\nResourceCopy = copy ResourceColor\n"
                           "this = ref ResourceCopy\n[ResourceColor]\nfilename = Pigment.dds\n[ResourceCopy]\n");
 vkhook::stageVulkanRegistry(shared,{name},{});
 assert(!vkhook::publishVulkanRegistry(true,{name},{}, "original").empty());
 assert(texturePrograms.size()==1&&texturePrograms[0].rules.empty()&&texturePrograms[0].original&&
        texturePrograms[0].original->overrides.size()==1&&texturePrograms[0].original->overrides[0].textureHash==0x12345678u&&T().ownsRenderMod(name));
 const auto& original=*texturePrograms[0].original;
 assert(original.copies.size()==1&&sharedImages.size()==2&&imageKey(sharedImages[0])!=imageKey(sharedImages[1])&&
        sharedImages[0].raw==sharedImages[1].raw);
 migoto::Engine engine;engine.load(original.files,true);engine.preparedCopies=original.copies;engine.start();
 migoto::DrawInfo observed;observed.live=true;observed.checks={"ps-t0"};
 observed.bindings["ps-t0"]=migoto::Ref::game(0x12345678);
 observed.vulkanSlotMatches["ps-t0"]={{0x98765432,"TextureOverrideExact"}};
 const auto draw=engine.draw(observed);
 assert(!draw.unsupported&&draw.bindings.at("ps-t0").resource==original.copies.begin()->second);
 write(dir+"/texture.json",R"json({"format":"gibox-texture-mod","version":2,"name":"Mixed","generation":"g5","character":{"id":1},
  "gpuIni":"source.ini","variants":{},"textures":[{"resource":"resourcecolor","file":"textures/0.rgba","width":2,"height":2}],
  "diag":{"format":"gibox-texture-diag","version":1,"rules":[{"section":"TextureOverrideFace","kind":"hash-unknown","hash":"98765432",
  "textures":[{"slot":"this","resource":"resourcecolor","role":"diffuse"}]}]}})json");
 write(dir+"/source.ini","[TextureOverrideFace]\nhash = 98765432\nthis = ResourceColor\n[ResourceColor]\nfilename = Face.dds\n");
 vkhook::stageVulkanRegistry(shared,{name},{});
 auto directNotes=vkhook::publishVulkanRegistry(true,{name},{}, "original");
 assert(texturePrograms[0].rules.empty()&&texturePrograms[0].original&&texturePrograms[0].original->hashes.count(0x98765432u)&&
        texturePrograms[0].original->staticTextures.at(0x98765432u)==0&&
        std::none_of(directNotes.begin(),directNotes.end(),[](const auto& note){return note.find("IB")!=note.npos;}));
 // A model and a texture companion share the same source INI. Recreating
 // material overrides as stand-alone routes would block deferred skin draws.
 write(dir+"/source.ini",R"ini([TextureOverrideMesh]
hash = aabbccdd
handling = skip
drawindexed = auto
[TextureOverrideFirst]
hash = aabbccdd
match_first_index = 0
ps-t0 = ResourceColor
[TextureOverrideNext]
hash = aabbccdd
match_first_index = 12
ps-t0 = ResourceColor
[TextureOverrideIndependent]
hash = 98765432
this = ResourceColor
[ResourceColor]
filename = Color.dds
)ini");
 write(dir+"/texture.json",R"json({"format":"gibox-texture-mod","version":3,"name":"Mixed","generation":"g5b","character":{"id":1},
  "gpuIni":"source.ini","variants":{},"textures":[{"resource":"resourcecolor","file":"textures/0.rgba","width":2,"height":2}],
  "diag":{"format":"gibox-texture-diag","version":1,"packedHashes":["AABBCCDD"],"rules":[
   {"section":"TextureOverrideFirst","kind":"segment","hash":"aabbccdd","first":0,"textures":[{"slot":"ps-t0","resource":"resourcecolor","role":"diffuse"}]},
   {"section":"TextureOverrideNext","kind":"segment","hash":"aabbccdd","first":12,"textures":[{"slot":"ps-t0","resource":"resourcecolor","role":"diffuse"}]},
   {"section":"TextureOverrideIndependent","kind":"hash-unknown","hash":"98765432","textures":[{"slot":"this","resource":"resourcecolor","role":"diffuse"}]},
   {"section":"OtherIB","kind":"whole-ib","hash":"10203040","textures":[{"slot":"ps-t0","resource":"resourcecolor","role":"diffuse"}]}
  ]}})json");
 vkhook::stageVulkanRegistry(shared,{name},{});
 vkhook::publishVulkanRegistry(true,{name},{}, "original");
 assert(texturePrograms.size()==1&&texturePrograms[0].original);
 const auto& companion=texturePrograms[0];
 assert(companion.original->hashes.count(0x98765432u)&&!companion.original->hashes.count(0xaabbccddu));
 assert(companion.rules.size()==1&&companion.rules[0].ib==0x10203040u);
 assert(!textureIBPrograms.count(0xaabbccddu)&&textureIBPrograms.count(0x10203040u));
 assert(T().textureLodSegments.empty()); // packed model owns both segments
 write(dir+"/texture.json",R"json({"format":"gibox-texture-mod","version":3,"name":"Mixed","generation":"paint","character":{"id":0},
  "gpuIni":"source.ini","variants":{},"textures":[{"resource":"resourcecolor","file":"textures/0.rgba","width":2,"height":2}],
  "diag":{"format":"gibox-texture-diag","version":1,"rules":[
   {"section":"TextureOverrideFirst","kind":"segment","hash":"AABBCCDD","first":0,"textures":[{"slot":"ps-t0","resource":"resourcecolor","role":"diffuse"}]},
   {"section":"TextureOverrideNext","kind":"segment","hash":"aabbccdd","first":12,"indexCount":18,"textures":[{"slot":"ps-t0","resource":"resourcecolor","role":"diffuse"}]},
   {"section":"TextureOverrideIndependent","kind":"hash-unknown","hash":"98765432","textures":[{"slot":"this","resource":"resourcecolor","role":"diffuse"}]}
  ]}})json");
 vkhook::stageVulkanRegistry(shared,{name},{});
 vkhook::publishVulkanRegistry(true,{name},{}, "original");
 const auto& segments=T().textureLodSegments.at(name);
 assert(segments.size()==2&&segments[0].ib=="aabbccdd"&&!segments[0].first&&!segments[0].count);
 assert(segments[1].first==12&&segments[1].count==18);
 const std::string geometry=R"json({"format":"gibox-texture-mod","version":3,"name":"Mixed","generation":"g6","character":{"id":1},
  "gpuIni":"source.ini","variants":{},"textures":[],
  "gpuBuffers":[{"resource":"resourcegeometry","file":"buffers/0.bin","bytes":6}],
  "diag":{"format":"gibox-texture-diag","version":1,"rules":[]}})json";
 std::filesystem::create_directories(dir+"/buffers");
 write(dir+"/buffers/0.bin",std::string("\x02\x00\x01\x00\x07\x00",6));
 write(dir+"/source.ini","[TextureOverrideGeometry]\nhash = 98765432\nib = ResourceGeometry\n"
                         "[ResourceGeometry]\nfilename = Scene.ib\nformat = DXGI_FORMAT_R16_UINT\n");
 write(dir+"/texture.json",geometry);
 vkhook::stageVulkanRegistry(shared,{name},{});
 assert(!vkhook::publishVulkanRegistry(true,{name},{}, "original").empty());
 assert(texturePrograms.size()==1&&T().ownsRenderMod(name)&&sharedImages.empty());
 const auto& asset=*texturePrograms[0].original->buffers.at("resourcegeometry");
 assert(asset.range(1,2)==std::make_optional(IniGeometry::Range{1,7})&&!asset.range(1,3));
 // A malformed header must not reject unrelated active sections.
 write(dir+"/source.ini","[Trunc = run\nureOverrideIgnored]\nhash = 01234567\n"
                         "[TextureOverrideGeometry]\nhash = 98765432\nvb0 = ResourceA\n"
                         "[ResourceA]\ntype=RWStructuredBuffer\nstride=40\nfilename=seed.buf\n"
                         "[ResourceB]\ntype=RWBuffer\nstride=40\nfilename=alias.buf\n"
                         "[ResourceWords]\ntype=RWByteAddressBuffer\nfilename=words.buf\n"
                         "[ResourceBits]\ntype=RWBuffer\nformat=R32_UINT\ndata=R32_UINT 0x11223344 7\n");
 write(dir+"/buffers/0.bin",std::string(70800,'s'));
 write(dir+"/texture.json",R"json({"format":"gibox-texture-mod","version":3,"name":"Mixed","generation":"g7","character":{"id":1},
  "gpuIni":"source.ini","variants":{},"textures":[],
  "gpuBuffers":[{"resource":"resourcea","file":"buffers/0.bin","bytes":70800},
    {"resource":"resourceb","file":"buffers/0.bin","storageIndex":0,"bytes":70800},
    {"resource":"resourcewords","file":"buffers/0.bin","storageIndex":0,"bytes":70800}],
  "diag":{"format":"gibox-texture-diag","version":1,"rules":[]}})json");
 vkhook::stageVulkanRegistry(shared,{name},{});
 vkhook::publishVulkanRegistry(true,{name},{}, "original");
 assert(texturePrograms.size()==1&&texturePrograms[0].original);
 const auto& loaded=texturePrograms[0].original->buffers;
 assert(loaded.at("resourcea")==loaded.at("resourceb")&&loaded.at("resourcea")->stride==40);
 assert(loaded.at("resourcewords")!=loaded.at("resourcea")&&loaded.at("resourcewords")->stride==4);
 assert(loaded.at("resourcebits")->texels&&loaded.at("resourcebits")->bytes.size()==8&&
        loaded.at("resourcebits")->typedFormat==VK_FORMAT_R32_UINT&&loaded.at("resourcebits")->bytes[0]==0x44);
 IniGeometry large;large.indexWidth=2;large.bytes.resize(512*2,0);
 large.bytes[128*2]=3;large.bytes[257*2]=9;large.bytes[384*2]=20;
 large.buildIndexRanges();
 assert(large.range(128,256)==std::make_optional(IniGeometry::Range{0,9})&&
        large.range(257,128)==std::make_optional(IniGeometry::Range{0,20}));
 vkhook::stageVulkanRegistry(shared,{},{});
 vkhook::publishVulkanRegistry(false,{},{}, "original");
 std::filesystem::remove_all(shared);
 std::cout<<"Vulkan mixed texture packs: PASS (verified IB spans without an Android texture hash, independent rules, isolated UI roles and ownership)\n";
}
static void descriptorPressureTrial(){
 const auto device=fake<VkDevice>(8060);
 TintDevice dev{};
 dev.pool=fake<VkDescriptorPool>(8061);
 static uintptr_t next;
 next=9000;
 const auto allocate=tintAllocateDescriptorSets.exchange(+[](VkDevice,const VkDescriptorSetAllocateInfo*,VkDescriptorSet* out){
  *out=fake<VkDescriptorSet>(++next);return VK_SUCCESS;
 });
 const auto update=tintUpdateDescriptorSets.exchange(+[](VkDevice,uint32_t n,const VkWriteDescriptorSet* writes,uint32_t,const VkCopyDescriptorSet*){
  assert(n==1&&writes[0].pBufferInfo->range==64);
 });
 const auto release=tintFreeDescriptorSets.exchange(+[](VkDevice,VkDescriptorPool,uint32_t,const VkDescriptorSet*){return VK_SUCCESS;});
 ShaderPipelines::Cached pipeline{};
 pipeline.variant.setLayout=fake<VkDescriptorSetLayout>(8062);
 pipeline.variant.extra.push_back({0,VK_SHADER_STAGE_COMPUTE_BIT,{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,64,0,0,0,0,0}});
 ShaderPipelines::Cached::Values values{};
 std::get<2>(values[0])=fake<VkBuffer>(8063);
 std::get<3>(values[0])=64;
 // Each pass reads a different slice of the game's world buffer. Retain three
 // frames of commands and a stable descriptor across cache and pool turnover.
 std::array<std::set<VkDescriptorSet>,3> frames;
 VkDescriptorSet stable{};
 unsigned misses=0,replaced=0;
 for(unsigned frame=0;frame<600;frame++){
  ++dev.upload.clock;
  CommandPins pins;
  for(const auto& sets:frames)pins.sets.insert(sets.begin(),sets.end());
  if(dev.upload.clock%60==0||descriptorMaintenance(dev.allocated,dev.upload.clock))collectGpuResources(device,dev,pins);
  for(auto set:pins.sets)assert(dev.clones.count(set));
  TintCmd command{};
  auto bind=[&](unsigned slice){
   std::get<6>(values[0])=slice*256;
   const auto set=extraShaderSet(device,dev,pipeline,values,command);
   if(!set)++misses;
   return set;
  };
  const auto current=bind(0);
  if(!frame)stable=current;
  if(current!=stable)++replaced;
  for(unsigned pass=1;pass<=3;pass++)bind(frame*3+pass);
  frames[frame%frames.size()]=command.gpuSets;
  assert(dev.allocated==dev.clones.size()&&dev.allocated<=tintSetLimit&&pipeline.descriptors.size()<=tintSetLimit);
 }
 // Exhaustion with every set pinned must still fail safely, then recover.
 TintCmd held{};
 for(unsigned i=0;dev.allocated<tintSetLimit;i++){
  std::get<6>(values[0])=(2000+i)*256;
  assert(extraShaderSet(device,dev,pipeline,values,held));
 }
 CommandPins all;
 for(const auto& row:dev.clones)all.sets.insert(row.first);
 collectDescriptorClones(device,dev,all);
 assert(dev.allocated==tintSetLimit);
 std::get<6>(values[0])=3000*256;
 assert(!extraShaderSet(device,dev,pipeline,values,held));
 std::get<6>(values[0])=0;
 assert(extraShaderSet(device,dev,pipeline,values,held)==stable);
 collectDescriptorClones(device,dev,CommandPins{held.gpuSets,{},{}});
 assert(dev.allocated==tintSetTarget&&dev.clones.count(stable));
 for(auto set:held.gpuSets)assert(dev.clones.count(set));
 std::get<6>(values[0])=3000*256;
 assert(extraShaderSet(device,dev,pipeline,values,held));
 tintAllocateDescriptorSets=allocate;tintUpdateDescriptorSets=update;tintFreeDescriptorSets=release;
 std::cout<<"Vulkan descriptor pressure: 600 frames, misses="<<misses<<" stable changes="<<replaced<<std::endl;
 assert(!misses&&!replaced);
}
static void gpuLifetimeTrial(){
 const auto device=fake<VkDevice>(8001);
 const auto parent=fake<VkCommandBuffer>(8002),child=fake<VkCommandBuffer>(8003);
 auto& state=tintState();
 auto& dev=state.devices[device];auto& upload=dev.upload;
 const auto held=fake<VkImageView>(8004),idle=fake<VkImageView>(8005);
 const auto descriptor=fake<VkDescriptorSet>(8006);
 const ImageKey heldKey{"file","v1","texture.json","1",0,4,1,1,false,false,0,0,""};
 const ImageKey idleKey{"file","v2","texture.json","1",0,4,1,1,false,false,0,0,""};
 upload.images={{fake<VkImage>(8007),{},held,64},{fake<VkImage>(8008),{},idle,64}};
 upload.imageKeys={heldKey,idleKey};upload.imageBytes=128;
 upload.resident.emplace(heldKey,ResidentImage{upload.images[0],20});
 upload.resident.emplace(idleKey,ResidentImage{upload.images[1],10});
 dev.pool=fake<VkDescriptorPool>(8009);dev.allocated=1;dev.clones[descriptor]={{held},1,20};
 state.commands[parent]={device,TintCmd{}};state.commands[child]={device,TintCmd{}};
 state.commands[child].second.gpuSets.insert(descriptor);state.commands[child].second.skinCatalogs.insert(8);
 state.commands[child].second.gpuBuffers.insert(fake<VkBuffer>(8011));
 trackExecutedResources(parent,1,&child);
 tintBegin(child);
 const auto& pinsOfParent=state.commands[parent].second;
 assert(pinsOfParent.gpuSets.count(descriptor)&&pinsOfParent.skinCatalogs.count(8));
 static std::vector<VkImageView> destroyedViews;
 static unsigned freed=0,destroyedBuffers=0;
 tintDestroyImageView=+[](VkDevice,VkImageView view,const VkAllocationCallbacks*){destroyedViews.push_back(view);};
 tintDestroyImage=+[](VkDevice,VkImage,const VkAllocationCallbacks*){};
 tintFreeDescriptorSets=+[](VkDevice,VkDescriptorPool,uint32_t n,const VkDescriptorSet*){freed+=n;return VK_SUCCESS;};
 upDestroyBuffer=+[](VkDevice,VkBuffer,const VkAllocationCallbacks*){++destroyedBuffers;};
 dev.skin.retired.push_back({fake<VkBuffer>(8011),{},32,32});
 const CommandPins referenced{pinsOfParent.gpuSets,pinsOfParent.gpuBuffers,pinsOfParent.skinCatalogs};
 upload.protectedWarm.insert(0);upload.clock=400;
 upload.fence=fake<VkFence>(8012);
 evictImages(device,dev,referenced,64,128);assert(destroyedViews.empty());
 upload.fence={};
 evictImages(device,dev,referenced,64,128);
 collectGpuResources(device,dev,referenced);
 assert((destroyedViews==std::vector<VkImageView>{idle})&&!destroyedBuffers&&upload.imageBytes==64&&!upload.images[1].view);
 tintBegin(parent);
 collectGpuResources(device,dev,{});
 evictImages(device,dev,{},0,128,true);assert(upload.images[0].view==held);
 evictImages(device,dev,{},64,64);
 assert((destroyedViews==std::vector<VkImageView>{idle,held})&&freed==1&&destroyedBuffers==1&&upload.imageBytes==0);
 // A cold prefetch must not evict the active scene.
 upload.images={{fake<VkImage>(8007),{},held,64},{fake<VkImage>(8008),{},idle,64}};
 upload.resident.emplace(heldKey,ResidentImage{upload.images[0],20});
 upload.resident.emplace(idleKey,ResidentImage{upload.images[1],10});
 upload.residentViews[held]=&upload.resident.at(heldKey);
 upload.residentViews[idle]=&upload.resident.at(idleKey);
 upload.imageBytes=128;upload.protectedWarm={1};
 assert(skinImage(upload,0)==held);
 assert(roomForLiveImages(dev,{},128)==64);
 upload.clock+=30;
 assert(roomForLiveImages(dev,{},128)==128);
 upload.clock++;
 upload.readingWarm=true;upload.readingIds={2};
 assert(discardColdBatch(upload,64,128)&&upload.readingIds.empty());
 assert(!discardColdBatch(upload,64,128));
 evictImages(device,dev,{},64,128);
 assert(upload.images[0].view==held&&!upload.images[1].view);
 evictImages(device,dev,{},64,64);
 assert(upload.imageBytes==0);
 const auto textBuffer=fake<VkBuffer>(8018);
 {
  auto asset=std::make_shared<IniGeometry>();
  dev.textLayouts.push_back({{},asset,1});
  dev.iniBuffers.emplace(asset,SkinBuffer{textBuffer,{},48,48});
 }
 dev.renderFrame=301;
 CommandPins textInFlight;
 textInFlight.buffers.insert(textBuffer);
 collectGpuResources(device,dev,textInFlight);
 assert(dev.textLayouts.empty()&&dev.iniBuffers.size()==1&&destroyedBuffers==1);
 collectGpuResources(device,dev,{});
 assert(dev.iniBuffers.empty()&&destroyedBuffers==2);
 auto& counts=dev.skin.vertexCounts;
 for(unsigned i=1;i<=maxSkinCountVariants;++i){
  counts.emplace(SkinAllocations::CountKey{i,0,0},SkinAllocations::CountBinding{{fake<VkBuffer>(8100+i),{},4,256},fake<VkDescriptorSet>(8200+i),i});
 }
 assert(skinCountFor(device,dev,2)==fake<VkDescriptorSet>(8202));
 assert(!skinCountFor(device,dev,128)&&dev.skin.countPressure);
 CommandPins countPins;countPins.catalogs.insert(dev.skinVersion);countPins.sets.insert(fake<VkDescriptorSet>(8201));
 collectGpuResources(device,dev,countPins);
 assert(counts.size()==maxSkinCountVariants-2&&counts.count({1,0,0})&&counts.count({2,0,0})&&!counts.count({3,0,0})&&!counts.count({4,0,0}));
 assert(destroyedBuffers==4&&freed==3&&!dev.skin.countPressure);
 collectGpuResources(device,dev,countPins);
 assert(counts.size()==maxSkinCountVariants-2);
 state.commands.erase(parent);state.commands.erase(child);state.devices.erase(device);
 std::cout<<"Vulkan lifetimes: PASS (upload fence, secondary command pins, LRU, clone and geometry retirement)\n";
}
static void earlySkinTrial(){
 using namespace ms::vkcap;
 auto& tracker=T();tracker.hotReload=true;tracker.skinnedModel=true;tracker.allSkins=true;
 const auto device=fake<VkDevice>(9000);
 const auto command=fake<VkCommandBuffer>(9001);
 const auto position=fake<VkBuffer>(9002),blend=fake<VkBuffer>(9003),palette=fake<VkBuffer>(9004),
            output=fake<VkBuffer>(9005),count=fake<VkBuffer>(9006);
 std::array<uint8_t,40> pos{};std::array<uint8_t,32> weights{};const unsigned vertices=1;
 pos.front()=25;weights.front()=41;
 auto mapped=[&](VkBuffer buffer,uint64_t memory,const void* data,size_t size){
  tracker.created(gpuHandle(buffer),size,0x20);tracker.bound(gpuHandle(buffer),memory,0);
  tracker.mapped(memory,0,size,data);
 };
 mapped(position,9010,pos.data(),pos.size());mapped(blend,9011,weights.data(),weights.size());mapped(count,9012,&vertices,sizeof(vertices));
 const auto posHash=pcVertexHash(crc32c(0,pos.data(),pos.size()),pos.size()),blendHash=pcVertexHash(crc32c(0,weights.data(),weights.size()),weights.size());
 assert(pcVertexHash(0x72b1a301u,335880)==0x1f7f0600u&&pcVertexHash(0x21911ac3u,268704)==0xe70695e0u);
 sharedSkins={SharedSkin{},SharedSkin{}};
 sharedSkins[0].resourceVersion=90;
 auto& skin=sharedSkins[1];skin.resourceVersion=91;skin.iniDraws.resize(1);
 skin.mesh->vertices=1;skin.mesh->requiredBones=1;
 skin.mesh->rest.assign(pos.begin(),pos.end());skin.mesh->weights.assign(weights.begin(),weights.end());
 pcSkinProfiles.clear();pcSkinProfiles[{posHash,blendHash}]={1};
 tracker.skinMods={"Unused","Model"};
 tracker.setSkinReplacement(true,true,{"Model"});
 const auto early=tracker.earlySkinMatches.load(),reused=tracker.nativeSkinReused.load(),extra=tracker.skinDispatches.load();
 TintCmd recording;TintDevice dev;dev.skinVersion=tracker.skinVersion;
 dev.skin.profiles.resize(2);
 dev.skin.profiles[0].resourceVersion=90;dev.skin.profiles[1].resourceVersion=91;
 dev.skin.profiles[0].input[0]={fake<VkBuffer>(9029),{},40,40};
 auto& gpu=dev.skin.profiles[1];gpu.ready=true;gpu.input[0]={fake<VkBuffer>(9030),{},40,40};
 const std::array<VkDescriptorBufferInfo,4> originals{{{position,0,40},{blend,0,32},{palette,0,64},{output,0,40}}};
 const VkDescriptorBufferInfo uniform{count,0,4};
 {
  // Unmatched Blend excludes Position only for mandatory pairs. A later
  // in-place edit must recheck both streams before restoring the match.
  skin.requireInputEvidence=true;skin.pcSkinInputs={{posHash,blendHash}};
  tracker.perf.enabled=true;
  const auto inputs=[&]{return captureSkinInputs(gpuHandle(command),originals,{1});};
  const auto initial=inputs();
  assert(initial.first.hash&&initial.second.hash);
  weights.front()^=1;
  const auto skipped=tracker.perf.counts[RenderPerf::PositionSkipped].load();
  const auto read=tracker.perf.counts[RenderPerf::CrcBytes].load();
  const auto compared=tracker.perf.counts[RenderPerf::MappedCompareBytes].load();
  const auto miss=inputs();
  assert(miss.first.generation==initial.first.generation&&!miss.first.hash&&miss.second.hash!=initial.second.hash);
  assert(tracker.perf.counts[RenderPerf::PositionSkipped]==skipped+1);
  assert(tracker.perf.counts[RenderPerf::CrcBytes]==read+weights.size());
  assert(tracker.perf.counts[RenderPerf::MappedCompareBytes]==compared+weights.size());
  assert(captureSkinInputs(gpuHandle(command),originals,{0,1}).first.hash);
  skin.gpuSkinInputs.push_back({{ResourceKind::Storage,0,1},*miss.second.hash});
  assert(inputs().first.hash);skin.gpuSkinInputs.clear();
  independentPositions[posHash].insert(1);
  assert(inputs().first.hash);independentPositions.erase(posHash);
  pos.back()^=1;weights.front()^=1;
  const auto restored=inputs();
  assert(restored.first.hash==crc32c(0,pos.data(),pos.size())&&restored.second==initial.second);
  skin.pcSkinInputs->second=*initial.second.hash;
  pos.back()^=1;assert(inputs()==initial);
  skin.requireInputEvidence=false;skin.pcSkinInputs.reset();tracker.perf.enabled=false;
 }
 unsigned native=0;
 auto dispatch=[&]{++native;};
 sharedSkinDispatch(device,command,recording,dev,originals,uniform,1,dispatch);
 assert(native==1&&tracker.earlySkinMatches==early+1&&tracker.nativeSkinReused==reused+1&&tracker.skinDispatches==extra);
 assert(recording.sharedProduced.count({output,91})&&dev.skin.sharedOutput.at({output,91}).nativeOutput);

 // Reordering the catalog and adding an unrelated model preserves the live pose and GPU handles.
 auto keep=skin;auto added=SharedSkin{};added.resourceVersion=92;
 sharedSkins={keep,added};tracker.skinMods={"Model","New"};
 tracker.setSkinReplacement(true,true,{"Model","New"});
 synchronizeSkinProfiles(dev);
 assert(dev.skin.profiles.front().input[0].buffer==fake<VkBuffer>(9030)&&dev.skin.retired.size()==1);
 assert(dev.skin.sourceProfiles.at({position,blend})==Profiles{0}&&dev.skin.sharedOutput.count({output,91}));
 pcSkinProfiles[{posHash,blendHash}]={0};

 // A changed input that no longer matches the INI pair invalidates the learned association.
 pos.front()=26;
 tracker.perf.enabled=true;
 const auto misses=tracker.perf.counts[RenderPerf::SkinMiss].load();
 const auto hits=tracker.perf.counts[RenderPerf::SkinHit].load();
 sharedSkinDispatch(device,command,recording,dev,originals,uniform,1,dispatch);
 assert(native==2&&tracker.nativeSkinReused==reused+1&&dev.skin.sourceProfiles.empty()&&recording.sharedProduced.empty());
 sharedSkinDispatch(device,command,recording,dev,originals,uniform,1,dispatch);
 assert(native==3&&tracker.perf.counts[RenderPerf::SkinMiss]==misses+1&&tracker.perf.counts[RenderPerf::SkinHit]==hits+1);
 tracker.perf.enabled=false;

 // A different MOD stream still gets its own Dispatch and leaves the game's output intact.
 pos.front()=25;
 sharedSkins[0].mesh->rest[0]=99;
 dev.skin.sharedOutput.at({output,91}).buffer={fake<VkBuffer>(9033),{},40,40};
 dev.skin.pool=fake<VkDescriptorPool>(9034);dev.skin.storage=fake<VkDescriptorSetLayout>(9035);dev.skin.uniform=fake<VkDescriptorSetLayout>(9036);
 dev.skin.profiles[0].count=fake<VkDescriptorSet>(9037);
 dev.skin.sharedRemaps[{output,palette,91,0,64,0,0,0,91}]=fake<VkDescriptorSet>(9038);
 static unsigned modDispatches=0;
 upCmdDispatch=+[](VkCommandBuffer,uint32_t x,uint32_t y,uint32_t z){assert(x==1&&y==1&&z==1);++modDispatches;};
 upCmdPipelineBarrier=+[](VkCommandBuffer,VkPipelineStageFlags,VkPipelineStageFlags,VkDependencyFlags,uint32_t,const VkMemoryBarrier*,uint32_t,const VkBufferMemoryBarrier*,uint32_t,const VkImageMemoryBarrier*){};
 tintCmdBindDescriptorSets=+[](VkCommandBuffer,VkPipelineBindPoint,VkPipelineLayout,uint32_t,uint32_t,const VkDescriptorSet*,uint32_t,const uint32_t*){};
 sharedSkinDispatch(device,command,recording,dev,originals,uniform,1,[&]{assert(modDispatches==0);++native;});
 assert(native==4&&modDispatches==1&&tracker.skinDispatches==extra+1&&!dev.skin.sharedOutput.at({output,91}).nativeOutput);
 // Same skinned bytes but different materials/indices. One extra job for both,
 // never one cached result for two different invocations of the stock shader.
 auto& second=sharedSkins[1];
 second.mesh=std::make_shared<ms::VulkanSkinPayload>(*sharedSkins[0].mesh);
 second.mesh->attributes={42};second.mesh->indices={0,0};
 second.iniDraws.resize(1);
 indexSkinPoses(sharedSkins);
 assert(poseKey(0)==poseKey(1)&&skinKey(0)!=skinKey(1));
 dev.skin.profiles[1].ready=true;
 dev.skin.sourceProfiles.clear();
 pcSkinProfiles[{posHash,blendHash}]={0,1};
 const auto merged=tracker.skinSharedInputs.load();
 for(unsigned pose=0;pose<2;++pose){
  const auto previous=recording.sharedProduced.at({output,91}).revision;
  sharedSkinDispatch(device,command,recording,dev,originals,uniform,1,dispatch);
  assert(recording.sharedProduced.size()==1&&recording.sharedProduced.at({output,poseKey(1)}).revision!=previous);
  assert(modDispatches==2+pose&&native==5+pose&&tracker.skinSharedInputs==merged+1+pose);
 }
 assert(dev.skin.sourceProfiles.at({position,blend}).size()==2);
 second.mesh->weights[0]^=1;indexSkinPoses(sharedSkins);assert(poseKey(0)!=poseKey(1));
 dev.skin.sourceProfiles.clear();
 sharedSkinDispatch(device,command,recording,dev,originals,uniform,1,dispatch);
 assert(native==7&&modDispatches==3&&recording.sharedProduced.empty());
 second.mesh->weights.clear();second.weightOwner=0;indexSkinPoses(sharedSkins);assert(poseKey(0)==poseKey(1));
 second.mesh->rest[0]^=1;indexSkinPoses(sharedSkins);assert(poseKey(0)!=poseKey(1));
 // The current selection references only vertex 0. An additional, inactive
 // packed stream must not prevent native reuse or be claimed as covered.
 tracker.setSkinReplacement(true,true,{"Model"});
 auto& packed=sharedSkins[0];
 packed.mesh->vertices=2;packed.mesh->rest[0]=pos.front();packed.mesh->rest.resize(80,7);packed.mesh->weights.resize(64,8);
 packed.presentDrivenGeometry=true;packed.liveVertexBounds={{0,1}};
 const auto partial=tracker.skinNativeRangeReuse.load();
 sharedSkinDispatch(device,command,recording,dev,originals,uniform,1,dispatch);
 const auto& range=recording.sharedProduced.at({output,91});
 assert(range.vertex==output&&range.coverage.covers({0,1})&&!range.coverage.covers({1,2}));
 assert(native==8&&modDispatches==3&&tracker.skinNativeRangeReuse==partial+1);
 packed.liveVertexBounds={{0,2}};
 dev.skin.sharedOutput.at({output,91}).buffer.size=80;
 sharedSkinDispatch(device,command,recording,dev,originals,uniform,1,dispatch);
 assert(native==9&&modDispatches==4&&recording.sharedProduced.at({output,91}).vertex!=output);
 // A single prepared job can replace both calls. A live query, other sets or
 // an unrecognised shader must leave the two dispatches independent.
 const auto savedBind=tintCmdBindPipeline.load();
 static VkPipeline bound{};
 tintCmdBindPipeline=+[](VkCommandBuffer,VkPipelineBindPoint,VkPipeline pipeline){bound=pipeline;};
 dev.shaders.computeGroupLimit[0]=64;
 recording.compute=fake<VkPipeline>(9101);
 recording.computeSets={fake<VkDescriptorSet>(9102),fake<VkDescriptorSet>(9103)};
 dev.skin.paired.handle=fake<VkPipeline>(9104);
 dev.skin.paired.layout=fake<VkPipelineLayout>(9105);
 dev.skin.pairedCallers.insert(recording.compute);
 const auto pairs=tracker.skinPairedDispatches.load(),fallback=tracker.skinPairFallbacks.load();
 bool issued=false;
 auto record=[&]{issued=false;sharedSkinDispatch(device,command,recording,dev,originals,uniform,1,dispatch,{},&issued);};
 record();
 assert(issued&&native==9&&modDispatches==5&&tracker.skinPairedDispatches==pairs+1&&bound==recording.compute);
 recording.upperComputeSets=true;record();assert(!issued);
 recording.upperComputeSets=false;recording.openQueries=1;record();assert(!issued);
 recording.openQueries=0;dev.skin.pairedCallers.clear();record();
 assert(!issued&&native==12&&modDispatches==8&&tracker.skinPairFallbacks==fallback+3);
 tintCmdBindPipeline=savedBind;
 std::cout<<"Vulkan pre-dispatch skinning: PASS (GIMI hashes, equivalent profiles, native range coverage, distinct-input fallback, identity invalidation, incremental catalog)\n";
}
static void renderKeyTrial(){
 using namespace ms::vkcap;
 TextureProgram::Original asset;
 asset.appKeyFiles={"","nested.ini"};
 const std::string settings="[Constants]\nglobal $x=0\nglobal $y=3\n[KeyLook]\nkey=P\ntype=cycle\n$x=0,1\n$y=3,5\n";
 migoto::Engine engine;
 engine.load({{"",settings},{"nested.ini","namespace = Other\n"+settings}},true);
 engine.start();
 deliverRenderKeys(engine,asset,"Geometry",{{"Geometry","KeyLook",1,1,0,false,5},{"Other","KeyLook",0,1}},nullptr);
 engine.frame(1);
 assert(engine.global("$x","")->value==0&&engine.global("$x","Other")->value==1);
 assert(engine.global("$y","Other")->value==5);
 ModelLogicStatus status;
 deliverRenderKeys(engine,asset,"Geometry",{},&status);
 assert(status.keys.size()==2&&std::count_if(status.keys.begin(),status.keys.end(),[](const auto& key){
  return key.name=="KeyLook"&&key.file==1&&key.current==1&&key.choices==2;
 })==1);
 assert(status.seq==5&&status.result=="applied");
 deliverRenderKeys(engine,asset,"Geometry",{{"Geometry","KeyLook",1,0,0,false,6,1}},nullptr);
 engine.frame(2);
 assert(engine.global("$x","Other")->value==1&&engine.appResult==migoto::Engine::KeyResult::Expired);
 assert(acceptAppKey(engine,{"Geometry","KeyHold",0,-1,2,false,7,1}));
 deliverRenderKeys(engine,asset,"Geometry",{{"Geometry","Missing",1,0,0,false,8}},nullptr);
 assert(engine.appSeq==8&&engine.appResult==migoto::Engine::KeyResult::Rejected);
 // Logging samples the actual rejection, not the following post reset,
 // and ordinary status polls must not repeat a diagnostic.
 migoto::Engine guarded;
 guarded.load({{"","[Constants]\nglobal $menu = 2\nglobal $colour = 0\n[KeyColour]\nkey=C\ntype=cycle\ncondition = $menu == 1\n$colour = 0,1\n[Present]\npost $menu = 0\n"}},true);
 guarded.start();
 assert(ms::levelOf("vulkan-key-guard")==ms::Level::Debug);
 deliverRenderKeys(guarded,asset,"Palette",{{"Palette","KeyColour",0,1,0,false,9,0,true}},nullptr);
 guarded.frame(1);
 assert(guarded.global("$menu","")->value==0&&guarded.global("$colour","")->value==0);
 assert(guarded.blockedGuard.find("$menu=2.000000")!=std::string::npos);
 const auto reports=[](){
  const auto events=T().takeTextureEvents();
  return std::count_if(events.begin(),events.end(),[](const auto& e){return e.first=="vulkan-key-guard";});
 };
 assert(reports()==0);
 reportAppKey(guarded,status);reportAppKey(guarded,status);
 assert(status.seq==9&&status.result=="blocked"&&reports()==1);
 deliverRenderKeys(guarded,asset,"Palette",{{"Palette","KeyColour",0,1,0,false,10}},nullptr);
 guarded.frame(2);reportAppKey(guarded,status);
 assert(status.seq==10&&status.result=="blocked"&&reports()==0);
}
static void skinWorkTrial(){
 auto mesh=std::make_shared<ms::VulkanSkinPayload>();
 mesh->vertices=6;mesh->indexBytes=2;mesh->indices={0,0,1,0,2,0,3,0,4,0,5,0};
 SkinUses body,shadow;
 body[{1,20}]={mesh,{{0,3}}};shadow[{1,20}]={mesh,{{1,3}}};
 mergeSkinUses(body,shadow);
 assert(body.size()==1&&consumedSkinVertices(body)==3);
 shadow.clear();shadow[{2,20}]={mesh,{{3,6}}};
 mergeSkinUses(body,shadow);
 assert(body.size()==2&&consumedSkinVertices(body)==6);
}
static void selectedSkinVerticesTrial(){
 using ms::vkcap::SkinChoiceSnapshot;
 SharedSkin skin;
 skin.mesh->vertices=512;skin.mesh->indexBytes=2;skin.mesh->indices={4,0,63,0,65,0,127,0,240,1,250,1};
 const ms::When left{{"$look"},{{0}}},right{{"$look"},{{1}}},alternateMaterial{{"$look"},{{2}}};
 skin.variants.vars={{"$look",{0,1,2}}};skin.variants.defaults["$look"]=1;
 skin.iniDraws={{{{0,2},left},{{4,2},right,{1,~0u,~0u}},{{4,2},alternateMaterial,{2,~0u,~0u}}},{{{2,2},left}}};
 for(auto& rows:skin.iniDraws)for(auto& row:rows){row.vertices=packedRowVertices(*skin.mesh,row.range);}
 auto& capture=T();
 const auto names=capture.skinMods;
 capture.skinMods={"Static Geometry","Other"};
 const auto choose=[](int look,int other){
  return std::make_shared<const SkinChoiceSnapshot>(SkinChoiceSnapshot{
   {{{"Static Geometry"},{{"$look",look}}},{"Other",{{"$look",other}}}},{}});
 };
 const auto leftChoice=choose(0,0),rightChoice=choose(1,0);
 SharedGpuSkin gpu;
 const auto leftRange=skinVertexDemand(gpu,skin,0,leftChoice);
 assert(leftRange.first==4&&leftRange.end==128);
 const auto rightRange=skinVertexDemand(gpu,skin,0,rightChoice);
 const auto window=skinStorageWindow(rightRange,512,256);
 assert(rightRange.first==496&&rightRange.end==507&&window.first==480&&window.end==507);
 const SkinProduction partial{1,fake<VkBuffer>(777),window};
 assert(skin.iniDraws[0][1].images!=skin.iniDraws[0][2].images);
 assert(partial.coverage.covers(skinVertexDemand(gpu,skin,0,choose(2,1))));
 assert(partial.coverage.covers(skinVertexDemand(gpu,skin,0,choose(1,2))));
 assert(!partial.coverage.covers(leftRange));
 assert(skinVertexDemand(gpu,skin,0,leftChoice,1).end==128);
 skin.presentDrivenGeometry=true;
 assert(skinVertexDemand(gpu,skin,0,leftChoice).end==512);
 // A converted real-time rule can select any subrange of its pre-validated rows.
 skin.liveVertexBounds={rightRange,{}};
 const auto live=skinVertexDemand(gpu,skin,0,leftChoice);
 assert(live.first==rightRange.first&&live.end==rightRange.end);
 // Two distinct Blend streams may share the same Position file. A missing
 // identity must keep full demand, and both choices need the extra layer.
 {
  SharedSkin pair;
  auto spec=std::make_shared<ms::LogicSpec>();pair.logic=spec;
  spec->passes={{"input",{{"vb0",1},{"vb1",2}},{"vb0"},{}},{"draw",{},{},{}}};
  spec->parts["draw"]={{"position","input","vb0"},{"blend","input","vb1"}};
  pair.mesh->vertices=512;pair.iniDraws.resize(1);pair.logicPasses.resize(1);
  auto& route=pair.logicPasses[0];route.inputPass=&spec->passes[0];route.pass=&spec->passes[1];
  // The recorded PC aliases are fallbacks, never substitutes for a
  // different live stream identified by a declared override on this slot.
  migoto::Engine rules;
  SkinSource input;input.vertices=32;
  input.restIdentity={1,1,1280,13,48};input.blendIdentity={2,1,1024,17,0};
  const auto pc=ms::vkcap::pcVertexHash(13,1280);
  rules.overrides[pc];rules.overrides[17];
  auto direct=skinInputDraw(pair,route,input,rules);
  assert(direct.bindings.at("vb0").hash==pc&&direct.bindings.at("vb1").hash==17);
  input.restIdentity.bytes-=40;input.blendIdentity.hash.reset();
  auto older=skinInputDraw(pair,route,input,rules);
  assert(older.bindings.at("vb0").hash==1&&older.bindings.at("vb1").hash==2);
  assert(skinVertexHash(rules,13,1280,99)==pc&&skinVertexHash(rules,13,1281,99)==99);
  route.convertedLayers["layer"].vertices={240,256};
  auto& rows=pair.iniDraws[0];
  rows.push_back({{0,3},{},{},false,{"kind=drawindexed;position=file:p;blend=file:a;|"},{0,64}});
  rows.push_back({{3,3},{},{},false,{"kind=drawindexed;position=file:p;|"},{400,512}});
  indexSkinWindows(pair);assert(pair.inputWindows.empty());
  rows.back().resourceKeys={"kind=drawindexed;position=file:p;blend=file:b;|"};
  indexSkinWindows(pair);assert(pair.inputWindows.size()==2);
  const auto a=pair.inputWindows.at({"file:p","file:a"}),b=pair.inputWindows.at({"file:p","file:b"});
  assert(a.covers({0,64})&&a.covers({240,256})&&!a.covers({400,512}));
  assert(b.covers({400,512})&&b.covers({240,256})&&!b.covers({0,64}));
  // One override can write two inputs. Keep the output slot observable,
  // without enrolling the model for a fictitious two-hash match.
  spec->passes[0].bindings={{"vb0",1}};spec->passes[0].pairedOutput="vb1";
  spec->passes[1].bindings={{"ib",0x1234abcdu}};
  const ms::SourceDraw sourceDraw{"1234abcd",0};
  auto paired=ms::vkhook::findSkinLogicPass(*spec,sourceDraw);
  assert(paired.inputPass==&spec->passes[0]);
  ms::vkhook::readSkinInputs(pair,ms::PartSummary{},*spec,{sourceDraw});
  assert(!pair.pcSkinInputs);
  auto checked=skinInputDraw(pair,paired,input,rules);
  assert(checked.bindings.size()==1&&checked.bindings.at("vb0").hash==1);
  input.blendIdentity.hash=17;
  assert(skinInputDraw(pair,paired,input,rules).bindings.empty());
  pair.inputWindows.clear();indexSkinWindows(pair);
  assert(pair.inputWindows.size()==2&&pair.inputSlots.second=="vb1");
  spec->passes[0].pairedOutput.clear();
  assert(!ms::vkhook::findSkinLogicPass(*spec,sourceDraw).inputPass);
  spec->passes[0].bindings={{"vb3",1},{"vb5",2}};
  spec->parts["draw"]={{"position","input","vb3"},{"blend","input","vb5"}};
  pair.inputWindows.clear();indexSkinWindows(pair);
  assert(pair.inputWindows.size()==2&&pair.inputSlots.first=="vb3"&&pair.inputSlots.second=="vb5");
 }
 assert(skinStorageWindow(live,512,0).end==512);
 for(unsigned width:{2u,4u}){
  ms::VulkanSkinPayload mesh;mesh.vertices=9000;mesh.indexBytes=width;
  for(uint32_t index:{3,47,8880,8932,8999}){
   const auto* data=reinterpret_cast<const uint8_t*>(&index);
   mesh.indices.insert(mesh.indices.end(),data,data+width);
  }
  const auto sparse=packedRowVertices(mesh,{0,5});
  assert(sparse.first==3&&sparse.end==9000&&sparse.gapBegin==64&&sparse.gapEnd==8832);
  assert(skinStorageWindow(sparse,9000,256).processed()==232);
  assert(packedRowVertices(mesh,{0,6}).processed()==mesh.vertices);
  mesh.indices.assign(5*width,255);
  assert(packedRowVertices(mesh,{0,5}).processed()==mesh.vertices);
 }
 SkinVertices disjoint{0,64};
 disjoint.include({8300,8397});
 auto split=skinStorageWindow(disjoint,8397,256);
 assert(split.gapBegin==64&&split.gapEnd==8288&&split.processed()==173);
 assert(split.covers(disjoint)&&split.covers({8300,8397})&&!split.covers({64,65}));
 assert(!split.covers({0,8397})&&skinStorageWindow(disjoint,8397,0).processed()==8397);
 disjoint.include({200,270});
 assert(disjoint.covers({0,64})&&disjoint.covers({200,270})&&disjoint.covers({8300,8397}));
 assert(!split.covers(disjoint));
 disjoint.include({50,8390});
 assert(disjoint.processed()==8397);
 capture.skinMods=names;
 std::cout<<"Vulkan skin coverage: PASS (leading and trailing trim, unrelated MOD, material-only choice, bounded live INI)\n";
}
static void skinDescriptorRangesTrial(){
 using namespace ms::vkcap;
 auto& tracker=T();tracker.hotReload=true;tracker.skinnedModel=true;
 const auto command=uintptr_t(9400),secondary=uintptr_t(9401);
 const auto storage=uint32_t(VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
 std::array<uint8_t,128> position{};position[0]=9;position[64]=17;
 const std::array<uint32_t,3> count{71,1,66};
 auto create=[&](uint64_t buffer,uint32_t flags,size_t size,const void* bytes=nullptr){
  tracker.created(buffer,size,flags);tracker.bound(buffer,buffer+40,0);
  if(bytes)tracker.mapped(buffer+40,0,size,bytes);
 };
 create(9402,storage,128,position.data());create(9403,storage,96);
 create(9404,storage,256);create(9405,storage|VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,40);
 create(9406,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,sizeof(count),count.data());
 const auto layout=std::array<VkDescriptorBufferInfo,4>{{
  {fake<VkBuffer>(9402),64,40},{fake<VkBuffer>(9403),64,32},
  {fake<VkBuffer>(9404),128,64},{fake<VkBuffer>(9405),0,40}
 }};
 VkDescriptorBufferInfo uniform{fake<VkBuffer>(9406),4,4};
 assert(validateSkinDescriptors(secondary,layout,uniform,1));
 assert(!validateSkinDescriptors(secondary,layout,{uniform.buffer,0,4},1));
 auto invalid=layout;invalid[2].offset=224;
 assert(!validateSkinDescriptors(secondary,invalid,uniform,1));
 const auto first=tracker.skinInput(secondary,9402,40,true);
 const auto second=tracker.skinInput(secondary,9402,40,true,64);
 assert(first.generation==second.generation&&first.offset!=second.offset&&first.hash!=second.hash);
 assert(tracker.equalMappedBuffer(secondary,9402,position.data()+64,40,64));
 assert(!tracker.equalMappedBuffer(secondary,9402,position.data()+64,40));
 tracker.updated(secondary,9405,0,40,nullptr);
 const auto pose=tracker.skinProducer(secondary,9405,0,40);
 assert(pose.revision&&pose.generation);
 tracker.executeCommands(command,secondary);
 assert(tracker.skinProducer(command,9405,0,40)==pose);
 assert(tracker.skinProducer(command,9405,0,40,true)==pose);
 const uintptr_t separate=9420;
 assert(!tracker.skinProducer(separate,9405,0,40,true).revision);
 tracker.submitted(command);
 assert(tracker.skinProducer(0,9405,0,40)==pose);
 assert(!tracker.skinProducer(separate,9405,0,40,true).revision);
 // A transfer or Compute binding can write the same allocation through a different VkBuffer.
 tracker.created(9414,32,storage|VK_BUFFER_USAGE_TRANSFER_DST_BIT);
 tracker.bound(9414,9445,20);
 tracker.updated(command,9414,20,4,nullptr); // [40,44) does not overlap [0,40).
 assert(tracker.skinProducer(command,9405,0,40,true)==pose);
 tracker.descriptorLayout(9415,{{0,0}},{{0,1}},{{0,1}});
 tracker.descriptorAllocated(9416,9417,9415);
 tracker.descriptorWrite(9416,0,0,{ResourceKind::Storage,9414,0,8});
 const uint64_t set=9416;const uint32_t dynamic=4;
 tracker.bindDescriptors(command,true,1,0,&set,1,&dynamic,1);
 tracker.computeStorageWrites(command);
 assert(!(tracker.skinProducer(command,9405,0,40,true)==pose));
 tracker.updated(command,9405,0,40,nullptr);
 assert(tracker.skinProducer(command,9405,0,40,true).revision);
 tracker.opaqueComputeWrite(secondary);
 tracker.executeCommands(command,secondary);
 assert(!tracker.skinProducer(command,9405,0,40,true).revision);
 tracker.updated(command,9405,0,40,nullptr);
 assert(tracker.skinProducer(command,9405,0,40,true).revision);
 tracker.updated(command,9405,0,4,nullptr);
 assert(!(tracker.skinProducer(command,9405,0,40)==pose));
 tracker.destroyed(9405);
 create(9405,storage|VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,40);
 assert(tracker.skinProducer(command,9405,0,40).generation!=pose.generation);
 tracker.beginCommands(command);tracker.beginCommands(secondary);
 tracker.destroyed(9414);tracker.descriptorLayoutDestroyed(9415);tracker.descriptorReleased(9416);
 for(uint64_t i=9402;i<=9406;i++){tracker.unmapped(i+40);tracker.destroyed(i);}
}
static void skinBranchTrial(){
#ifdef GIBOX_VK_SPIRV_VALIDATION
 spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_1);
 for(bool image:{false,true}){
  const auto& stage=*branchShader(image)->compute;
  assert(tools.Validate(stage.code)&&stage.bindings.resources.size()==3);
 }
 #endif
 BranchRange range{{},fake<VkBuffer>(2),0,4,16,BranchOperation::Fill};
 assert(range.valid(20)&&!range.valid(19));
 range.operation=BranchOperation::Copy;
 assert(!range.valid(20));range.source=fake<VkBuffer>(1);
 assert(range.valid(20));range.first=~VkDeviceSize(3);assert(!range.valid(20));
 SkinGatePage page;SkinGate a,b;
 std::array<SkinGateSlot,4> slots{};
 page.mapped=slots.data();
 auto votes=std::make_shared<LayerVotes>();
 for(auto& vote:*votes)vote=std::make_shared<LayerVote>();
 *votes->at(0)={2,0,true};*votes->at(1)={3,0,true};
 a.layers=votes;b.layers=std::make_shared<LayerVotes>();
 b.layers->at(0)=votes->at(0);
 applySkinGate(page,a,true);applySkinGate(page,b,true);applySkinGate(page,b,true);
 assert(slots[2][1]==1&&slots[3][1]==1);
 applySkinGate(page,a,false);assert(slots[2][1]==1&&!slots[3][1]);
 applySkinGate(page,b,false);assert(!slots[2][1]&&!slots[3][1]);
 AttachmentOperations ops;RecordedBufferClear clear;clear.storage=true;
 ops.before.push_back({0,1,clear});
 assert(!skinAttachmentEffects(ops,true)&&skinAttachmentEffects(ops));
 ops.before.front().kernel=std::make_shared<BranchKernel>();
 assert(!skinAttachmentEffects(ops));
 ops.changesOutputs=true;assert(skinAttachmentEffects(ops));
 ops.preservesOutputs=true;assert(!skinAttachmentEffects(ops));
 std::cout<<"Vulkan gated branches: PASS (validated kernels, range checks, shared two-sided composition, fallback)\n";
}
static void skinMorphTrial(){
 {
  IniGeometry asset;asset.indexWidth=2;asset.texels=true;asset.bytes={0,0,3,0};
  migoto::DrawArguments point{false,1,1,1,0,0};
  assert(probeVertex(asset,{10,14},point)&&point.first==3);
  point.first=1;assert(!probeVertex(asset,{10,13},point));
  asset.indexWidth=4;asset.bytes={0,0,0,0,2,0,0,0};
  assert(probeVertex(asset,{10,14},point)&&point.first==2);
  assert(!probeVertex(asset,{10,14},point));
  auto device=std::make_unique<TintDevice>();device->singleSkinQueue=true;device->renderFrame=4;
  TintCmd recorded;
  auto first=std::make_shared<uint64_t>(0),second=std::make_shared<uint64_t>(0);
  recorded.depthWrites.push_back({fake<VkImageView>(1),first,SIZE_MAX});
  publishDepth(*device,recorded,true);assert(*first==5);
  recorded.depthWrites.front().publication=second;
  publishDepth(*device,recorded,true);assert(!*first&&*second==5);
  recorded.depthWrites.front().gate=0;
  publishDepth(*device,recorded,true);assert(!*second);
  recorded.depthWrites.front().gate=SIZE_MAX;
  publishDepth(*device,recorded,false);assert(!*second);
 }
 auto prior=std::move(sharedSkins);
 auto copies=cmdCopyBuffer.exchange(fake<CmdCopyBuffer>(42));
 const bool hot=T().hotReload;T().hotReload=true;
 sharedSkins.clear();sharedSkins.emplace_back();
 auto& part=sharedSkins.back();
 auto spec=std::make_shared<ms::LogicSpec>();part.logic=spec;
 spec->files={{"","mesh.ini","[ResourceLive]\n[TextureOverridePosition]\nhash = aabbccdd\nvb0 = ResourceLive\n"
   "[Constants]\nglobal $enabled=1\n[TextureOverrideSeparate]\nhash=234abcde\nif $enabled\nvb0=ResourceLive\nendif\n"
   "[TextureOverrideEffect]\nhash=deadbeef\n$enabled=0\nvb0=ResourceLive\n"}};
 spec->passes={{"skin",{{"vb0",0xaabbccdd}},{"vb0"},{}},{"part",{},{},{}}};
 spec->parts["part"]={{"position","skin","vb0"}};
 part.logicPasses.resize(1);part.iniDraws.resize(1);
 auto& route=part.logicPasses.front();route.inputPass=&spec->passes[0];route.pass=&spec->passes[1];
 auto data=std::make_shared<ShaderResourceAssets>();part.shaderAssets=data;
 auto seed=std::make_shared<IniGeometry>();seed->stride=40;seed->bytes.resize(80,7);
 data->buffers["resourceseed"]=seed;spec->resources["resourceseed"]="file:stream";
 part.mesh->vertices=5;part.mesh->rest.resize(200,7);
 part.iniDraws[0].push_back({{0,3},{},{},false,{"kind=drawindexed;position=file:stream;|"}, {3,5}});
 part.mesh->rest[135]=9;indexSkinPositions(part);assert(part.positionStreams.empty());
 part.mesh->rest[135]=7;indexSkinPositions(part);assert(part.positionStreams.at("file:stream").first==3);
 TintDevice dev;TintCmd cmd{fake<VkCommandPool>(11)};
 dev.singleSkinQueue=true;dev.upload.queued=true;dev.families[cmd.pool]=dev.upload.usedFamily;
 cmd.beginFlags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
 auto& initial=dev.iniBuffers[seed];initial.buffer=fake<VkBuffer>(7);initial.size=80;
 auto& rest=dev.skin.profiles.emplace_back().input[Rest];rest.buffer=fake<VkBuffer>(8);rest.size=200;
 auto& logic=dev.logic.try_emplace(spec.get(),spec,"").first->second;
 logic.initialized=true;logic.reportedFallbacks=4;
 TemporaryBuffer temp;temp.usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
 auto& ref=temp.reference;ref.kind=migoto::Ref::Buffer;ref.buffer={9,2,0,80,40};
 ref.fileSeed=std::make_shared<const std::string>("resourceseed");ref.bufferLease=std::make_shared<int>(1);
 dev.temporaryBuffersByHandle.emplace(fake<VkBuffer>(9),&temp);
 logic.driver.core().customResources["resourcelive"]=ref;
 auto morph=prepareSkinMorph(dev,cmd,0,{});
 assert(morph&&morph->range.dstOffset==120&&morph->range.size==80&&morph->seed==initial.buffer&&morph->rest==rest.buffer);
 dev.singleSkinQueue=false;assert(!prepareSkinMorph(dev,cmd,0,{}));
 dev.singleSkinQueue=true;++ref.buffer.generation;assert(!prepareSkinMorph(dev,cmd,0,{}));
 auto oldPositions=std::move(independentPositions);
 indexIndependentPositions(*data,*spec,logic.driver.core());
 assert(data->independentPositions==std::set<uint32_t>{0x234abcde});
 independentPositions.clear();independentPositions[0x234abcde].insert(0);
 dev.unprotectedPools.insert(cmd.pool);temp.usage|=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
 SkinSource source{};source.vertices=2;source.restIdentity={2,3,80,0x234abcde};
 assert(!independentRest(dev,cmd,source,{0})); // stale generation
 --ref.buffer.generation;
 const auto alt=independentRest(dev,cmd,source,{0});
 assert(alt&&alt->buffer==fake<VkBuffer>(9)&&alt->range==80&&!independentRest(dev,cmd,source,{}));
 source.restIdentity.hash=123;assert(!independentRest(dev,cmd,source,{0}));
 source.restIdentity.hash=0x234abcde;source.vertices=3;source.restIdentity.bytes=120;
 assert(!independentRest(dev,cmd,source,{0}));
 independentPositions=std::move(oldPositions);
 TintDraw draw;draw.bindings=1;draw.vertexBase=-3;draw.draws.emplace_back().range={2,3};
 auto args=skinGateArguments(draw,{true,3,1,0,0,2},true,true);
 assert(args&&args->size()==2&&(*args)[0][3]==2&&(*args)[1][3]==uint32_t(-3));
 sharedSkins=std::move(prior);T().hotReload=hot;cmdCopyBuffer.store(copies);
 std::cout<<"Vulkan morph: PASS (exact source, input selection, offset, generation, queue, gate base vertex)\n";
}
static void skinGateArgumentsTrial(){
 const auto remainder=[](std::string command){
  migoto::Engine engine;
  engine.load({{"test.ini","[TextureOverrideAll]\nhash = 12345678\n"+command+
   "\n[TextureOverrideFirst]\nhash = 12345678\nmatch_first_index = 0\ndrawindexed = 3,0,0\n"
   "[TextureOverrideOther]\nhash = 12345678\nmatch_first_index = 9\nhandling = skip\n"}},true);
  return ms::vkhook::skinSkipRemainder(engine,0x12345678);
 };
 const auto omitted=remainder("handling = skip");
 assert(omitted&&omitted->count(0)&&omitted->count(9)&&!omitted->count(3));
 assert(!remainder("if 1\nhandling = skip\nendif"));
 assert(!remainder("handling = skip\npost draw = 3, 0"));
 assert(!remainder("match_index_count = 3\nhandling = skip"));
 assert(!remainder("handling = skip\ndrawindexed = auto"));
 TintDraw plan;
 ms::LogicDriver::LiveDraw selection;
 auto& component=selection.effects.emplace_back();
 component.textures[0]=migoto::Ref::mod("mask");
 component.transparency=true;
 assert(wantsTexFxLayers(component)&&canPlanSkinLayers(plan,selection));
 plan.deferredSkin.emplace_back();
 assert(!canPlanSkinLayers(plan,selection)&&!needsIndependentLayer(selection));
 auto& request=selection.texFxRequests.emplace_back();
 request.issued.shaderRegex=component;
 assert(needsIndependentLayer(selection));
 request.pairedDraws=1;
 assert(!needsIndependentLayer(selection)&&!canPlanSkinLayers(plan,selection));
 plan.deferredSkin.clear();
 assert(canPlanSkinLayers(plan,selection));
 const migoto::DrawArguments caller{true,48,2,6,0,-3};
 plan.skip=true;
 auto slots=skinGateArguments(plan,caller,false,false);
 assert(slots&&slots->size()==1&&(*slots)[0]==(SkinGateSlot{48,2,6,uint32_t(-3),0}));
 SkinGate gate;
 gate.instances={2};
 SkinGatePage page;
 page.mapped=slots->data();
 applySkinGate(page,gate,true);
 assert((*slots)[0][0]==48&&(*slots)[0][1]==0);
 applySkinGate(page,gate,false);
 assert((*slots)[0][1]==2);
 plan.attachments.before.emplace_back(TimedAttachmentOperation{0,0,RecordedTemporaryClear{}});
 plan.attachments.after.emplace_back(TimedAttachmentOperation{0,0,RecordedBufferCopy{}});
 assert(!skinGateArguments(plan,caller,false,false));
 assert(skinGateEffects(plan)==(skinBranchBit(SkinBranch::Clear)|skinBranchBit(SkinBranch::BufferCopy)));
 plan.attachments.before.clear();
 plan.attachments.after.clear();
 plan.skip=false;plan.bindings=1;plan.originalAfter=1;
 auto& procedural=plan.draws.emplace_back();
 procedural.instances.procedural=migoto::DrawArguments{false,3,1,7,0,0};
 auto& indexed=plan.draws.emplace_back();
 indexed.range={17,0};indexed.instances.count=4;
 auto& empty=plan.draws.emplace_back();
 empty.instances.procedural=migoto::DrawArguments{false,0,1,0,0,0};
 assert(!skinGateArguments(plan,caller,false,false));
 slots=skinGateArguments(plan,caller,false,true);
 assert(slots&&slots->size()==4);
 assert((*slots)[1]==(SkinGateSlot{3,1,7,0,0})&&(*slots)[2]==(*slots)[0]&&(*slots)[3][0]==0);
 plan.draws[1].layerCall.emplace();
 assert(!skinGateArguments(plan,caller,false,true)&&skinGateEffects(plan)==skinBranchBit(SkinBranch::TexFx));
 plan.draws[1].layerCall.reset();
 plan.draws[1].dispatch=std::make_unique<TextureExecution::Dispatch>();
 assert(!skinGateArguments(plan,caller,false,true)&&skinGateEffects(plan)==skinBranchBit(SkinBranch::Compute));
 const auto prior=gpuCmdDispatchIndirect.exchange(+[](VkCommandBuffer,VkBuffer,VkDeviceSize){});
 plan.restoreCompute.emplace();
 auto& compute=*plan.draws[1].dispatch;
 compute.groups={9,7,3};
 slots=skinGateArguments(plan,caller,false,true);
 assert(slots&&slots->size()==4&&slots->back()==(SkinGateSlot{9,7,3,0,0}));
 gate.instances={2,1,2,7};
 page.mapped=slots->data();
 applySkinGate(page,gate,false);
 assert(slots->front()[1]==2&&slots->back()[1]==0);
 applySkinGate(page,gate,true);
 assert(slots->front()[1]==0&&slots->back()==(SkinGateSlot{9,7,3,0,0}));
 compute.indirect.emplace();
 assert(!skinGateArguments(plan,caller,false,true));
 auto args=std::make_shared<IniGeometry>();
 args->bytes={0,0,0,0,8,0,0,0,5,0,0,0,2,0,0,0};
 migoto::IssuedDraw::Indirect file{migoto::Ref::mod("resourceargs"),4};
 file.buffer.buffer={4,10,0,16};file.buffer.bufferLease=args;
 compute.immutableArguments=immutableDispatchGroups(file,compute.groups);
 slots=skinGateArguments(plan,caller,false,true);
 assert(slots&&slots->back()==(SkinGateSlot{8,5,2,0,0}));
 file.offset=8;assert(!immutableDispatchGroups(file,compute.groups));
 file.offset=0;file.buffer.kind=migoto::Ref::Buffer;
 assert(!immutableDispatchGroups(file,compute.groups));
 gpuCmdDispatchIndirect=prior;
}
static void immutableIniParamsTrial(){
 TintDevice dev;
 TintCmd command;
 command.pool=fake<VkCommandPool>(10080);
 dev.families[command.pool]=0;
 dev.upload.queued=true;dev.upload.usedFamily=0;
 upCmdCopyBufferToImage=+[](VkCommandBuffer,VkBuffer,VkImage,VkImageLayout,uint32_t,const VkBufferImageCopy*){};
 migoto::IssuedDraw issued;
 issued.shaderParams[{1,'x'}]=.5f;
 VkImageView view{};
 std::optional<ParameterUpdate> update;
 std::string reason;
 const auto bind=[&]{return bindIniParams(dev,command,issued,view,update,reason,true);};
 assert(!bind()&&dev.shaders.parameterSnapshotRequests.size()==1&&dev.shaders.parameterImageRequests.empty());
 auto& first=dev.shaders.parameterSnapshots.begin()->second;
 first.gpu.view=fake<VkImageView>(10081);first.lease=std::make_shared<char>(0);
 dev.shaders.parameterSnapshotRequests.clear();
 dev.upload.initializingResource=first.lease;
 assert(!bind());
 dev.upload.initializingResource.reset();
 assert(bind()&&view==first.gpu.view&&!update&&command.attachmentPins.count(first.lease));
 issued.shaderParams[{1,'x'}]=.75f;
 assert(!bind()&&dev.shaders.parameterSnapshots.size()==2);
 issued.shaderParams[{1,'x'}]=.5f;
 assert(bind()&&view==first.gpu.view);
 assert(!bindImageSnapshot(dev,command,{},view,reason));
 auto& blank=dev.shaders.parameterSnapshots.at({});
 blank.gpu.view=fake<VkImageView>(10082);blank.lease=std::make_shared<char>(0);
 dev.upload.initializingResource=blank.lease;
 assert(!bindImageSnapshot(dev,command,{},view,reason));
 dev.upload.initializingResource.reset();
 assert(bindImageSnapshot(dev,command,{},view,reason)&&view==blank.gpu.view&&command.attachmentPins.count(blank.lease));
 assert(bind()&&view==first.gpu.view);
 std::cout<<"Vulkan cross-CB IniParams: PASS (same-width snapshots isolated, fence and recording lease, no inline upload)\n";
}
static void skinSubmissionTrial(){
 using namespace ms::vkcap;
 auto& tracker=T();tracker.enabled=true;tracker.hotReload=true;tracker.allSkins=true;tracker.skinnedModel=true;
 const auto device=fake<VkDevice>(9500);
 const auto pool=fake<VkCommandPool>(9501);
 const auto queue=fake<VkQueue>(9502),otherQueue=fake<VkQueue>(9503);
 const auto first=fake<VkCommandBuffer>(9504),second=fake<VkCommandBuffer>(9505),consumer=fake<VkCommandBuffer>(9506),
            otherFrame=fake<VkCommandBuffer>(9507),child=fake<VkCommandBuffer>(9508),parent=fake<VkCommandBuffer>(9509);
 const auto native=fake<VkBuffer>(9510),previous=fake<VkBuffer>(9511),rest=fake<VkBuffer>(9512),blend=fake<VkBuffer>(9513),
            output=fake<VkBuffer>(9514),old=fake<VkBuffer>(9515),otherOutput=fake<VkBuffer>(9516);
 auto& state=tintState();auto& dev=state.devices[device];
 dev.singleSkinQueue=true;dev.upload.queued=true;dev.upload.usedFamily=9;dev.skinVersion=tracker.skinVersion;
 state.queues[queue]={device,9};state.queues[otherQueue]={device,9};
 for(auto cmd:{first,second,consumer,otherFrame,child,parent}){state.commands[cmd]={device,TintCmd{pool}};}
 tracker.skinMods={"Synthetic"};
 tracker.setSkinReplacement(true,true,{"Synthetic"});
 const auto makeBuffer=[&](VkBuffer buffer,size_t bytes,uint64_t allocation,uint64_t offset=0){
  const auto storage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
  tracker.created(gpuHandle(buffer),bytes,storage);tracker.bound(gpuHandle(buffer),allocation,offset);
 };
 makeBuffer(native,120,9530);makeBuffer(previous,120,9531);
 makeBuffer(rest,120,9532);makeBuffer(blend,96,9533);
 const auto build=[&](VkCommandBuffer cmd,VkBuffer vertex,VkBuffer replacement,uint64_t revision){
  tracker.updated(gpuHandle(cmd),gpuHandle(vertex),0,120,nullptr);
  const auto writer=tracker.skinProducer(gpuHandle(cmd),gpuHandle(vertex),0,120,true);
  SkinSource origin{rest,blend,3,2,revision,tracker.skinInput(gpuHandle(cmd),gpuHandle(rest),120,false),
                    tracker.skinInput(gpuHandle(cmd),gpuHandle(blend),96,false),writer};
  auto& cmdState=state.commands.at(cmd).second;
  cmdState.skinSources[vertex]=origin;cmdState.sharedProduced[{vertex,44}]={revision,replacement};
  return SkinNeed{{vertex,44},replacement,{ResourceKind::Vertex,gpuHandle(vertex),0,120,writer.generation},
                  rest,blend,origin.restIdentity,origin.blendIdentity,3,2};
 };
 const auto current=build(first,native,output,1),prior=build(child,previous,old,2);
 build(second,native,otherOutput,3);
 tracker.executeCommands(gpuHandle(parent),gpuHandle(child));trackExecutedResources(parent,1,&child);
 std::array<VkDrawIndexedIndirectCommand,2> args{},secondArgs{};
 auto record=[&](VkCommandBuffer cmd,std::array<VkDrawIndexedIndirectCommand,2>& data){
  auto& rec=state.commands.at(cmd).second.skinGates;
  rec=std::make_unique<SkinGateRecording>();rec->catalog=tracker.skinVersion;
  rec->page=std::make_shared<SkinGatePage>();rec->page->mapped=data.data();
  rec->gates.push_back({{current,prior},{2,5},0,0,false});
 };
 record(consumer,args);record(otherFrame,secondArgs);
 const auto check=[&](std::initializer_list<SkinSubmitCommand> batch,bool part,VkQueue q){
  resolveSkinSubmission(q,batch);
  assert(args[0].instanceCount==(part?0:2)&&args[1].instanceCount==(part?5:0));
 };
 check({{consumer},{first},{parent}},false,queue); // recording alone establishes neither pose
 check({{second},{first},{parent},{consumer}},true,queue); // last producer in submit order, including a secondary
 check({{first},{second},{parent},{consumer}},false,queue); // another output is actually last
 auto& produced=state.commands.at(first).second.sharedProduced.at(current.key);
 auto& guarded=state.commands.at(consumer).second.skinGates->gates.front();
 produced.coverage={2,3};
 guarded.needs[0].required={0,3};
 check({{first},{parent},{consumer}},false,queue);
 assert(guarded.failure==SkinOrder::Coverage);
 guarded.needs[0].required={2,3};
 check({{first},{parent},{consumer}},true,queue);
 auto& past=state.commands.at(parent).second.sharedProduced.at(prior.key);
 past.coverage={1,3};guarded.needs[1].required={0,1};
 check({{first},{parent},{consumer}},false,queue);
 assert(guarded.failure==SkinOrder::Coverage);
 past.coverage={0,3};guarded.needs[1].required={};
 // A hidden part records just the native indirect fallback.
 guarded.instances.resize(1);args[1].instanceCount=0;
 resolveSkinSubmission(queue,{{first},{parent},{consumer}});
 assert(args[0].instanceCount==0&&args[1].instanceCount==0);
 resolveSkinSubmission(queue,{{consumer}});
 assert(args[0].instanceCount==2&&args[1].instanceCount==0);
 guarded.instances.push_back(5);produced.coverage={0,3};guarded.needs[0].required={0,3};
 submittedCommand(queue,first);submittedCommand(queue,parent);
 const auto initial=dev.skin.submittedOutputs.at(current.key).execution;
 check({{consumer}},true,queue);
 check({{consumer}},false,otherQueue);
 check({{consumer,false}},false,queue);
 tracker.setSkinReplacement(true,true,{});
 check({{consumer}},false,queue);
 tracker.setSkinReplacement(true,true,{"Synthetic"});
 check({{consumer}},true,queue);
 restoreSkinGate(consumer);
 assert(args[0].instanceCount==2&&args[1].instanceCount==0);
 std::array<uint8_t,120> hostOutput{};
 tracker.mapped(9530,hostOutput.size(),hostOutput.size(),hostOutput.data());
 check({{consumer}},true,queue);
 tracker.unmapped(9530);
 check({{consumer}},true,queue);
 tracker.mapped(9530,0,hostOutput.size(),hostOutput.data());
 check({{consumer}},false,queue);
 dev.trackedSkinHostAccess=true;
 auto epoch=tracker.skinHostEpoch.load();
 const auto earlyFence=fake<VkFence>(9611),producerFence=fake<VkFence>(9612);
 const SkinSubmitStamp earlyStamp(epoch),producerStamp(epoch);
 submittedCommand(queue,first,true,producerStamp);
 dev.skinFences[earlyFence]=earlyStamp.serial;
 dev.skinFences[producerFence]=producerStamp.serial;
 completeSkinFences(device,1,&earlyFence);
 check({{consumer}},true,queue);
 completeSkinFences(device,1,&producerFence);
 check({{consumer}},false,queue);
 submittedCommand(queue,first,true,epoch);
 check({{consumer}},true,queue);
 forgetSkinFences(device,1,&earlyFence);
 completeSkinFences(device,1,&earlyFence);
 check({{consumer}},false,queue);
 submittedCommand(queue,first,true,tracker.skinHostEpoch.load());
 check({{consumer}},true,queue);
 tracker.skinHostRange(9530,120,64);
 check({{consumer}},true,queue);
 tracker.skinHostRange(9530,119,1);
 check({{consumer}},false,queue);
 submittedCommand(queue,first,true,tracker.skinHostEpoch.load());
 check({{consumer}},true,queue);
 // Old GPU timestamp reads must not revoke a newer pose. Resubmitting
 // the same command updates the proof even when the CB was not re-recorded.
 const auto poolTime=fake<VkQueryPool>(9613);
 dev.trackSkinQueries=true;
 recordSkinTimestamp(child,poolTime,2);
 recordSkinTimestamp(child,poolTime,3);
 const auto occlusion=fake<VkQueryPool>(9614);
 captureAttachmentQuery(child,true);
 captureAttachmentQuery(child,false,occlusion,1);
 trackExecutedResources(parent,1,&child);
 resolveSkinSubmission(queue,{{parent}},earlyStamp.serial);
 completeSkinQueries(device,occlusion,1,1);
 assert(dev.skinQueryThrough==earlyStamp.serial);
 completeSkinQueries(device,poolTime,2,2);
 assert(dev.skinQueryThrough==earlyStamp.serial);
 check({{consumer}},true,queue);
 const SkinSubmitStamp later(tracker.skinHostEpoch.load());
 resolveSkinSubmission(queue,{{parent}},later.serial);
 completeSkinQueries(device,poolTime,3,1);
 assert(dev.skinQueryThrough==later.serial);
 check({{consumer}},false,queue);
 submittedCommand(queue,first,true,tracker.skinHostEpoch.load());
 check({{consumer}},true,queue);
 {
  // A completed query can invalidate only the previous pose. Keep the two
  // material draws mutually exclusive with both history and native fallback.
  const auto testCmd=fake<VkCommandBuffer>(9615);
  state.commands[testCmd]={device,TintCmd{pool}};
  auto& cmd=state.commands.at(testCmd).second;
  cmd.vertex[0]=native;cmd.vertex[2]=previous;
  std::array<VkDrawIndexedIndirectCommand,5> data{};
  cmd.skinGates=std::make_unique<SkinGateRecording>();
  auto& rec=*cmd.skinGates;rec.catalog=dev.skinVersion;
  rec.page=std::make_shared<SkinGatePage>();rec.page->mapped=data.data();
  rec.page->gpu.buffer=fake<VkBuffer>(9616);
  TintDraw plan;plan.bindings=5;plan.newVertex[0]=output;plan.newVertex[2]=old;
  plan.deferredSkin={current,prior};plan.draws.resize(2);
  plan.draws[0].range={2,3};plan.draws[0].instances.count=5;
  plan.draws[1].range={5,6};plan.draws[1].instances.count=3;
  assert(canResetSkinHistory(plan,cmd));
  plan.draws[1].writesStorage=true;
  assert(!canResetSkinHistory(plan,cmd));
  plan.draws[1].writesStorage=false;
  std::array<uint8_t,120> history{};
  tracker.mapped(9531,0,history.size(),history.data());
  // Executing the child again replaced the earlier bounded coverage.
  past.coverage={0,3};
  const SkinSubmitStamp stamp(tracker.skinHostEpoch.load());
  submittedCommand(queue,parent,true,stamp);
  submittedCommand(queue,first,true,stamp);
  assert(prepareSkinGate(device,dev,cmd,plan,{true,9,2,0,0,0},0,0));
  assert(rec.entries==5&&plan.historyAlternative&&data[3].firstIndex==2&&data[4].indexCount==6);
  auto instances=[&](){
   std::array<uint32_t,5> counts{};
   for(size_t i=0;i<data.size();++i)counts[i]=data[i].instanceCount;
   return counts;
  };
  assert((instances()==std::array<uint32_t,5>{2,0,0,0,0}));
  resolveSkinSubmission(queue,{{testCmd}});
  assert((instances()==std::array<uint32_t,5>{0,5,3,0,0}));
  resolveSkinSubmission(queue,{{parent}},stamp.serial);
  completeSkinQueries(device,poolTime,3,1);
  resolveSkinSubmission(queue,{{first},{testCmd}});
  assert((instances()==std::array<uint32_t,5>{0,0,0,5,3}));
  restoreSkinGate(testCmd);
  assert((instances()==std::array<uint32_t,5>{2,0,0,0,0}));
  resolveSkinSubmission(queue,{{testCmd}}); // current pose also invalid
  assert((instances()==std::array<uint32_t,5>{2,0,0,0,0}));
  rec.gates.front().needs[1].required={0,4};
  resolveSkinSubmission(queue,{{first},{testCmd}});
  assert((instances()==std::array<uint32_t,5>{2,0,0,0,0}));
  rec.gates.front().needs[1].required={};
  resolveSkinSubmission(queue,{{first},{parent},{testCmd}});
  assert((instances()==std::array<uint32_t,5>{0,5,3,0,0}));
  state.commands.erase(testCmd);
  tracker.unmapped(9531);
  submittedCommand(queue,parent,true,tracker.skinHostEpoch.load());
  submittedCommand(queue,first,true,tracker.skinHostEpoch.load());
 }
 completeSkinQueries(device,poolTime,1,2);
 check({{consumer}},false,queue); // one unknown index
 submittedCommand(queue,first,true,tracker.skinHostEpoch.load());
 forgetSkinQueries(device,poolTime);
 completeSkinQueries(device,poolTime,2,1);
 check({{consumer}},false,queue);
 assert(!skinMayWaitForHost(1,nullptr,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,0,nullptr,0,nullptr,0,nullptr));
 assert(skinMayWaitForHost(1,nullptr,VK_PIPELINE_STAGE_HOST_BIT,0,0,nullptr,0,nullptr,0,nullptr));
 VkDependencyInfo waits{};VkMemoryBarrier2 barrier{};
 waits.memoryBarrierCount=1;waits.pMemoryBarriers=&barrier;
 barrier.srcStageMask=VK_PIPELINE_STAGE_2_TRANSFER_BIT;
 assert(!skinMayWaitForHost(1,nullptr,&waits));
 barrier.srcStageMask=VK_PIPELINE_STAGE_2_HOST_BIT;
 assert(skinMayWaitForHost(1,nullptr,&waits));
 submittedCommand(queue,first,true,tracker.skinHostEpoch.load());
 // Menu staging mappings have no access to this pose.
 tracker.mapped(9555,0,hostOutput.size(),hostOutput.data());
 check({{consumer}},true,queue);
 tracker.unmapped(9555);
 check({{consumer}},true,queue);
 tracker.freedMemory(9555);
 VkCommandBufferSubmitInfo commandInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,nullptr,consumer,1};
 VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2,nullptr,0,0,nullptr,1,&commandInfo,0,nullptr};
 resolveSkinSubmit2(queue,1,&submit);
 assert(args[0].instanceCount==0&&args[1].instanceCount==5);
 submit.flags=VK_SUBMIT_PROTECTED_BIT;
 resolveSkinSubmit2(queue,1,&submit);
 assert(args[0].instanceCount==2&&args[1].instanceCount==0);
 check({{consumer,true,true}},false,queue);
 state.commands.at(consumer).second.waitsForHost=true;
 check({{consumer}},false,queue);
 state.commands.at(consumer).second.waitsForHost=false;
 tracker.skinHostEpoch.fetch_add(1);
 check({{consumer}},false,queue);
 check({{first},{consumer}},true,queue);
 tracker.allocatedExplicitFlush(9530);
 submittedCommand(queue,first,true,tracker.skinHostEpoch.load());
 tracker.skinHostSync(SkinSync::Idle);
 check({{consumer}},true,queue);
 tracker.skinHostRange(9530,16,32);
 check({{consumer}},false,queue);
 tracker.unmapped(9530);
 check({{consumer}},false,queue);
 submittedCommand(queue,first,true,tracker.skinHostEpoch.load());
 tracker.skinHostEpoch.fetch_add(1);
 check({{consumer}},true,queue); // producer ran after the last unmap
 tracker.mapped(9530,0,hostOutput.size(),hostOutput.data());
 tracker.unmapped(9530);
 check({{consumer}},false,queue); // a short write window invalidates this pose
 submittedCommand(queue,first,true,tracker.skinHostEpoch.load());
 tracker.mapped(9530,120,hostOutput.size(),hostOutput.data());
 check({{consumer}},true,queue);
 tracker.unmapped(9530);
 // Another frame has a different mapped range even while the previous command is in flight.
 check({{consumer}},true,queue);
 submittedCommand(queue,consumer);
 resolveSkinSubmission(queue,{{otherFrame}});
 assert(args[1].instanceCount==5&&secondArgs[1].instanceCount==5);
 submittedCommand(queue,first,true,tracker.skinHostEpoch.load()); // a new execution of the same recorded writer
 assert(dev.skin.submittedOutputs.at(current.key).execution!=initial);
 auto& gate=state.commands.at(otherFrame).second.skinGates->gates.front();
 makeBuffer(fake<VkBuffer>(9517),20,9530,20);
 tracker.updated(gpuHandle(second),9517,0,4,nullptr);
 resolveSkinSubmission(queue,{{second},{otherFrame}});
 assert(!gate.replacement&&secondArgs[0].instanceCount==2&&secondArgs[1].instanceCount==0);
 tracker.opaqueComputeWrite(gpuHandle(second));
 resolveSkinSubmission(queue,{{second},{otherFrame}});
 assert(!gate.replacement);
 tracker.destroyed(gpuHandle(native));makeBuffer(native,120,9530);
 resolveSkinSubmission(queue,{{otherFrame}});
 assert(!gate.replacement);
 for(auto cmd:{first,second,consumer,otherFrame,child,parent}){
  tracker.beginCommands(gpuHandle(cmd));state.commands.erase(cmd);
 }
 for(auto buffer:{native,previous,rest,blend,fake<VkBuffer>(9517)}){tracker.destroyed(gpuHandle(buffer));}
 tracker.freedMemory(9530);
 state.queues.erase(queue);state.queues.erase(otherQueue);state.devices.erase(device);
 std::cout<<"Vulkan skin submit selection: PASS (ordered and swapped batches, previous pose, secondary, replay, overwrite and fallback)\n";
}
static void startupTextureBudgetTrial(){
 constexpr uint64_t mib=1ull<<20;
 const HostMemory ample{8192*mib,3072*mib};
 assert(memoryTarget(ample,8192*mib,0,0,0)>512*mib);
 assert(memoryTarget(ample,1024*mib,0,0,0)==256*mib);
 assert(memoryTarget(ample,8192*mib,128*mib,1024*mib,896*mib)==128*mib);
 assert(memoryTarget(ample,8192*mib,128*mib,1024*mib,1200*mib)==0);
 assert(memoryTarget({},0,0,0,0)==unknownMemoryLimit);
 assert(memoryTarget({8192*mib,2048*mib},8192*mib,0,0,0)==
        memoryTarget({8192*mib,1748*mib},8192*mib,300*mib,0,0));
 VkPhysicalDeviceMemoryProperties props{};
 props.memoryTypeCount=3;props.memoryHeapCount=2;
 props.memoryHeaps[0].size=1024*mib;props.memoryHeaps[1].size=8192*mib;
 props.memoryTypes[0]={VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT|VK_MEMORY_PROPERTY_PROTECTED_BIT,0};
 props.memoryTypes[1]={VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT|VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT,0};
 props.memoryTypes[2]={VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,1};
 assert(uploadHeap(props)==1);
 auto& tracker=T();
 sharedSkins.assign(3,SharedSkin{});
 // A small successful attachment must not cancel the larger pending output.
 {
  const bool previous=tracker.hotReload;tracker.hotReload=true;
  TintDevice scene;scene.upload.imageBytes=scene.budget.limit-(1u<<20);
  assert(!geometryRoom(scene,4u<<20));
  assert(geometryRoom(scene,65536)&&scene.upload.meshDemand==(4u<<20));
  scene.upload.imageBytes-=4u<<20;
  assert(geometryRoom(scene,4u<<20)&&!scene.upload.meshDemand);
  tracker.hotReload=previous;
 }
 tracker.skinMods={"Large","Medium","Small"};
 tracker.setSkinReplacement(true,true,tracker.skinMods);
 sharedSkins[0].images={0,1};sharedSkins[1].images={2,~0u};sharedSkins[2].images={3,~0u};
 sharedImages.resize(5);
 const std::vector<uint64_t> sizes{64,64,50,38,20};
 for(size_t i=0;i<sizes.size();i++){sharedImages[i].ref.len=sizes[i]<<20;}
 texturePrograms.resize(1);texturePrograms[0].images["color"]={{{4,4,4}}};
 tracker.renderMods={"Texture"};tracker.setRenderReplacement(true,tracker.renderMods,"original");
 TintDevice dev;
 dev.skin.profiles.resize(sharedSkins.size());dev.upload.images.resize(sharedImages.size());
 dev.upload.memory=props;dev.budget.heap=uploadHeap(props);
 updateDeviceBudget(dev,{8192*mib,832*mib},true);
 assert(dev.budget.limit==192*mib);
 refreshWarmSelection(dev);
 assert((dev.upload.warm==std::set<unsigned>{2,3,4})&&dev.upload.warm==dev.upload.protectedWarm);
 assert(dev.skinPreload.size()==3);
 sharedImages[0].ref.len=170ull<<20;
 dev.warmDirty=true;
 refreshWarmSelection(dev);
 assert(dev.demandOnlySkins==Profiles{0}&&dev.upload.overBudget.empty()&&!dev.upload.warm.count(0));
 requestSkinImages(dev,{0});assert(dev.upload.requested.empty());
 // A large archive is not itself a draw. A 170 MiB pass can run at 192 MiB,
 // a 234 MiB pass cannot, and another pass can still request a shared ID.
 {
  DrawImageDemand pass(dev,true);skinImage(dev.upload,0);skinImage(dev.upload,1);
 }
 assert(dev.upload.requested.empty());
 {
  DrawImageDemand pass(dev,true);skinImage(dev.upload,0);skinImage(dev.upload,0);
 }
 assert(dev.upload.requested==Profiles{0});
 {
  DrawImageDemand pass(dev,true);skinImage(dev.upload,1);skinImage(dev.upload,0);
 }
 assert(dev.upload.requested==Profiles{0});
 dev.upload.requested.clear();
 // Restore the entire 342 MiB working set without toggling the catalog.
 updateDeviceBudget(dev,ample);refreshWarmSelection(dev);
 assert(dev.demandOnlySkins.empty()&&dev.upload.overBudget.empty());
 assert((dev.upload.warm==std::set<unsigned>{0,1,2,3,4}));
 const auto steady=dev.budget.limit;
 updateDeviceBudget(dev,{8192*mib,3060*mib});
 assert(dev.budget.limit==steady&&!dev.warmDirty);
 updateDeviceBudget(dev,{8192*mib,832*mib});refreshWarmSelection(dev);
 assert(dev.demandOnlySkins==Profiles{0});
 // References to one resource count once, but different generations cannot alias.
 {
  auto& upload=dev.upload;
  const ImageKey key{"scene","revision","texture.json","1",0,0,0,0,false,false,0,0,""};
  upload.imageKeys={key,key};
  assert(missingWarmBytes(upload,{0,1},{})==170*mib);
  {DrawImageDemand pass(dev,true);skinImage(upload,0);skinImage(upload,1);}
  assert((upload.requested==Profiles{0,1}));upload.requested.clear();
  assert(missingWarmBytes(upload,{1},{key})==0);
  std::get<1>(upload.imageKeys[1])="changed";
  assert(missingWarmBytes(upload,{0,1},{})==234*mib);
  upload.imageKeys.clear();
 }
 // A budget drop between catalog construction and publication cannot
 // deadlock hot reload waiting for two copies to be resident together.
 {
  TintDevice staged;staged.budget.limit=192*mib;staged.upload.imageBytes=128*mib;
  staged.upload.assets={sharedImages[0]};staged.upload.images.resize(1);
  auto next=std::make_shared<StagedCatalog>();
  staged.preparingCatalog=next;staged.preparedImages.insert(0);
  auto prior=std::atomic_exchange(&stagedCatalog,next);
  serviceStagedCatalog({},staged);
  assert(next->gpuPrepared&&staged.preparedImages.empty()&&staged.upload.warm.empty());
  std::atomic_store(&stagedCatalog,prior);
 }
 // Packed menu images are admitted as a complete working set, independently of the oversized model.
 sharedImages.resize(7);dev.upload.images.resize(7);
 sharedImages[5].ref.len=1u<<20;sharedImages[6].ref.len=1u<<20;
 sharedSkins[0].presentImages={5,6};
 dev.warmDirty=true;refreshWarmSelection(dev);
 assert((dev.upload.presentWarm==std::set<unsigned>{5,6}));
 assert((dev.upload.warm==std::set<unsigned>{2,3,4,5,6})&&dev.demandOnlySkins==Profiles{0});
 SkinImage model;
 model.ref={1024,1024,0,ms::textureBytes(1024,1024,11),11,ms::TextureColor::Srgb};
 model.ref.gpu={{"gpu/full-rgba.bin",4096,4096,13,ms::TextureColor::Srgb,ms::TextureStorage::Rgba8}};
 assert(!uploadVariant(model,{},8192));
 assert(allocationEstimate(dev.upload,model)<6u*1024*1024);
 model.ref.gpu.push_back({"gpu/full-bc.bin",4096,4096,13,ms::TextureColor::Srgb,ms::TextureStorage::BC7});
 assert(!uploadVariant(model,{VK_FORMAT_BC7_SRGB_BLOCK},8192));
 model.ref.gpu.push_back({"gpu/capped-bc.bin",1024,1024,11,ms::TextureColor::Srgb,ms::TextureStorage::BC7});
 const auto* compressed=uploadVariant(model,{VK_FORMAT_BC7_SRGB_BLOCK},8192);
 assert(compressed&&compressed->file=="gpu/capped-bc.bin");
 dev.upload.allocations[{1024,1024,11,VK_FORMAT_BC7_SRGB_BLOCK}]=8u<<20;
 assert(!uploadVariant(model,{VK_FORMAT_BC7_SRGB_BLOCK},8192,dev.upload.allocations));
 std::cout<<"Vulkan startup textures: PASS (small complete sets fit a shared budget across model and texture MODs)\n";
}
static void sharedAnimationTrial(){
 using namespace ms::vkhook;
 Catalog package,combined;
 package.skins.resize(3);
 for(auto& skin:package.skins){
  skin.animated=true;skin.mesh->vertices=3;
  skin.mesh->weights.assign(96,1);
 }
 auto& base=package.skins.front();
 auto& changed=package.skins.back();
 changed.mesh->weights.back()=2;
 assert(!shareAnimationWeights(changed,base,0)&&!changed.weightOwner);
 auto& next=package.skins[1];
 assert(shareAnimationWeights(next,base,0)==96&&next.mesh->weights.empty());
 combined.skins.resize(1);
 appendPackage(combined,package);
 assert(combined.skins[2].weightOwner==1&&package.skins[1].weightOwner==0);
 sharedSkins=combined.skins;
 ms::vkcap::SkinFrameSelection frames;
 frames.version=19;frames.profiles={0,2,2,2};
 SkinSource old;old.preparedCatalog=19;old.preparedProfiles={1};
 assert(previousAnimationProfile(2,old,19,frames)==1);
 assert(previousAnimationProfile(2,old,20,frames)==2);
 assert(previousAnimationProfile(3,old,19,frames)==3);
 old.preparedProfiles={2};frames.profiles={0,1,1,1};
 assert(previousAnimationProfile(1,old,19,frames)==2);
 frames.profiles[2]=2;
 assert(previousAnimationProfile(1,old,19,frames)==1);
 sharedSkins.clear();
}
static void animationFrameTrial(){
 auto& tracker=T();
 sharedSkins.assign(3,SharedSkin{});
 auto spec=std::make_shared<ms::AnimationSpec>();
 spec->sequenced=true;spec->frames.resize(2);spec->sequence={0,1};spec->loop=0;
 skinAnimations={{spec,{{1},{2}}}};
 tracker.skinMods={"Still","Animated","Animated"};tracker.setSkinReplacement(true,true,tracker.skinMods);
 TintDevice dev;dev.skin.profiles.resize(sharedSkins.size());dev.skin.profiles[1].ready=true;
 selectSkinFrames(nullptr);
 assert(tracker.skinFrame(2)==1);
 dev.renderFrame=1;selectSkinFrames(&dev,true);
 dev.renderFrame=2;selectSkinFrames(&dev,true);
 assert(tracker.skinFrame(1)==1&&dev.frameDemand.count(2));
 dev.skin.profiles[2].ready=true;
 dev.upload.images.resize(1);sharedSkins[2].images={0};
 dev.renderFrame=3;selectSkinFrames(&dev,true);
 const uintptr_t recording=0x1090;
 assert(tracker.recordingSkinFrames(recording)->resolve(1)==1);
 dev.upload.images[0].view=fake<VkImageView>(0x1091);
 dev.renderFrame=4;selectSkinFrames(&dev,true);
 assert(tracker.skinFrame(0)==0&&tracker.skinFrame(1)==2&&tracker.skinFrame(2)==2);
 assert(tracker.recordingSkinFrames(recording)->resolve(1)==1);
 tracker.beginCommands(recording);
 assert(tracker.recordingSkinFrames(recording)->resolve(1)==2);
 selectSkinFrames(&dev); // Re-publishing an unrelated pack preserves the playback position.
 assert(tracker.skinFrame(1)==2);
 dev.renderFrame=5;selectSkinFrames(&dev,true);
 assert(tracker.skinFrame(1)==1);
 // A package with INI frame signatures follows Present instead of the legacy sequence.
 auto logic=std::make_shared<ms::LogicSpec>();
 logic->files.push_back({"","",R"ini(
[Constants]
global $frame = 0
[Present]
$frame = 1
[TextureOverrideBody]
hash = 10
handling = skip
ib = ResourceMesh
if $frame == 0
drawindexed = 3, 0, 0
else
drawindexed = 3, 3, 0
endif
[ResourceMesh]
)ini"});
 logic->passes={{"Body",{{"ib",0x10}},{"ib"},{}}};
 logic->parts["Body"]={{"ib","Body","ib"}};
 logic->resources["resourcemesh"]="mesh";
 logic->choices={{{"Body","kind=drawindexed;count=3;start=0;base=0;ib=mesh;|"}},
                 {{"Body","kind=drawindexed;count=3;start=3;base=0;ib=mesh;|"}}};
 for(auto profile:{1,2}){sharedSkins[profile].logic=logic;sharedSkins[profile].animated=true;}
 auto& driver=dev.logic.try_emplace(logic.get(),logic,"",nullptr,ms::LogicDriver::Source::Replay).first->second.driver;
 assert(driver.frame()==0);
 dev.skin.profiles[2].ready=false;
 driver.present(1.0);driver.reselect(false);
 assert(driver.frame()==1);
 selectSkinFrames(&dev,true);
 assert(tracker.skinFrame(1)==1);
 dev.skin.profiles[2].ready=true;
 selectSkinFrames(&dev,true);
 assert(tracker.skinFrame(1)==2);
 // The selected GPU frame owns both the geometry decision and its effect working set.
 dev.logic.clear();dev.animationClocks.clear();
 spec->liveEffects=true;
 spec->frames[0].state={{"$frame",0}};spec->frames[1].state={{"$frame",1}};
 sharedSkins[1].frameState=spec->frames[0].state;
 sharedSkins[2].frameState=spec->frames[1].state;
 sharedSkins[2].frameEffectImages={1};
 sharedSkins[2].logicPasses.resize(1);
 sharedSkins[2].logicPasses[0].convertedLayers.emplace("layer",SharedSkinDraw{{0,3},{},{2,~0u,~0u}});
 sharedImages.resize(3);dev.upload.images.resize(3);
 auto& live=dev.logic.try_emplace(logic.get(),logic,"",nullptr,ms::LogicDriver::Source::VulkanModel).first->second.driver;
 assert(liveLogic(sharedSkins[1])&&live.value("$frame")==0);
 live.present(2.0);selectSkinFrames(&dev,true);
 assert(live.value("$frame")==1&&tracker.skinFrame(1)==1);
 const auto verifyFrame=[&](unsigned profile,uint32_t first){
  migoto::DrawUndo undo;ms::LogicDriver::FrameScope pin;
  assert(live.pinFrame(*sharedSkins[profile].frameState,undo,pin));
  migoto::DrawInfo draw;draw.live=true;draw.bindings["ib"]=migoto::Ref::game(0x10);draw.checks={"ib"};
  const auto selected=live.drawLive("Body",draw,&undo);
  assert(selected.packed==1&&selected.signature.find("start="+std::to_string(first)+";")!=std::string::npos);
  undo.commit();
 };
 verifyFrame(1,0);
 assert(live.value("$frame")==1);
 dev.upload.images[1].view=fake<VkImageView>(0x1092);
 selectSkinFrames(&dev,true);
 assert(tracker.skinFrame(1)==1); // The matching mask alone does not make its layer material ready.
 dev.upload.images[2].view=fake<VkImageView>(0x1093);
 sharedSkins[2].frameEffectsMissing=true;
 selectSkinFrames(&dev,true);
 assert(tracker.skinFrame(1)==1);
 sharedSkins[2].frameEffectsMissing=false;
 selectSkinFrames(&dev,true);
 assert(tracker.skinFrame(1)==2);
 verifyFrame(2,3);
 assert(live.value("$frame")==1);
 skinAnimations.clear();selectSkinFrames(&dev);
 assert(tracker.skinFrame(2)==2&&dev.animationClocks.empty());
 std::cout<<"Vulkan animation: PASS (Present frame selection, pinned draws, mask and layer readiness, stable republish)\n";
}
static void sharedBundleIniTrial(){
 using namespace ms;
 // A texture package can run Present first. Its sibling's packed material ABI
 // must be available when the shared INI is parsed, not after the first draw.
 {
  Catalog package;
  const std::string source=R"ini([TextureOverridePart]
hash = 1234abba
Resource\Shared\Albedo = ref ResourcePaint
run = CommandList\Shared\Apply
drawindexed = 3,0,0
[ResourcePaint]
filename = paint.dds
)ini";
  auto mesh=std::make_shared<LogicSpec>();
  mesh->files={{"parts.ini","logic/0.ini",source}};
  mesh->materialCalls["commandlist\\shared\\apply"]["mat-diffuse"]="resource\\shared\\albedo";
  auto& skin=package.skins.emplace_back();
  skin.logic=mesh;skin.bundleSession="mixed";
  auto& texture=package.textures.emplace_back();
  texture.bundleSession="mixed";texture.original.emplace();
  texture.original->files.push_back({"parts.ini",source});
  prepareBundleMaterials(package,"mixed");
  for(bool textureFirst:{false,true}){
   TintDevice test;
   TintDevice::TextureLogic layer;
   if(textureFirst)syncTextureLogic(test,layer,texture,0,true);
   auto& driver=skinLogicFor(test,skin).driver;
   if(!textureFirst)syncTextureLogic(test,layer,texture,0,true);
   assert(&driver.core()==&layer.engine());
   migoto::DrawInfo draw;draw.live=true;draw.packedMaterials=true;
   draw.bindings["ib"]=migoto::Ref::game(0x1234abba);draw.checks={"ib"};
   const auto result=driver.core().draw(draw);
   assert(!result.unsupported&&result.draws.size()==1);
   assert(result.draws.front().bindings.at("mat-diffuse").kind==migoto::Ref::Mod);
  }
 }
 TintDevice device;
 SharedSkin a,b;
 a.bundleSession=b.bundleSession="same-archive";
 auto first=std::make_shared<LogicSpec>(),second=std::make_shared<LogicSpec>();
 const std::string main="Mods\\Archive\\one.ini",other="Mods\\Archive\\two.ini";
 first->mainNs=main;second->mainNs=other;
 const std::string input=R"ini(
[Constants]
global persist $choice = 0
[Present]
$choice = $choice + 1
)ini";
 first->files={{main,"logic/0.ini",input},{other,"logic/1.ini","[Constants]\nglobal $counter = 0\n"}};
 second->files=first->files;
 a.logic=first;b.logic=second;
 auto& early=skinLogicFor(device,a);
 early.driver.present(0);
 auto& sibling=skinLogicFor(device,b);
 assert(&early.driver.core()==&sibling.driver.core());
 assert(sibling.driver.core().privateGlobal("$choice",main)->value==1);
 assert(sibling.driver.core().privateGlobal("$counter",other)->value==0);
 TextureProgram companion;
 companion.original.emplace();companion.bundleSession=a.bundleSession;
 TintDevice::TextureLogic mixed;
 syncTextureLogic(device,mixed,companion,0,true);
 assert(&mixed.engine()==&early.driver.core());
 early.driver.present(1);
 assert(mixed.engine().privateGlobal("$choice",main)->value==2);
 // Separate packages can register identical game hashes. Only the branch
 // selected by the shared INI can feed a newly recorded command buffer.
 const auto previousActive=std::atomic_load(&T().activeSkins);
 const auto previousFrames=std::atomic_load(&T().skinFrames);
 auto previousSkins=std::move(sharedSkins);
 first->geometrySelector=LogicSpec::Selector{"$\\mods\\archive\\one.ini\\choice",2};
 second->geometrySelector=LogicSpec::Selector{first->geometrySelector->variable,3};
 sharedSkins={a,b};guardedSkins={0,1};
 std::atomic_store(&T().activeSkins,std::make_shared<const Profiles>(Profiles{0,1}));
 selectSkinFrames(nullptr);
 const uintptr_t cb=0x8f230;
 auto frames=T().recordingSkinFrames(cb);
 assert(!frames->allows(0)&&!frames->allows(1));
 assert(selectedSkinUploads({0,1}).empty());
 T().beginCommands(cb);
 selectSkinFrames(&device,true);
 frames=T().recordingSkinFrames(cb);
 assert(frames->allows(0)&&!frames->allows(1));
 assert(selectedSkinUploads({0,1,2})==Profiles{0});
 early.driver.present(2);
 selectSkinFrames(&device,true);
 assert(T().recordingSkinFrames(cb)==frames);
 T().beginCommands(cb);
 frames=T().recordingSkinFrames(cb);
 assert(!frames->allows(0)&&frames->allows(1));
 assert(selectedSkinUploads({0,1,2})==Profiles{1});
 early.driver.present(3);
 selectSkinFrames(&device,true);
 T().beginCommands(cb);
 frames=T().recordingSkinFrames(cb);
 assert(!frames->allows(0)&&!frames->allows(1));
 T().beginCommands(cb);
 guardedSkins.clear();sharedSkins=std::move(previousSkins);
 std::atomic_store(&T().activeSkins,previousActive);
 std::atomic_store(&T().skinFrames,previousFrames);


 SharedSkin identified;
 identified.requireInputEvidence=true;
 identified.pcSkinInputs=std::make_pair(0x12345678u,0x34567890u);
 identified.iniDraws.resize(1);
 identified.mesh->requiredBones=4;
 SkinSource live;live.bones=4;live.vertices=10;
 live.restIdentity.hash=0x12345678u;live.blendIdentity.hash=0x34567890u;
 assert(skinFits(identified,live,0));
 live.blendIdentity.hash=0x34567891u;
 assert(!skinFits(identified,live,0));
 assert(T().skinMisses[unsigned(vkcap::SkinMiss::InputEvidence)].load()>0);
 identified.mesh->pcMatrixView=4;
 live.inputCatalog=T().registryVersion;live.verifiedInputs={0};
 assert(!skinFits(identified,live,0));
 live.blendIdentity.hash=identified.pcSkinInputs->second;
 assert(skinFits(identified,live,0));
 live.bones=5;assert(!skinFits(identified,live,0));
 assert(T().skinMisses[unsigned(vkcap::SkinMiss::PaletteLayout)].load()>0);
 std::cout<<"Vulkan package scope: PASS (shared raw INI across geometry and textures, native skin evidence gate)\n";
}
#endif
static void islandWindowTrial(){
 assert(ms::levelOf("vulkan-install-diag")==ms::Level::Debug);
 assert(ms::levelOf("vulkan-capture-disabled")==ms::Level::Warning);
 constexpr uintptr_t base=0x40000000,reach=1u<<27;
 IslandWindow both;both.intersect(base,base+reach-4,0);both.intersect(base+64,base+64-reach,32);
 uint32_t word;
 for(auto address:{both.low,both.high}){
  assert(bTo(base,address,word)&&bTo(address+16,base+reach-4,word));
  assert(bTo(base+64,address+32,word)&&bTo(address+48,base+64-reach,word));
 }
 assert(!bTo(both.low-4+16,base+reach-4,word)&&!bTo(both.high+4+48,base+64-reach,word));
 for(size_t page:{4096u,16384u}){
  // Only two one-page gaps, neither on the old 2 MiB grid. Lose the first to another mapping.
  std::ostringstream data;data<<std::hex<<base<<"-"<<base+page<<" r-xp\n"
   <<base+2*page<<"-"<<base+5*page<<" r--p\n"<<base+6*page<<"-"<<base+8*page<<" rw-p\n";
  std::istringstream maps(data.str());std::vector<uintptr_t> visited;
  WindowStats found;
  assert(visitIslandGaps(maps,base,base+7*page,page,found,[&](uintptr_t hint){visited.push_back(hint);return hint==base+5*page;}));
  assert((visited==std::vector<uintptr_t>{base+page,base+5*page}));
  assert(found.gaps==2&&found.largestPages==1&&found.parsed==3);
  std::istringstream full("40000000-40100000 r-xp 00000000 00:00 0 /system/lib64/example.so\n");
  InstallTrace t;t.pageSize=page;t.windowPages=8;t.stage="page-allocation";
  assert(!visitIslandGaps(full,base,base+7*page,page,t.window,[](uintptr_t){assert(false);return false;},true));
  t.probe.attempts=128;t.probe.above=128;
  const auto line=t.describe();
  assert(line.find("maps=ok parsed=1 malformed=0 gaps=0")!=line.npos);
  assert(line.find("complete=1 free_pages=0 mapped_pages=8")!=line.npos);
  assert(line.find("scan[attempts=0")!=line.npos&&line.find("probe[attempts=128 below=0 above=128 null=0 failed=0]")!=line.npos);
  assert(line.find("errno")==line.npos&&line.find("40000000")==line.npos);
  InstallTrace tail;tail.pageSize=page;
  std::istringstream partial("invalid\n40000000-40001000 r-xp 00000000 00:00 0 /private/path\n");
  assert(!visitIslandGaps(partial,base,base+7*page,page,tail.window,[&](uintptr_t){
   ++tail.scan.attempts;tail.scan.failure(ENOMEM);return false;
  },true));
  assert(tail.window.gaps==1&&tail.window.largestPages==7&&tail.window.malformed==1);
  const auto failure=tail.describe();
  assert(failure.find("maps=partial")!=failure.npos&&failure.find("/private")==failure.npos);
  assert(failure.find("failed=1 last_errno="+std::to_string(ENOMEM))!=failure.npos);
  for(bool broken:{false,true}){
   WindowStats unread;std::istringstream empty;
   if(broken)empty.setstate(std::ios::badbit);
   unsigned tries=0;
   assert(!visitIslandGaps(empty,base,base+7*page,page,unread,[&](uintptr_t){++tries;return false;}));
   assert(tries==1&&unread.gaps==0&&std::string(unread.mapsState)==(broken?"read-failed":"empty"));
  }
  // The real search succeeds at the first gap. The debug snapshot must
  // still cover the later mappings and gaps, clipped on both sides.
  std::ostringstream rows;
  auto row=[&](uintptr_t begin,uintptr_t end,const char* mode,const char* path){
   rows<<std::hex<<begin<<"-"<<end<<" "<<mode<<" 00000000 00:00 0   "<<path<<"\n";
  };
  row(base-page,base+page,"r-xp","/apex/example.so");
  row(base+2*page,base+4*page,"r-xp","/vendor/lib64/example.so");
  row(base+4*page,base+7*page,"---p","[anon:reserved]");
  row(base+7*page,base+8*page,"rw-s","/dev/mali0");
  row(base+8*page,base+9*page,"rw-s","/dev/kgsl-3d0");
  row(base+9*page,base+10*page,"rw-p","");
  row(base+13*page,base+18*page,"r--p","/data/private app.apk");
  std::istringstream snapshot(rows.str()),allocation(rows.str());
  InstallTrace success;success.pageSize=page;success.windowPages=16;
  auto& usage=success.window;
  assert(!visitIslandGaps(snapshot,base,base+15*page,page,usage,[](uintptr_t){return false;},true));
  WindowStats search;
  assert(visitIslandGaps(allocation,base,base+15*page,page,search,[&](uintptr_t hint){
   ++success.scan.attempts;return hint==base+page;
  }));
  assert(search.parsed==2&&success.scan.attempts==1&&usage.parsed==7);
  assert(usage.gaps==2&&usage.freePages==4&&usage.largestPages==3);
  assert(usage.system==1&&usage.vendor==2&&usage.anon==4&&usage.gpu==2&&usage.other==3&&usage.noAccess==3);
  const auto summary=success.describe(true);
  assert(summary.find("stage=ready ")==0&&summary.find("result=success")!=summary.npos);
  assert(summary.find("complete=1 free_pages=4 mapped_pages=12")!=summary.npos);
  assert(summary.find("private")==summary.npos&&summary.find("example.so")==summary.npos);
  assert(failure.find("complete=0")!=failure.npos);
 }
}
static void earlyPageTrial(uint32_t* code){
 InstallTrace t;t.debug=true;std::string note;
 PageReservation unsupported;
 unsupported.reserve(code+128,code+64,true);
 assert(!unsupported.page&&std::string(unsupported.outcome)=="unsupported");
 assert(!unsupported.take(code+128,code+64,note,t));
 assert(t.describe().find("reservation=unsupported")!=std::string::npos);
 PageReservation changed;
 changed.reserve(code,code+64,true);
 assert(changed.page&&patches==0);
 const uint32_t saved=code[64];
 ++code[64]; // still valid shape, different target
 assert(!changed.take(code,code+64,note,t)&&!changed.page);
 assert(std::string(t.reservation)=="changed"&&patches==0);
 code[64]=saved;
 PageReservation early;
 early.reserve(code,code+64,true);
 auto* reserved=early.page;
 assert(reserved&&patches==0&&reserved[0]==0);
 assert(early.take(code,code+64,note,t)==reserved&&!early.page);
 assert(t.describe().find("reservation=reused")!=std::string::npos);
 assert(t.pageSize==sysconf(_SC_PAGESIZE)&&t.scan.attempts>0&&t.probe.attempts==0);
 assert(!early.take(code,code+64,note,t));
 assert(munmap(reserved,size_t(t.pageSize))==0);
 std::cout<<"Vulkan early reservation: PASS (no writes, unsupported layout, changed target, single ownership)\n";
}
#if defined(__aarch64__)
using TestLookup=uintptr_t(*)(uintptr_t,uintptr_t);
static TestLookup originalLookup;
static uintptr_t framedLookup(uintptr_t a,uintptr_t b){return originalLookup(a,b)+7;}
#endif
static void framedLookupTrial(const std::vector<uint32_t>& frame,size_t call,const std::string& layout){
 const size_t page=size_t(sysconf(_SC_PAGESIZE));
 auto* code=static_cast<uint32_t*>(mmap(nullptr,page*2,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0));
 assert(code!=MAP_FAILED);
 // A compiler frame with one call and no other work. Both functions here
 // share our private test implementation of "return a+b", in opposite directions.
 assert(frame.size()<=8&&call<frame.size());
 std::copy(frame.begin(),frame.end(),code);
 code[8]=0x8b010000u;code[9]=0xd65f03c0u;
 std::copy(frame.begin(),frame.end(),code+16);code[16+call]=0x94000000u|(0x03ffffffu&uint32_t(8-16-int(call)));
 const auto targetAddress=reinterpret_cast<uintptr_t>(code+8);
 const LoaderEntry gi(code),gd(code+16);
 assert(gi.framed&&gd.framed&&gi.target==targetAddress&&gd.target==targetAddress);
 assert(gi.site==reinterpret_cast<uintptr_t>(code+call)&&gd.site==reinterpret_cast<uintptr_t>(code+16+call));
 assert(gi.count==frame.size()&&gd.count==frame.size());
 for(size_t i=0;i<frame.size();++i){
  const uint32_t before=code[i];
  code[i]=i==call?frame[i]&0x7fffffffu:0xd503201fu;
  assert(!LoaderEntry(code).site);
  code[i]=before;
 }
 code[call]=0x94000000u;assert(!LoaderEntry(code).site);
 code[call]+=uint32_t(frame.size()-1-call);assert(!LoaderEntry(code).site); // target inside epilogue
 code[call]=frame[call];
 assert(mprotect(code+page/4,page,PROT_NONE)==0);
 for(size_t n=1;n<frame.size();n++){
  auto* edge=code+page/4-n;
  std::copy_n(frame.begin(),n,edge);
  assert(!LoaderEntry(edge).site);
 }
 if(frame[0]==0xd503233fu){
  // A signature cannot be paired with an unsigned RET or B-key authentication.
  for(uint32_t invalid:{0xd65f03c0u,0xd50323ffu,0xd65f0fffu}){
   code[5]=invalid;assert(!LoaderEntry(code).site);
  }
  code[5]=frame[5];
  auto* edge=code+page/4-6;
  edge[5]=0xd65f0bffu; // RETAA fits exactly at the page boundary
  assert(LoaderEntry(edge).site&&LoaderEntry(edge).count==6);
  edge[0]=0xd503237fu;assert(!LoaderEntry(edge).site);
  edge[5]=0xd65f0fffu;assert(LoaderEntry(edge).site);
 }
 InstallTrace trace;trace.debug=true;std::string why;
 PageReservation stale;stale.reserve(code,code+16,true);assert(stale.page);
 const size_t changed=call==2?call:frame.size()-1;
 ++code[changed];
 assert(!stale.take(code,code+16,why,trace)&&std::string(trace.reservation)=="changed");
 code[changed]=frame[changed];
 PageReservation early;early.reserve(code,code+16,true);
 auto* island=early.take(code,code+16,why,trace);assert(island);
 assert(trace.describe().find("gipa_layout="+layout+" gdpa_layout="+layout)!=std::string::npos);
 Redirect a,b;
#if defined(__aarch64__)
 void* replacement=reinterpret_cast<void*>(&framedLookup);
#else
 int dummy=0;void* replacement=&dummy;
#endif
 assert(prepare(gi,replacement,island,a,why)&&prepare(gd,replacement,island+8,b,why));
 assert((a.jump&0xfc000000u)==0x94000000u&&target(a.jump,gi.site)==reinterpret_cast<uintptr_t>(island));
 assert((b.jump&0xfc000000u)==0x94000000u&&target(b.jump,gd.site)==reinterpret_cast<uintptr_t>(island+8));
 assert(isB(island[4])&&target(island[4],reinterpret_cast<uintptr_t>(island+4))==targetAddress);
 assert(isB(island[12])&&target(island[12],reinterpret_cast<uintptr_t>(island+12))==targetAddress);
 const int prior=patches;bool published=false;
 code[16+frame.size()-1]=0;
 assert(!patch(island,{&a,&b},why,trace,[&](){published=true;}));
 assert(patches==prior&&!published&&code[call]==frame[call]);
 code[16+frame.size()-1]=frame.back();
 assert(patch(island,{&a,&b},why,trace,[&](){assert(patches==prior);published=true;}));
 assert(published&&patches==prior+2);
 for(size_t i=0;i<frame.size();++i)if(i!=call)assert(code[i]==frame[i]&&code[16+i]==frame[i]);
#if defined(__aarch64__)
 assert(mprotect(code,page,PROT_READ|PROT_EXEC)==0);
 __builtin___clear_cache(reinterpret_cast<char*>(code),reinterpret_cast<char*>(code)+page);
 for(auto* redirect:{&a,&b}){
  originalLookup=reinterpret_cast<TestLookup>(redirect->original);
  auto lookup=reinterpret_cast<TestLookup>(redirect->entry.address);
  for(uintptr_t i=0;i<1024;i++)assert(lookup(i,3*i)==4*i+7);
 }
 std::cout<<"Vulkan ARM64 framed calls: PASS ("<<layout<<", 2048 calls, arguments and return values)\n";
#endif
 assert(munmap(island,page)==0&&munmap(code,page*2)==0);
 std::cout<<"Vulkan framed lookups: PASS (signed targets, balanced frame, truncated entry and stale reservation)\n";
}
int main(){
 const size_t page=size_t(sysconf(_SC_PAGESIZE));auto* code=static_cast<uint32_t*>(mmap(nullptr,page*4,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0));assert(code!=MAP_FAILED);
 // bti c; b +0x1000 (the loader's internal function, reached only by this direct branch); a plain "b" stub next to it.
 code[0]=0xD503245Fu;code[1]=0x14000000u|(0x1000/4);uintptr_t stub=reinterpret_cast<uintptr_t>(code),internal=stub+4+0x1000;
 code[64]=0x14000000u|8;uintptr_t plain=reinterpret_cast<uintptr_t>(code+64);
 earlyPageTrial(code);
 const LoaderEntry gi(code),gd(code+64);
 islandWindowTrial();InstallTrace trace;trace.debug=true;std::string why;uint32_t* island=islandNear(gi,gd,why,trace);assert(island);int hook=0,hook2=0;Redirect a,b;
 assert(trace.pageSize==long(page)&&trace.windowPages>0&&trace.scan.attempts+trace.probe.attempts>0);
 assert(prepare(gi,&hook,island,a,why)&&prepare(gd,&hook2,island+8,b,why)&&patches==0&&code[1]==(0x14000000u|(0x1000/4)));   // nothing in the stubs yet
 assert(patch(island,{&a,&b},why,trace)&&patches==2&&a.original==island+4&&b.original==island+12);
 assert(code[0]==0xD503245Fu&&(code[1]&0xFC000000u)==0x14000000u&&target(code[1],stub+4)==reinterpret_cast<uintptr_t>(island));   // landing pad kept, b -> island
 uint64_t h;std::memcpy(&h,island+2,8);assert(island[0]==0x58000051u&&island[1]==0xD61F0220u&&h==reinterpret_cast<uint64_t>(&hook));   // ldr x17,#8; br x17; .quad hook
 assert((island[4]&0xFC000000u)==0x14000000u&&target(island[4],reinterpret_cast<uintptr_t>(island+4))==internal);   // the original: b internal
 assert(a.what.find("入口 d503245f 14000400")==0&&a.what.find("+4 处的 b")!=std::string::npos);
 assert(target(code[64],plain)==reinterpret_cast<uintptr_t>(island+8)&&target(island[12],reinterpret_cast<uintptr_t>(island+12))==plain+32&&b.what.find("+0 处的 b")!=std::string::npos);
 // Anything else is refused and left as it was.
 code[128]=0xA9BF7BFDu;code[129]=0x910003FDu;Redirect c;assert(!prepare(LoaderEntry(code+128),&hook,island+16,c,why)&&why.find("a9bf7bfd 910003fd")!=why.npos&&code[128]==0xA9BF7BFDu);
 std::cout<<"Vulkan stub redirect: PASS (landing pad kept, direct b to our page and back, both ready before writing, other shapes refused)\n";
 code[1]=gi.words[1];code[64]=gd.words[0];
 InstallTrace failed;failPatchAt=patches+1;
 assert(!patch(island,{&a,&b},why,failed));
 assert(failed.describe()=="stage=patch gipa=patched gdpa=failed patch_rc=-7 result=failure");
 failPatchAt=-1;
 framedLookupTrial({0xa9bf7bfdu,0x910003fdu,0x94000006u,0xa8c17bfdu,0xd65f03c0u},2,"frame-bl");
 // PACIASP with AUTIASP, and a BTI-prefixed PACIBSP with AUTIBSP.
 framedLookupTrial({0xd503233fu,0xa9bf7bfdu,0x910003fdu,0x94000005u,0xa8c17bfdu,0xd50323bfu,0xd65f03c0u},3,"paciasp-frame-bl");
 framedLookupTrial({0xd503245fu,0xd503237fu,0xa9bf7bfdu,0x910003fdu,0x94000004u,0xa8c17bfdu,0xd50323ffu,0xd65f03c0u},4,"pacibsp-frame-bl");
 std::cout<<"Vulkan install diagnostics: PASS (log levels, gap scan, fallback, errno, partial failure)\n";
#ifdef GIBOX_VK_TINT
#ifdef GIBOX_VK_SPIRV_VALIDATION
 proceduralPanelTrial();imageArgumentTrial();publicShaderProofTrial();vertexRegexModuleTrial();pointProbeVertexTrial();
 materialCutoutTrial();
#endif
 blendOrderTrial();
 texFxOutlineLayerTrial();
 texFxCompositionRecordingTrial();
 texFxTransparencySpanTrial();
 shaderCaptureTrial();
 diffuseAliasTrial();
 companionHideTrial();
 livePixelBindingTrial();
 attachmentFallbackTrial();
 attachmentTargetTrial();
 attachmentPreservationTrial();
 temporaryDepthSampleTrial();
 deferredLightingRouteTrial();
 deferredReplayStateTrial();
 temporaryAttachmentFormatTrial();
 shaderViewportTrial();
 packedInputReferenceTrial();
 packedInstanceTrial();
 packedComputeTrial();
 packedResourceRowsTrial();
 indirectRecordingTrial();
 recordedStoreTrial();
 texFxLifecycleTrial();
 reflectedMaterialTrial();
 defaultLibraryPackTrial();
 publicRuntimeTrial();
 publicObservationTrial();
 pcRouteTrial();
 vertexLayoutTrial();
 descriptorSets2Trial();
 tintTrial();
 ordinaryTextureTrial();
 registryReloadTrial();
 partialTextureTrial();
 descriptorPressureTrial();gpuLifetimeTrial();
 earlySkinTrial();
 renderKeyTrial();
 skinWorkTrial();
 skinDescriptorRangesTrial();
 skinBranchTrial();
 skinMorphTrial();
 skinGateArgumentsTrial();
 immutableIniParamsTrial();
 selectedSkinVerticesTrial();
 skinSubmissionTrial();
 startupTextureBudgetTrial();
 sharedAnimationTrial();
 animationFrameTrial();
 sharedBundleIniTrial();
 presentLayerTrial();
 temporaryGroupBudgetTrial();
 publicUniformTrial();publicMaskTrial();publicResourcesTrial();
 publicRegionTrial();
#endif
}
