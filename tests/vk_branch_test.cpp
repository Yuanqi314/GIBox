#include <array>
#include <cstdlib>
#include <cstdio>
#include <cstdint>
extern "C" int DobbyCodePatch(void*,uint8_t*,uint32_t){return -1;}
#include "vk_hook.cpp"
#include <iostream>
#include <cassert>
// Exercise EndRenderPass -> real compute -> LOAD with depth at attachment 1.
// Verify the resumed pass doesn't clear either attachment at finalization.
struct ResumeTrial {
 VkImage images[2]{};
 VkDeviceMemory memory[2]{};
 VkImageView views[2]{};
 VkRenderPass initial{};
 VkFramebuffer framebuffer{};
 std::shared_ptr<ResumedPass> resumed=std::make_shared<ResumedPass>();
 SkinBuffer readback{};
 void* bytes=nullptr;
 VkImage layer{};
 VkImageView layerView{};
 VkDeviceMemory layerMemory{};
 std::unique_ptr<TintDevice> screen;
 void record(VkDevice device,VkPhysicalDevice physical,const TextureUpload& upload,VkCommandBuffer cb,VkPipeline pipeline,uint32_t groups){
  constexpr VkFormat formats[]={VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_D32_SFLOAT};
  constexpr VkImageAspectFlags aspects[]={VK_IMAGE_ASPECT_COLOR_BIT,VK_IMAGE_ASPECT_DEPTH_BIT};
  VkAttachmentDescription attachments[2]{};
  for(unsigned i=0;i<2;i++){
   const VkImageUsageFlags use=i?VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT:VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
   const VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,nullptr,0,VK_IMAGE_TYPE_2D,formats[i],
    {4,4,1},1,1,VK_SAMPLE_COUNT_1_BIT,VK_IMAGE_TILING_OPTIMAL,use|VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
    VK_SHARING_MODE_EXCLUSIVE,0,nullptr,VK_IMAGE_LAYOUT_UNDEFINED};
   assert(vkCreateImage(device,&ci,nullptr,&images[i])==VK_SUCCESS);
   VkMemoryRequirements req{};vkGetImageMemoryRequirements(device,images[i],&req);
   const VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,nullptr,req.size,uint32_t(__builtin_ctz(req.memoryTypeBits))};
   assert(vkAllocateMemory(device,&ai,nullptr,&memory[i])==VK_SUCCESS);
   assert(vkBindImageMemory(device,images[i],memory[i],0)==VK_SUCCESS);
   const VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,nullptr,0,images[i],VK_IMAGE_VIEW_TYPE_2D,formats[i],{},{aspects[i],0,1,0,1}};
   assert(vkCreateImageView(device,&vi,nullptr,&views[i])==VK_SUCCESS);
   attachments[i]={0,formats[i],VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_STORE,
    VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_GENERAL};
  }
  VkAttachmentReference color{0,VK_IMAGE_LAYOUT_GENERAL},depth{1,VK_IMAGE_LAYOUT_GENERAL};
  VkSubpassDescription sub{};sub.colorAttachmentCount=1;sub.pColorAttachments=&color;sub.pDepthStencilAttachment=&depth;
  const VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,nullptr,0,2,attachments,1,&sub,0,nullptr};
  assert(vkCreateRenderPass(device,&info,nullptr,&initial)==VK_SUCCESS);
  for(auto& a:attachments){a.initialLayout=a.finalLayout;a.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;}
  assert(vkCreateRenderPass(device,&info,nullptr,&resumed->handle)==VK_SUCCESS);
  resumed->clearSlots.resize(info.attachmentCount);
  const VkFramebufferCreateInfo frame{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,nullptr,0,initial,2,views,4,4,1};
  assert(vkCreateFramebuffer(device,&frame,nullptr,&framebuffer)==VK_SUCCESS);
  VkClearValue clear[2]{};clear[0].color.float32[0]=1;clear[1].depthStencil.depth=0.75f;
  const VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,initial,framebuffer,{{0,0},{4,4}},2,clear};
  // The auxiliary color target intentionally has a different aspect and
  // extent from the parent. Check real writes at the far edge, plus LOAD
  // preservation of both parent attachments after the round trip.
  screen=std::make_unique<TintDevice>();
  auto& dev=*screen;
  dev.shaders.physical=physical;
  dev.targets.pass(initial,info);
  dev.targets.framebuffer(framebuffer,frame);
  const auto rec=dev.targets.begin(begin,VK_SUBPASS_CONTENTS_INLINE);
  migoto::ResourceDef def;
  def.values={{"type","Texture2D"},{"width","7"},{"height","3"},{"format","DXGI_FORMAT_R16G16B16A16_FLOAT"},
              {"mode","mono"},{"bind_flags","render_target shader_resource"}};
  const auto spec=fixedColorSpec(def);
  assert(spec&&spec->size.width==7&&spec->size.height==3&&spec->format==VK_FORMAT_R16G16B16A16_SFLOAT);
  const VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,nullptr,0,VK_IMAGE_TYPE_2D,spec->format,
   {7,3,1},1,1,spec->samples,VK_IMAGE_TILING_OPTIMAL,spec->usage|VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
   VK_SHARING_MODE_EXCLUSIVE,0,nullptr,VK_IMAGE_LAYOUT_UNDEFINED};
  assert(vkCreateImage(device,&ci,nullptr,&layer)==VK_SUCCESS);
  VkMemoryRequirements req{};vkGetImageMemoryRequirements(device,layer,&req);
  const VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,nullptr,req.size,uint32_t(__builtin_ctz(req.memoryTypeBits))};
  assert(vkAllocateMemory(device,&alloc,nullptr,&layerMemory)==VK_SUCCESS&&vkBindImageMemory(device,layer,layerMemory,0)==VK_SUCCESS);
  const VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,nullptr,0,layer,spec->type,spec->format,{},spec->range};
  assert(vkCreateImageView(device,&vi,nullptr,&layerView)==VK_SUCCESS);
  dev.targets.image(layer,ci);dev.targets.view(layerView,vi);
  auto ref=migoto::Ref::attached({gpuHandle(layerView),dev.targets.views.at(layerView).generation});
  ref.attachmentLease=std::make_shared<int>(1);
  dev.temporaryImageLeases[layerView]=ref.attachmentLease;
  auto request=[&]{return presentLayerFramebuffer(dev,rec,ref);};
  assert(!request().pass);
  serviceResumedPasses(device,dev);
  const auto output=request();
  assert(output.pass&&output.pass->independent&&output.pass->independent->layout.standaloneExtent[0]==7);
  assert(request().pass==output.pass&&dev.outputFramebufferRequests.empty());
  const VkImageMemoryBarrier init{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,0,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
   VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_GENERAL,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,layer,spec->range};
  vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,0,0,nullptr,0,nullptr,1,&init);
  vkCmdBeginRenderPass(cb,&begin,VK_SUBPASS_CONTENTS_INLINE);
  TextureExecution::Dispatch job{};job.pipeline=pipeline;job.groups={groups,1,1};
  job.scope={framebuffer,begin.renderArea,resumed};
  recordComputeDispatch(cb,job,{});
  const VkRect2D area{{0,0},spec->size};
  const std::vector<TimedAttachmentOperation> ops{
   {0,0,RecordedOutputBinding{{output.pass->framebuffer,area,output.pass}}},
   {1,0,RecordedOutputBinding{job.scope}}};
  size_t next=0;
  recordAttachmentOperations(cb,ops,next,0);
  VkClearAttachment colorWrite{};colorWrite.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT;
  colorWrite.clearValue.color.float32[1]=1.0f;
  const VkClearRect rect{area,0,1};
  vkCmdClearAttachments(cb,1,&colorWrite,1,&rect);
  recordAttachmentOperations(cb,ops,next,1);
  assert(next==2);
  vkCmdEndRenderPass(cb);
  std::array<uint32_t,32+42> zero{};
  assert(makeSkinBuffer(device,upload,readback,sizeof(zero),VK_BUFFER_USAGE_TRANSFER_DST_BIT,zero.data(),VK_WHOLE_SIZE,nullptr,&bytes));
  const VkMemoryBarrier sync{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_MEMORY_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT};
  vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&sync,0,nullptr,0,nullptr);
  for(unsigned i=0;i<2;++i){
   const VkBufferImageCopy region{i*64,0,0,{aspects[i],0,0,1},{0,0,0},{4,4,1}};
   vkCmdCopyImageToBuffer(cb,images[i],VK_IMAGE_LAYOUT_GENERAL,readback.buffer,1,&region);
  }
  const VkBufferImageCopy region{128,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{0,0,0},{7,3,1}};
  vkCmdCopyImageToBuffer(cb,layer,VK_IMAGE_LAYOUT_GENERAL,readback.buffer,1,&region);
  const VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT};
  vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&host,0,nullptr,0,nullptr);
 }
 void check(VkDevice device){
  for(int i=0;i<16;i++){
   assert(static_cast<uint32_t*>(bytes)[i]==255);
   assert(static_cast<float*>(bytes)[16+i]==0.75f);
  }
  for(int i=0;i<21*4;++i)assert(static_cast<uint16_t*>(bytes)[64+i]==(i%4==1?0x3c00:0));
  forgetOutputFramebuffers(device,*screen,[](const auto&){return true;});
  screen.reset();
  vkDestroyImageView(device,layerView,nullptr);vkDestroyImage(device,layer,nullptr);vkFreeMemory(device,layerMemory,nullptr);
  std::cout<<"Vulkan fixed color layer PASS: 7x3 RGBA16F and parent 4x4 color/depth readback\n";
  vkUnmapMemory(device,readback.memory);releaseSkinBuffer(device,readback);
  vkDestroyFramebuffer(device,framebuffer,nullptr);
  vkDestroyRenderPass(device,initial,nullptr);vkDestroyRenderPass(device,resumed->handle,nullptr);
  for(unsigned i=0;i<2;i++){
   vkDestroyImageView(device,views[i],nullptr);vkDestroyImage(device,images[i],nullptr);vkFreeMemory(device,memory[i],nullptr);
  }
  std::cout<<"Vulkan compute resume PASS: color and depth preserved across LOAD\n";
 }
};
// Optional external capture, no game assets in the repository. Replay the actual
// hook and compare both GPU output streams with two independent stock dispatches.
static void pairedSkinTrial(VkDevice device,VkPhysicalDevice physical,VkQueue queue,uint32_t family,
                            const VkPhysicalDeviceProperties& props,const std::string& path){
 const auto read=[&](const std::string& name){return ms::read(path+"/"+name+".bin",16<<20);};
 const auto bytes=read("shader"),rest=read("rest"),weights=read("weights");
 const auto current=read("palette-current"),previous=read("palette-previous");
 const auto paletteBytes=std::min(current.size(),previous.size());
 const uint32_t vertices=rest.size()/40,groups=(vertices+63)/64;
 assert(vertices>128&&weights.size()==vertices*32&&paletteBytes%64==0&&bytes.size()%4==0);
 auto& state=tintState();auto& dev=state.devices[device];auto& skin=dev.skin;
 dev.shaders.physical=physical;dev.upload.queued=true;dev.upload.usedFamily=family;
 dev.skinVersion=T().skinVersion;dev.catalogVersion=T().registryVersion;
 std::copy_n(props.limits.maxComputeWorkGroupCount,3,dev.shaders.computeGroupLimit.begin());
 vkGetPhysicalDeviceMemoryProperties(physical,&dev.upload.memory);
 assert(skinLayouts(device,skin,false));
 dev.layouts[skin.storage]=skinStorage;dev.layouts[skin.uniform]=skinUniform;
 const VkDescriptorSetLayout sets[]={skin.storage,skin.uniform};
 const VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,2,sets,0,nullptr};
 VkPipelineLayout layout{};assert(tintOnCreatePipelineLayout(device,&li,nullptr,&layout)==VK_SUCCESS);
 std::vector<uint32_t> code(bytes.size()/4);std::memcpy(code.data(),bytes.data(),bytes.size());
 const VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,nullptr,0,bytes.size(),code.data()};
 VkShaderModule module{};assert(tintOnCreateShaderModule(device,&mi,nullptr,&module)==VK_SUCCESS);
 const VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_COMPUTE_BIT,module,"main",nullptr};
 const VkComputePipelineCreateInfo pi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,nullptr,0,stage,layout,{},-1};
 VkPipeline pipeline{};assert(skinOnCreateComputePipelines(device,{},1,&pi,nullptr,&pipeline)==VK_SUCCESS);
 tintOnDestroyShaderModule(device,module,nullptr);
 assert(skin.pairedBuild.valid());skin.pairedBuild.wait();
 VkCommandPool pool{};const VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,nullptr,0,family};
 assert(vkCreateCommandPool(device,&pc,nullptr,&pool)==VK_SUCCESS);dev.families[pool]=family;
 const auto offset=std::max<VkDeviceSize>({256,props.limits.minStorageBufferOffsetAlignment,props.limits.minUniformBufferOffsetAlignment});
 const auto setFor=[&](const VkDescriptorBufferInfo* views,unsigned count){
  const auto type=count==1?VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  const VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,skin.pool,1,count==1?&skin.uniform:&skin.storage};
  VkDescriptorSet set{};assert(vkAllocateDescriptorSets(device,&a,&set)==VK_SUCCESS);
  std::array<VkWriteDescriptorSet,4> writes{};
  for(unsigned i=0;i<count;++i)writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,i,0,1,type,nullptr,views+i,nullptr};
  vkUpdateDescriptorSets(device,count,writes.data(),0,nullptr);
  return set;
 };
 skin.storageAlignment=props.limits.minStorageBufferOffsetAlignment;
 for(const auto* pose:{&current,&previous})for(int extra:{-97,0,97,8192,int(vertices),49152}){
  const uint32_t total=vertices+extra;
  const auto profile=unsigned(sharedSkins.size());
  sharedSkins.emplace_back();skin.profiles.emplace_back();
  auto& part=sharedSkins.back();part.resourceVersion=profile+1;part.originalVertices=vertices;part.bones=paletteBytes/64;
  const bool split=extra==8192||extra==49152,live=extra==int(vertices);
  const bool compact=split&&(pose==&previous||extra==49152);
  if(compact){
   if(skin.compactBuild.valid())skin.compactBuild.wait();
   if(!compactSkinReady(device,dev))std::cerr<<skin.compact.reason<<"\n";
   assert(skin.compact.handle);
  }
  SkinVertices window{0,total};
  if(split){
   part.presentDrivenGeometry=true;part.iniDraws.resize(1);
   part.liveVertexBounds={{0,total,total/8,total*7/8}};
   window=skinStorageWindow(part.liveVertexBounds[0],total,skin.storageAlignment);
   assert(window.gapEnd>window.gapBegin);
  }
  auto& mesh=*part.mesh;mesh.vertices=total;mesh.requiredBones=part.bones;mesh.rest=rest;mesh.weights=weights;
  mesh.rest.resize(total*40);mesh.weights.resize(total*32);mesh.attributes.resize(total*20);mesh.indices={0,0};
  for(unsigned i=0;i<total;i++){
   if(i>=vertices){std::memcpy(mesh.rest.data()+40*i,rest.data(),40);std::memcpy(mesh.weights.data()+32*i,weights.data(),32);}
   if(i%7==0){float value=ms::f32(mesh.rest.data()+40*i)+0.5f;std::memcpy(mesh.rest.data()+40*i,&value,4);}
   if(i%17==1)std::memcpy(mesh.weights.data()+32*i,weights.data()+32*((i+1)%vertices),32);
  }
  if(live){
   // Two mutually exclusive streams. The inactive half must retain
   // its sentinel even when the selected stream starts at an odd vertex.
   auto spec=std::make_shared<ms::LogicSpec>();part.logic=spec;
   // Make the captured Position hash differ from the old package alias.
   // Selecting the wrong override would skin both halves of this buffer.
   char hash[9];
   std::snprintf(hash,sizeof(hash),"%08x",ms::vkcap::pcVertexHash(ms::vkcap::crc32c(0,rest.data(),rest.size()),uint32_t(rest.size())));
   spec->files={{"","switch.ini",std::string(R"ini(
[Constants]
global $mode = 0
[ResourceA]
[ResourceB]
[ResourceWeights]
[TextureOverrideSelect]
hash = )ini")+hash+R"ini(
if $mode
 vb0 = ResourceB
else
 vb0 = ResourceA
endif
vb1 = ResourceWeights
)ini"}};
   spec->resources={{"resourcea","file:a"},{"resourceb","file:b"},{"resourceweights","file:w"}};
   spec->passes={{"input",{{"vb0",0xabcdabcd},{"vb1",0x12345678}},{"vb0"},{}},{"part",{},{},{}}};
   spec->parts["part"]={{"position","input","vb0"},{"blend","input","vb1"}};
   part.iniDraws.resize(1);part.logicPasses.resize(1);part.liveVertexBounds={{0,total}};
   auto& route=part.logicPasses[0];route.inputPass=&spec->passes[0];route.pass=&spec->passes[1];
   part.iniDraws[0].push_back({{0,3},{},{},false,{"kind=drawindexed;position=file:a;blend=file:w;|"},{0,vertices}});
   part.iniDraws[0].push_back({{3,3},{},{},false,{"kind=drawindexed;position=file:b;blend=file:w;|"},{vertices,total}});
   indexSkinWindows(part);assert(part.inputWindows.size()==2);
   auto& logic=dev.logic.try_emplace(spec.get(),spec,"").first->second;
   logic.initialized=true;dev.singleSkinQueue=true;
   const bool second=pose==&previous;
   assert(logic.driver.set("$mode",second));
   window=skinStorageWindow(second?SkinVertices{vertices,total}:SkinVertices{0,vertices},total,skin.storageAlignment);
  }
  T().skinMods.push_back(std::to_string(profile));T().setSkinReplacement(true,true,{T().skinMods.back()});
  pcSkinProfiles.clear();pcSkinProfiles[{ms::vkcap::crc32c(0,rest.data(),rest.size()),ms::vkcap::crc32c(0,weights.data(),weights.size())}]={profile};
  std::array<SkinBuffer,12> buffers{};std::array<void*,12> host{};
  const auto make=[&](unsigned i,const void* src,size_t n,VkDeviceSize start=0){
   ms::Bytes init(n+start,0xa5);if(src)std::memcpy(init.data()+start,src,n);
   auto& b=buffers[i];const auto usage=i==4?VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT:
     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
   assert(makeSkinBuffer(device,dev.upload,b,init.size(),usage,init.data(),VK_WHOLE_SIZE,nullptr,&host[i]));
   T().created(gpuHandle(b.buffer),b.size,usage);T().bound(gpuHandle(b.buffer),gpuHandle(b.memory),0);
   T().mapped(gpuHandle(b.memory),0,b.size,host[i]);return VkDescriptorBufferInfo{b.buffer,start,n};
  };
  std::array<VkDescriptorBufferInfo,4> v{{make(0,rest.data(),rest.size(),offset),make(1,weights.data(),weights.size(),offset),
    make(2,pose->data(),paletteBytes,offset),make(3,nullptr,rest.size())}};
  const auto count=make(4,&vertices,4,offset),reference=make(5,nullptr,rest.size());
  make(6,nullptr,mesh.rest.size());
  auto& output=skin.sharedOutput[{v[3].buffer,part.resourceVersion}].buffer;
  ms::Bytes blank(mesh.rest.size(),0x5a);void* mapped{};
  assert(makeSkinBuffer(device,dev.upload,output,blank.size(),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                        blank.data(),VK_WHOLE_SIZE,nullptr,&mapped));
  const VkDescriptorSet native[]={setFor(v.data(),4),setFor(&count,1)};
  skin.sets[native[0]]={skin.pool,skinStorage,15,v};skin.sets[native[1]]={skin.pool,skinUniform,1,{count}};
  const VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
  VkCommandBuffer cb{};assert(vkAllocateCommandBuffers(device,&ai,&cb)==VK_SUCCESS);
  const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,nullptr};
  assert(vkBeginCommandBuffer(cb,&begin)==VK_SUCCESS);
  auto& cmd=state.commands.try_emplace(cb,device,TintCmd{pool}).first->second.second;
  cmd.beginFlags=begin.flags;cmd.compute=pipeline;cmd.computeLayout=layout;cmd.computeSets={native[0],native[1]};
  T().beginCommands(gpuHandle(cb));
  vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
  vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,2,native,0,nullptr);
  const auto collapsed=T().skinCompactJobs.load();
  const auto spans=T().skinPairedSplits.load(),work=T().skinModVertices.load();
  const auto fused=T().skinPairedDispatches.load(),separate=T().skinDispatches.load();
  const auto trimmed=T().skinLiveTrims.load(),saved=T().skinLiveSaved.load();
  skinOnCmdDispatch(cb,groups,1,1);
  if(live){
   assert(T().skinLiveTrims==trimmed+1&&T().skinLiveSaved==saved+total-window.count());
   const auto& produced=cmd.sharedProduced.begin()->second.coverage;
   assert(produced.covers(window)&&!produced.covers({0,total}));
  }
  if(!skin.paired.reason.empty())std::cerr<<skin.paired.reason<<"\n";
  assert(T().skinPairedDispatches==fused+1&&T().skinDispatches==separate+(split&&!compact)&&cmd.sharedProduced.size()==1);
  assert(T().skinCompactJobs==collapsed+compact&&T().skinPairedSplits==spans+(split&&!compact)&&T().skinModVertices==work+window.processed());
  auto stock=v;stock[3]=reference;const auto referenceSet=setFor(stock.data(),4);
  // Only change set 0. Set 1 and the native compute pipeline must have been restored.
  vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&referenceSet,0,nullptr);
  ResumeTrial resume;
  if(live)resume.record(device,physical,dev.upload,cb,pipeline,groups);
  else vkCmdDispatch(cb,groups,1,1);
  const auto& gpu=skin.profiles[profile];
  const VkDescriptorSet expected[]={writeSkinSet(device,skin,gpu.input,v[2],buffers[6]),gpu.count};
  assert(expected[0]&&expected[1]);
  vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,2,expected,0,nullptr);
  vkCmdDispatch(cb,(total+63)/64,1,1);
  // A Compute result covers only a nonzero-offset subset of packed Rest.
  // Compare with a separately uploaded reference, then skin again to catch
  // leakage into subsequent draws using the original immutable input.
  auto changed=mesh.rest;
  constexpr unsigned first=13,n=64;
  for(unsigned i=first;i<first+n;i++){
   float x=ms::f32(changed.data()+i*40)+2;
   std::memcpy(changed.data()+i*40,&x,4);
  }
  make(7,changed.data()+first*40,n*40);make(8,mesh.rest.data()+first*40,n*40);
  make(9,changed.data(),changed.size());make(10,nullptr,changed.size());make(11,nullptr,changed.size());
  auto expectedInputs=gpu.input;expectedInputs[Rest]=buffers[9];
  const SkinMorph morph{buffers[7].buffer,buffers[8].buffer,gpu.input[Rest].buffer,{0,first*40,n*40}};
  morph.copy(cb,false);
  const auto deform=writeSkinSet(device,skin,gpu.input,v[2],buffers[10]);
  const auto direct=writeSkinSet(device,skin,expectedInputs,v[2],buffers[11]);
  assert(deform&&direct);
  issueSkin(cb,cmd,deform,gpu.count,buffers[10],total);
  morph.copy(cb,true);
  issueSkin(cb,cmd,direct,gpu.count,buffers[11],total);
  issueSkin(cb,cmd,expected[0],gpu.count,buffers[6],total);
  const VkMemoryBarrier sync{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT};
  vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&sync,0,nullptr,0,nullptr);
  assert(vkEndCommandBuffer(cb)==VK_SUCCESS);
  const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO,nullptr,0,nullptr,nullptr,1,&cb,0,nullptr};
  assert(vkQueueSubmit(queue,1,&submit,{})==VK_SUCCESS&&vkQueueWaitIdle(queue)==VK_SUCCESS);
  if(live)resume.check(device);
  assert(!std::memcmp(host[3],host[5],rest.size()));
  assert(!std::memcmp(host[10],host[11],mesh.rest.size()));
  assert(std::memcmp(host[10],host[6],mesh.rest.size()));
  if(live){
   const size_t start=size_t(window.first)*40,end=size_t(window.end)*40;
   std::memcpy(host[6],blank.data(),start);
   std::memcpy(static_cast<unsigned char*>(host[6])+end,blank.data()+end,blank.size()-end);
   std::cout<<"Vulkan live skin: "<<window.count()<<"/"<<total<<" MOD vertices, 1 paired dispatch, offset "<<window.first<<"\n";
  }
  if(split){
   const auto begin=window.gapBegin*40,end=window.gapEnd*40;
   // The gap is never consumed. Verify its sentinel as well as both live ranges.
   assert(!std::memcmp(static_cast<unsigned char*>(mapped)+begin,blank.data()+begin,end-begin));
   std::memcpy(static_cast<unsigned char*>(host[6])+begin,blank.data()+begin,end-begin);
   std::cout<<"Vulkan split skin: "<<window.processed()<<"/"<<total<<" MOD vertices, 1 paired + "<<(compact?0:1)<<" tail dispatch\n";
  }
  assert(!std::memcmp(mapped,host[6],mesh.rest.size()));
  assert(std::memcmp(host[3],mapped,std::min(rest.size(),mesh.rest.size())));
  cmd.forgetPins();state.commands.erase(cb);vkFreeCommandBuffers(device,pool,1,&cb);
  vkUnmapMemory(device,output.memory);
  for(auto& b:buffers){
   T().unmapped(gpuHandle(b.memory));T().destroyed(gpuHandle(b.buffer));vkUnmapMemory(device,b.memory);releaseSkinBuffer(device,b);
  }
 }
 vkDestroyCommandPool(device,pool,nullptr);customShader::release(device,shaderBuildApi(),skin.paired);
 customShader::release(device,shaderBuildApi(),skin.compact);
 releaseSkin(device,skin);vkDestroyPipeline(device,pipeline,nullptr);vkDestroyPipelineLayout(device,layout,nullptr);
 state.devices.erase(device);sharedSkins.clear();pcSkinProfiles.clear();T().skinMods.clear();T().setSkinReplacement(false,false,{});
 std::cout<<"Vulkan paired skin PASS: two poses, smaller/equal/larger geometry, mixed Position and Blend, both outputs exact\n";
}
// A combined read-only VS block with leading fields. Relocate the member
// rather than creating a misaligned VkDescriptorBufferInfo at the member.
static void worldTrial(VkDevice device,VkPhysicalDevice physical,VkQueue queue,VkCommandPool pool,
                       const TextureUpload& upload,const customShader::BuildApi& api){
 const std::string source=R"spv(
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main"
OpExecutionMode %main LocalSize 1 1 1
OpName %block "WorldCB"
OpMemberName %block 0 "columns"
OpDecorate %arr ArrayStride 16
OpDecorate %block Block
OpMemberDecorate %block 0 Offset 0
OpDecorate %in Binding 513
OpDecorate %in DescriptorSet 0
OpDecorate %result BufferBlock
OpMemberDecorate %result 0 Offset 0
OpDecorate %out Binding 256
OpDecorate %out DescriptorSet 0
%void = OpTypeVoid
%fn = OpTypeFunction %void
%uint = OpTypeInt 32 0
%f = OpTypeFloat 32
%v = OpTypeVector %f 4
%zero = OpConstant %uint 0
%one = OpConstant %uint 1
%two = OpConstant %uint 2
%three = OpConstant %uint 3
%count = OpConstant %uint 16
%arr = OpTypeArray %v %count
%block = OpTypeStruct %arr
%result = OpTypeStruct %v
%pb = OpTypePointer Uniform %block
%pr = OpTypePointer Uniform %result
%pv = OpTypePointer Uniform %v
%in = OpVariable %pb Uniform
%out = OpVariable %pr Uniform
%main = OpFunction %void None %fn
%start = OpLabel
%p = OpAccessChain %pv %in %zero %zero
%q = OpAccessChain %pv %in %zero %one
%r = OpAccessChain %pv %in %zero %two
%s = OpAccessChain %pv %in %zero %three
%a = OpLoad %v %p
%b = OpLoad %v %q
%c = OpLoad %v %r
%d = OpLoad %v %s
%ab = OpFAdd %v %a %b
%cd = OpFAdd %v %c %d
%sum = OpFAdd %v %ab %cd
%dest = OpAccessChain %pv %out %zero
OpStore %dest %sum
OpReturn
OpFunctionEnd
)spv";
 spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_1);
 customShader::Stage original;
 assert(tools.Assemble(source,&original.code)&&tools.Validate(original.code));
 original.bindings=customShader::reflect(original.code,"main",VK_SHADER_STAGE_COMPUTE_BIT);
 assert(original.bindings.world);
 customShader::Stage rejected;
 assert(!customShader::relocateWorld(original,7,rejected));
 auto invalid=source;invalid.replace(invalid.find("%zero %three"),12,"%zero %count");
 assert(tools.Assemble(invalid,&rejected.code));
 assert(!customShader::reflect(rejected.code,"main",VK_SHADER_STAGE_COMPUTE_BIT).world);
 for(unsigned offset:{32u,96u}){
  customShader::Stage shifted;
  assert(customShader::relocateWorld(original,offset,shifted)&&tools.Validate(shifted.code));
  auto variant=customShader::createCompute(device,physical,shifted,api);assert(variant.handle);
  const VkDescriptorPoolSize sizes[]={{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1},{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1}};
  const VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,2,sizes};
  VkDescriptorPool descriptors{};
  assert(vkCreateDescriptorPool(device,&dp,nullptr,&descriptors)==VK_SUCCESS);
  const VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,descriptors,1,&variant.setLayout};
  VkDescriptorSet set{};assert(vkAllocateDescriptorSets(device,&da,&set)==VK_SUCCESS);
  std::array<float,128> data{};
  for(unsigned i=0;i<16;++i)data[offset/4+i]=float(i+offset);
  SkinBuffer input{},output{};void* mapped=nullptr;
  assert(makeSkinBuffer(device,upload,input,sizeof data,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,data.data()));
  assert(makeSkinBuffer(device,upload,output,16,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,data.data(),VK_WHOLE_SIZE,nullptr,&mapped));
  const VkDescriptorBufferInfo info[]={{input.buffer,0,sizeof data},{output.buffer,0,16}};
  VkWriteDescriptorSet writes[2]{};
  for(unsigned i=0;i<2;++i)writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,i?256u:513u,0,1,sizes[i].type,nullptr,info+i,nullptr};
  vkUpdateDescriptorSets(device,2,writes,0,nullptr);
  VkCommandBuffer cb{};
  const VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
  const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,0,nullptr};
  assert(vkAllocateCommandBuffers(device,&allocate,&cb)==VK_SUCCESS&&vkBeginCommandBuffer(cb,&begin)==VK_SUCCESS);
  vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE,variant.handle);
  vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_COMPUTE,variant.layout,0,1,&set,0,nullptr);
  vkCmdDispatch(cb,1,1,1);
  const VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT};
  vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&host,0,nullptr,0,nullptr);
  assert(vkEndCommandBuffer(cb)==VK_SUCCESS);
  const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO,nullptr,0,nullptr,nullptr,1,&cb,0,nullptr};
  assert(vkQueueSubmit(queue,1,&submit,{})==VK_SUCCESS&&vkQueueWaitIdle(queue)==VK_SUCCESS);
  for(unsigned i=0;i<4;++i)assert(static_cast<float*>(mapped)[i]==float(4*(offset+i)+24));
  vkFreeCommandBuffers(device,pool,1,&cb);
  vkUnmapMemory(device,output.memory);releaseSkinBuffer(device,output);releaseSkinBuffer(device,input);
  vkDestroyDescriptorPool(device,descriptors,nullptr);
  vkDestroyPipeline(device,variant.handle,nullptr);vkDestroyPipelineLayout(device,variant.layout,nullptr);
  vkDestroyDescriptorSetLayout(device,variant.setLayout,nullptr);
 }
 std::cout<<"Vulkan world uniform PASS: two layouts, four live columns and invalid ranges rejected\n";
}

// Optional offline compiled pair. Exercise the same native VS, descriptor
// relocation and pipeline builder used by independent point probes.
static void pointTrial(VkDevice device,VkPhysicalDevice physical,customShader::BuildApi api,bool enabled){
 const char* path=std::getenv("GIBOX_TEST_POINT_PROBE");
 if(!path)return;
 auto load=[&](const char* suffix,VkShaderStageFlagBits kind){
  auto module=std::make_shared<customShader::Stage>();
  std::ifstream file(std::string(path)+suffix,std::ios::binary|std::ios::ate);
  assert(file&&file.tellg()>0);
  module->code.resize(size_t(file.tellg())/4);file.seekg(0);
  file.read(reinterpret_cast<char*>(module->code.data()),module->code.size()*4);
  module->bindings=customShader::reflect(module->code,"main",kind);
  return module;
 };
 auto shader=std::make_shared<customShader::Shader>();
 shader->fragment=load(".frag.spv",VK_SHADER_STAGE_FRAGMENT_BIT);
 auto geometry=load(".geom.spv",VK_SHADER_STAGE_GEOMETRY_BIT);
 geometry->positiveViewport=true;
 shader->geometry=geometry;
 shader->state.topology=VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
 shader->state.depthTouched=true;
 shader->state.depthEnable=false;
 VkPhysicalDeviceProperties props{};api.properties(physical,&props);
 if(!enabled){std::cout<<"Geometry shader not enabled, skipping probe\n";return;}
 auto mapped=customShader::pointGeometry(*shader->geometry,2,props.limits);
 assert(mapped.bindings.resources.count({2,120})&&mapped.bindings.resources.count({2,1}));
 auto limits=props.limits;limits.maxGeometryOutputVertices=1;
 bool rejected=false;
 try{customShader::pointGeometry(*shader->geometry,2,limits);}catch(const std::runtime_error&){rejected=true;}
 assert(rejected);
 customShader::RenderTarget target;
 constexpr unsigned width=11,height=3;
 const auto format=VK_FORMAT_R32G32B32A32_SFLOAT;
 target.layout.formats.color={format};target.layout.samples=VK_SAMPLE_COUNT_1_BIT;
 VkAttachmentDescription color{0,format,VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_STORE,
  VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
 VkAttachmentReference ref{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
 VkSubpassDescription sub{};sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;sub.colorAttachmentCount=1;sub.pColorAttachments=&ref;
 VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,nullptr,0,1,&color,1,&sub,0,nullptr};
 assert(vkCreateRenderPass(device,&rp,nullptr,&target.pass)==VK_SUCCESS);
 customShader::Graphics graphics;
 graphics.state.sType=VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
 graphics.state.basePipelineIndex=-1;
 graphics.layout=std::make_shared<const customShader::PipelineLayout>();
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
 graphics.dynamic.sType=VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
 graphics.dynamicStates={VK_DYNAMIC_STATE_STENCIL_REFERENCE,VK_DYNAMIC_STATE_VIEWPORT};
 graphics.dynamic.dynamicStateCount=2;
 graphics.stages[0].module=load(".vert.spv",VK_SHADER_STAGE_VERTEX_BIT);
 graphics.stages[1].module=shader->fragment;
 for(auto& stage:graphics.stages)stage.entry="main";
 auto create=[&](){return customShader::create(device,physical,false,graphics,{shader},api,&target);};
 assert(!create().handle);
 api.features.geometryShader=VK_TRUE;
 auto ready=create();
 if(!ready.handle)std::cerr<<"probe pipeline: "<<ready.reason<<std::endl;
 assert(ready.handle&&ready.extra.size()==2&&ready.positiveViewports==1);
 customShader::release(device,api,ready);vkDestroyRenderPass(device,target.pass,nullptr);
 std::cout<<"Vulkan GS point probe PASS: layout, topology and device features\n";
}
int main(){
 T().hotReload=true; T().allSkins=true; T().skinnedModel=true;
 void* lib=dlopen(nullptr,RTLD_NOW);if(!lib){std::cerr<<dlerror()<<"\n";return 77;}
 auto load=[&](auto& slot,const char* name){slot=reinterpret_cast<typename std::remove_reference_t<decltype(slot)>::value_type>(dlsym(lib,name));assert(slot.load());};
 load(cmdCopyBuffer,"vkCmdCopyBuffer");
 load(gpuCreateFramebuffer,"vkCreateFramebuffer");load(gpuDestroyFramebuffer,"vkDestroyFramebuffer");
 load(gpuCreateRenderPass,"vkCreateRenderPass");load(gpuDestroyRenderPass,"vkDestroyRenderPass");
 load(gpuCmdBeginRenderPass,"vkCmdBeginRenderPass");load(gpuCmdEndRenderPass,"vkCmdEndRenderPass");
 #define UP(F) load(up##F,"vk" #F)
 UP(GetPhysicalDeviceProperties);
 UP(GetPhysicalDeviceMemoryProperties2);UP(EnumerateDeviceExtensionProperties);
 UP(CreateDevice);UP(GetDeviceQueue);UP(GetPhysicalDeviceMemoryProperties);UP(GetPhysicalDeviceQueueFamilyProperties);
 UP(GetPhysicalDeviceFormatProperties);UP(CreateImage);UP(GetImageMemoryRequirements);UP(BindImageMemory);
 UP(AllocateMemory);UP(FreeMemory);UP(CreateBuffer);UP(DestroyBuffer);UP(GetBufferMemoryRequirements);
 UP(BindBufferMemory);UP(MapMemory);UP(UnmapMemory);UP(CreateCommandPool);UP(BeginCommandBuffer);
 UP(EndCommandBuffer);UP(CmdCopyBufferToImage);UP(CmdPipelineBarrier);UP(CreateFence);UP(GetFenceStatus);
 UP(DestroyFence);UP(QueueSubmit);UP(CreateComputePipelines);UP(CmdDispatch);
 #undef UP
 #define TT(F) load(tint##F,"vk" #F)
 TT(CreatePipelineLayout);TT(DestroyPipelineLayout);TT(CreateShaderModule);TT(DestroyShaderModule);TT(DestroyPipeline);
 TT(CreateImageView);TT(DestroyImageView);TT(DestroyImage);TT(AllocateCommandBuffers);TT(DestroyCommandPool);TT(DestroyDevice);TT(CreateDescriptorPool);TT(DestroyDescriptorPool);TT(CreateDescriptorSetLayout);TT(DestroyDescriptorSetLayout);TT(AllocateDescriptorSets);TT(UpdateDescriptorSets);TT(CmdBindPipeline);TT(CmdBindDescriptorSets);
 #undef TT
 #define GET(F) auto F=reinterpret_cast<PFN_vk##F>(dlsym(lib,"vk" #F));assert(F)
 GET(EnumeratePhysicalDevices);GET(GetPhysicalDeviceProperties);GET(CreateShaderModule);GET(DestroyShaderModule);GET(CreatePipelineLayout);GET(DestroyPipelineLayout);GET(DestroyPipeline);
 #undef GET
 const VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO,nullptr,"GIBox branch test",1,nullptr,0,VK_API_VERSION_1_1};
 const VkInstanceCreateInfo ic{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,nullptr,0,&app,0,nullptr,0,nullptr};
 VkInstance instance{};auto ir=vkCreateInstance(&ic,nullptr,&instance);
 if(ir!=VK_SUCCESS){std::cerr<<"standalone vkCreateInstance result "<<ir<<"\n";return 77;}
 uint32_t n=0;assert(EnumeratePhysicalDevices(instance,&n,nullptr)==VK_SUCCESS);if(!n)return 77;
 std::vector<VkPhysicalDevice> devices(n);assert(EnumeratePhysicalDevices(instance,&n,devices.data())==VK_SUCCESS);
 const auto p=devices[0];VkPhysicalDeviceProperties pp{};GetPhysicalDeviceProperties(p,&pp);std::cout<<pp.deviceName<<std::endl;
 uint32_t qn=0;upGetPhysicalDeviceQueueFamilyProperties.load()(p,&qn,nullptr);assert(qn);
 std::vector<VkQueueFamilyProperties> qf(qn);upGetPhysicalDeviceQueueFamilyProperties.load()(p,&qn,qf.data());
 uint32_t family=0;while(family<qn&&((qf[family].queueFlags&(VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT))!=(VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT)))++family;assert(family<qn);
 const float priority=1;const VkDeviceQueueCreateInfo qc{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,nullptr,0,family,1,&priority};
 VkPhysicalDeviceFeatures features{},available{};
 vkGetPhysicalDeviceFeatures(p,&available);
 if(std::getenv("GIBOX_TEST_POINT_PROBE"))features.geometryShader=available.geometryShader;
 const VkDeviceCreateInfo dc{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,nullptr,0,1,&qc,0,nullptr,0,nullptr,&features};

 VkDevice device{};assert(upCreateDevice.load()(p,&dc,nullptr,&device)==VK_SUCCESS);
 VkQueue queue{};upGetDeviceQueue.load()(device,family,0,&queue);
 if(const auto* path=std::getenv("GIBOX_TEST_SKIN_CAPTURE"))pairedSkinTrial(device,p,queue,family,pp,path);
 TintDevice dev;dev.skinVersion=T().skinVersion;
 upGetPhysicalDeviceMemoryProperties.load()(p,&dev.upload.memory);
 {
  // A resident sequence larger than the former animation cap, but only
  // the requested profiles should allocate buffers. No borrowed ownership.
  TintDevice player;player.upload.memory=dev.upload.memory;
  constexpr size_t frames=24,vertices=50000;
  sharedSkins.resize(frames);player.skin.profiles.resize(frames);
  for(unsigned i=0;i<frames;i++){
   auto& frame=sharedSkins[i];frame.animated=true;
   auto& mesh=*frame.mesh;mesh.vertices=vertices;
   mesh.rest.assign(vertices*40,uint8_t(i));mesh.weights.assign(vertices*32,1);
   mesh.attributes.resize(vertices*20);mesh.indices.resize(6);
   if(!i)for(size_t j=0;j<mesh.attributes.size();j++)mesh.attributes[j]=uint8_t(j);
   if(i)assert(ms::vkhook::shareAnimationWeights(frame,sharedSkins.front(),0)==vertices*32);
  }
  assert(ensureSkinInputs(device,player,0));
  const auto baseBytes=skinBytes(player);
  assert(baseBytes>0&&!player.skin.profiles.back().ready);
  assert(ensureSkinInputs(device,player,frames-1));
  auto& base=player.skin.profiles.front().input;
  auto& last=player.skin.profiles.back().input;
  assert(!last[Weights].buffer&&base[Weights].buffer&&!player.skin.profiles[1].ready);
  const auto total=skinBytes(player);
  assert(total==baseBytes*2-base[Weights].allocation);
  assert(ensureSkinInputs(device,player,frames-1)&&skinBytes(player)==total);
  void* bytes=nullptr;
  assert(upMapMemory.load()(device,last[Rest].memory,0,last[Rest].size,0,&bytes)==VK_SUCCESS);
  assert(!std::memcmp(bytes,sharedSkins.back().mesh->rest.data(),last[Rest].size));
  upUnmapMemory.load()(device,last[Rest].memory);
  assert(skinLayouts(device,player.skin,false));
  const VkDescriptorBufferInfo palette{base[Rest].buffer,0,48};
  assert(writeSkinSet(device,player.skin,last,palette,base[Rest],{},&base[Weights]));
  auto& profile=player.skin.profiles.front();
  auto& source=*sharedSkins.front().mesh;
  SkinAttributeLayout narrow;narrow.stride=12;
  for(unsigned i=0;i<narrow.stride;i++)narrow.bytes[i]=uint8_t(i+1);
  auto bindNarrow=[&]{return skinAttributes(device,player.upload,profile,source,narrow);};
  player.upload.memory.memoryTypeCount=0;
  assert(!bindNarrow()&&profile.attributeBuffers.empty());
  player.upload.memory=dev.upload.memory;
  assert(!bindNarrow()&&skinBytes(player)==total);
  player.upload.clock+=8;
  auto recovered=bindNarrow();
  assert(recovered&&bindNarrow()==recovered&&profile.attributeBuffers.size()==1&&profile.attributeRetry.empty());
  const auto& attr=profile.attributeBuffers.at(narrow);
  assert(attr.size==vertices*12&&upMapMemory.load()(device,attr.memory,0,attr.size,0,&bytes)==VK_SUCCESS);
  for(size_t v=0;v<vertices;v++)assert(!std::memcmp(static_cast<uint8_t*>(bytes)+12*v,source.attributes.data()+20*v,12));
  upUnmapMemory.load()(device,attr.memory);
  std::cout<<"Vulkan attribute repack retry and reuse PASS: vertices="<<vertices<<std::endl;
  std::cout<<"Vulkan animation residency PASS: frames="<<frames<<" requested=2 bytes="<<total
           <<" shared_blend_bytes="<<base[Weights].allocation<<std::endl;
  releaseSkin(device,player.skin);sharedSkins.clear();
 }
 {
  TintDevice scene;auto& upload=scene.upload;
  scene.shaders.physical=p;upload.memory=dev.upload.memory;
  scene.budget.heap=uploadHeap(upload.memory);
  scene.budget.driver=supportsMemoryBudget(p,pp.apiVersion);
  updateDeviceBudget(scene,readHostMemory(),true);
  constexpr uint64_t mib=1ull<<20;
  const auto limit=scene.budget.limit;
  std::cout<<"Vulkan memory: heap="<<scene.budget.heap<<" driver="<<scene.budget.driver<<" limit_MiB="<<(limit>>20)<<std::endl;
  if(limit>=352*mib&&pp.limits.maxImageDimension2D>=2048){
   constexpr unsigned count=18;
   upload.images.resize(count);
   auto file=std::make_shared<SkinImageFile>();file->dir="synthetic";
   auto pixels=std::make_shared<ms::Texture>(ms::Texture{2048,2048,ms::Bytes(16*mib,0)});
   auto demand=[&](unsigned i){
    pixels->pixels[0]=uint8_t(i);
    upload.readingIds={i};upload.decoded={{pixels,false}};
    serviceSkinImages(device,queue,family,scene,{},limit);
    assert(upload.fence&&vkWaitForFences(device,1,&upload.fence,VK_TRUE,5000000000ull)==VK_SUCCESS);
    releaseUploadStaging(device,upload);
    assert(skinImage(upload,i));
   };
   for(unsigned i=0;i<count;i++){
    SkinImage asset{};asset.file=file;asset.ref.off=16*mib*i;asset.ref.len=16*mib;asset.ref.w=asset.ref.h=2048;
    upload.assets.push_back(asset);upload.imageKeys.push_back(imageKey(asset));upload.protectedWarm.insert(i);
    demand(i);
   }
   const auto peak=upload.imageBytes;const auto before=T().gpuEvictions.load();
   upload.imageKeys.push_back(upload.imageKeys.front());upload.images.emplace_back();
   assert(skinImage(upload,count)==upload.images.front().view&&upload.requested.empty());
   assert(upload.imageBytes==peak&&upload.resident.size()==count);
   for(unsigned i=0;i<600;i++){
    ++upload.clock;
    if(i%60==0)evictImages(device,scene,{},0,limit,true);
   }
   assert(peak>256*mib&&upload.imageBytes==peak&&T().gpuEvictions.load()==before);
   evictImages(device,scene,{},0,160*mib);
   assert(upload.imageBytes<=160*mib&&T().gpuEvictions.load()>before);
   // Actual draws keep the surviving materials live while another pass
   // repeatedly asks for an image that cannot coexist with them.
   const auto pressure=T().gpuEvictions.load();
   const auto remaining=upload.imageBytes;
   auto original=std::move(sharedImages);sharedImages=upload.assets;
   for(unsigned tick=0;tick<600;++tick){
    ++upload.clock;
    for(unsigned i=0;i<count;++i)skinImage(upload,i);
    serviceSkinImages(device,queue,family,scene,{},remaining);
    assert(!upload.reading.valid()&&upload.readingIds.empty()&&!upload.fence);
    assert(upload.imageBytes==remaining&&T().gpuEvictions.load()==pressure);
   }
   assert(!upload.retryImage.empty());
   sharedImages=std::move(original);
   for(unsigned i=0;i<count;i++)if(!upload.images[i].view)demand(i);
   assert(skinImage(upload,count)==upload.images.front().view&&upload.requested.empty());
   assert(upload.imageBytes==peak&&upload.resident.size()==count);
   std::cout<<"Vulkan residency PASS: images="<<count<<" peak_bytes="<<peak<<" idle_evictions=0 pressure_reuploads=0 pressure_evictions="
            <<T().gpuEvictions.load()-before<<" restored_bytes="<<upload.imageBytes<<std::endl;
   releaseUpload(device,upload);
   assert(upload.imageBytes==0&&upload.resident.empty());
  }else std::cout<<"Large residency trial skipped: insufficient device headroom"<<std::endl;
 }
 load(gpuCmdDispatchIndirect,"vkCmdDispatchIndirect");
 load(gpuCmdFillBuffer,"vkCmdFillBuffer");
 load(gpuCmdCopyImage,"vkCmdCopyImage");
 dev.shaders.computeFamilies.insert(family);
 dev.shaders.storageLimit=pp.limits.maxStorageBufferRange;
 std::copy_n(pp.limits.maxComputeWorkGroupCount,3,dev.shaders.computeGroupLimit.begin());
 const customShader::BuildApi api{CreateShaderModule,DestroyShaderModule,vkCreateGraphicsPipelines,DestroyPipeline,
  vkGetPhysicalDeviceFormatProperties,vkCreateDescriptorSetLayout,vkDestroyDescriptorSetLayout,CreatePipelineLayout,
  DestroyPipelineLayout,GetPhysicalDeviceProperties,nullptr,vkCreateComputePipelines};
 auto& cached=dev.shaders.cached[ShaderPipelines::Key{{},{branchShader()->version},std::nullopt}];
 cached.variant=customShader::createCompute(device,p,*branchShader()->compute,api);
 cached.done=true;
 auto& variant=cached.variant;
 if(!variant.handle){std::cerr<<variant.reason<<std::endl;return 1;}
 VkCommandPool pool{};
 const VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,nullptr,0,family};
 assert(vkCreateCommandPool(device,&pc,nullptr,&pool)==VK_SUCCESS);
 dev.families[pool]=family;
 worldTrial(device,p,queue,pool,dev.upload,api);
 pointTrial(device,p,api,features.geometryShader);
 std::array<uint32_t,8> initial{1,1,1,0,11,22,33,44};
 SkinBuffer source{},target{};
 void *src=nullptr,*dst=nullptr;
 for(auto b:{&source,&target}){
  assert(makeSkinBuffer(device,dev.upload,*b,sizeof initial,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
    initial.data(),VK_WHOLE_SIZE,nullptr,b==&source?&src:&dst));
 }
 auto& images=dev.shaders.cached[ShaderPipelines::Key{{},{branchShader(true)->version},std::nullopt}];
 images.variant=customShader::createCompute(device,p,*branchShader(true)->compute,api);
 images.done=true;
 assert(images.variant.handle);
 std::array<VkImage,2> image{};
 std::array<VkDeviceMemory,2> memory{};
 std::array<VkImageView,2> view{};
 const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
 const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT,0,3,0,3};
 const VkImageSubresourceRange subset{VK_IMAGE_ASPECT_COLOR_BIT,1,2,1,2};
 for(unsigned i=0;i<2;i++){
  const VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,nullptr,0,VK_IMAGE_TYPE_2D,VK_FORMAT_R8G8B8A8_UNORM,
    {4,2,1},3,3,VK_SAMPLE_COUNT_1_BIT,VK_IMAGE_TILING_OPTIMAL,
    VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT,
    VK_SHARING_MODE_EXCLUSIVE,0,nullptr,VK_IMAGE_LAYOUT_UNDEFINED};
  assert(vkCreateImage(device,&ci,nullptr,&image[i])==VK_SUCCESS);
  VkMemoryRequirements req{};vkGetImageMemoryRequirements(device,image[i],&req);
  const VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,nullptr,req.size,uint32_t(__builtin_ctz(req.memoryTypeBits))};
  assert(vkAllocateMemory(device,&ai,nullptr,&memory[i])==VK_SUCCESS);
  assert(vkBindImageMemory(device,image[i],memory[i],0)==VK_SUCCESS);
  const VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,nullptr,0,image[i],VK_IMAGE_VIEW_TYPE_2D,ci.format,{},range};
  assert(vkCreateImageView(device,&vi,nullptr,&view[i])==VK_SUCCESS);
 }
 SkinBuffer pixels{};void* rgba=nullptr;
 std::array<uint32_t,(8+2+1)*3> readback{};
 assert(makeSkinBuffer(device,dev.upload,pixels,sizeof readback,VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                       readback.data(),VK_WHOLE_SIZE,nullptr,&rgba));
 for(bool valid:{false,true}){
  TintCmd cmd;cmd.pool=pool;
  TintDraw plan;plan.bindings=1;plan.restoreCompute.emplace();
  auto& dispatch=plan.draws.emplace_back().dispatch;
  dispatch=std::make_unique<TextureExecution::Dispatch>();
  dispatch->dynamicStorage=true;
  dispatch->indirect=IndirectCommand{source.buffer,0};
  auto& before=plan.attachments.before;
  before.emplace_back(TimedAttachmentOperation{0,0,RecordedBufferClear{source.buffer,16,8,123,{},{},true}});
  before.emplace_back(TimedAttachmentOperation{0,0,RecordedBufferCopy{source.buffer,target.buffer,{16,4,16},{},{},{},true}});
  RecordedTemporaryClear fill{};fill.storage={{},view[0],{4,2},{{1,0,0,1}}};
  RecordedAttachmentCopy copy{};copy.storage={view[0],view[1],{4,2},{}};
  before.push_back({0,2,fill});before.push_back({0,3,copy});
  const migoto::DrawArguments caller{true,12,1,0,0,0};
  if(!valid){assert(!prepareSkinGate(device,dev,cmd,plan,caller,0));}
  for(int i=0;i<8&&!dev.warmIniBuffers.empty();++i)prepareIniBuffer(device,dev,dev.warmIniBuffers);
  assert(prepareSkinGate(device,dev,cmd,plan,caller,0));
  VkCommandBuffer cb{};
  const VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
  assert(vkAllocateCommandBuffers(device,&allocate,&cb)==VK_SUCCESS);
  const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,0,nullptr};
  assert(vkBeginCommandBuffer(cb,&begin)==VK_SUCCESS);
  auto& gate=*cmd.skinGates;
  for(auto img:image){
   const VkImageMemoryBarrier start{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,0,VK_ACCESS_TRANSFER_WRITE_BIT,
     VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_GENERAL,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,img,whole};
   vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&start);
   const VkClearColorValue blue{{0,0,1,1}};
   vkCmdClearColorImage(cb,img,VK_IMAGE_LAYOUT_GENERAL,&blue,1,&whole);
  }
  // Separate, unconditional transfer. Leave adjacent layers and the gated
  // storage view (mip zero, layer zero) untouched.
  const VkMemoryBarrier writes{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_TRANSFER_WRITE_BIT};
  vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&writes,0,nullptr,0,nullptr);
  const VkClearColorValue green{{0,1,0,1}};
  vkCmdClearColorImage(cb,image[0],VK_IMAGE_LAYOUT_GENERAL,&green,1,&subset);
  RecordedAttachmentCopy multi{};
  multi.source=image[0];multi.destination=image[1];multi.range=subset;
  multi.extent={2,1,1};multi.sourceLayout=VK_IMAGE_LAYOUT_GENERAL;
  multi.record(cb);
  before[0].kernel->record(cb);
  dispatch->argumentKernel->record(cb);
  // Use the staged dispatch arguments as a real consumer, not a CPU readback.
  auto consumer=*before[1].kernel;
  consumer.predicate=dispatch->indirect->buffer;consumer.offset=dispatch->indirect->offset;
  consumer.record(cb);
  before[2].kernel->record(cb);before[3].kernel->record(cb);
  const VkImageMemoryBarrier finish{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,VK_ACCESS_MEMORY_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT,
    VK_IMAGE_LAYOUT_GENERAL,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,image[1],whole};
  vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&finish);
  const VkBufferImageCopy regions[]{
   {0,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,3},{},{4,2,1}},
   {96,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,1,0,3},{},{2,1,1}},
   {120,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,2,0,3},{},{1,1,1}}};
  vkCmdCopyImageToBuffer(cb,image[1],VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,pixels.buffer,3,regions);
  const VkMemoryBarrier read{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_MEMORY_WRITE_BIT,VK_ACCESS_HOST_READ_BIT};
  vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&read,0,nullptr,0,nullptr);
  assert(vkEndCommandBuffer(cb)==VK_SUCCESS);
  applySkinGate(*gate.page,gate.gates.back(),valid);
  const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO,nullptr,0,nullptr,nullptr,1,&cb,0,nullptr};
  VkFence fence{};
  const VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,nullptr,0};
  assert(vkCreateFence(device,&fc,nullptr,&fence)==VK_SUCCESS);
  assert(vkQueueSubmit(queue,1,&submit,fence)==VK_SUCCESS);
  assert(vkWaitForFences(device,1,&fence,VK_TRUE,5000000000ull)==VK_SUCCESS);
  auto expected=initial,expectedSrc=initial;
  if(valid){expectedSrc[4]=expectedSrc[5]=123;std::copy_n(expectedSrc.begin()+4,4,expected.begin()+1);}
  assert(!memcmp(dst,expected.data(),sizeof expected)&&!memcmp(src,expectedSrc.data(),sizeof expectedSrc));
  readback.fill(0xffff0000u);
  if(valid)std::fill_n(readback.begin(),8,0xff0000ffu);
  std::fill_n(readback.begin()+26,4,0xff00ff00u);
  std::fill_n(readback.begin()+31,2,0xff00ff00u);
  assert(!memcmp(rgba,readback.data(),sizeof readback));
  vkDestroyFence(device,fence,nullptr);
  vkFreeCommandBuffers(device,pool,1,&cb);
  std::cout<<"branch "<<valid<<" clear, dynamic dispatch, copy bytes and mip/layer isolation PASS"<<std::endl;
 }
 // Cross the old combined journal limit with real uploads. Compare
 // the tracked hashes of all layers with the GPU readback.
 {
  constexpr uint32_t layers=128,rounds=20;
  std::array<uint32_t,4*layers*2> data{};
  for(unsigned i=0;i<data.size();++i)data[i]=i*37+1;
  constexpr VkDeviceSize bytes=sizeof(data)/2;
  SkinBuffer staging{},result{};void *mapped=nullptr,*output=nullptr;
  assert(makeSkinBuffer(device,dev.upload,staging,sizeof data,VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                        data.data(),VK_WHOLE_SIZE,nullptr,&mapped));
  assert(makeSkinBuffer(device,dev.upload,result,bytes,VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                        data.data(),VK_WHOLE_SIZE,nullptr,&output));
  const auto buf=gpuHandle(staging.buffer),mem=gpuHandle(staging.memory);
  T().created(buf,sizeof data,VK_BUFFER_USAGE_TRANSFER_SRC_BIT);T().bound(buf,mem,0);
  T().mapped(mem,0,sizeof data,static_cast<uint8_t*>(mapped));
  gpuCreateImage=upCreateImage.load();gpuCmdCopyBufferToImage=upCmdCopyBufferToImage.load();
  VkImage dstImage{};
  const VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,nullptr,0,VK_IMAGE_TYPE_2D,VK_FORMAT_R8G8B8A8_UNORM,
   {2,2,1},1,layers,VK_SAMPLE_COUNT_1_BIT,VK_IMAGE_TILING_OPTIMAL,
   VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT,
   VK_SHARING_MODE_EXCLUSIVE,0,nullptr,VK_IMAGE_LAYOUT_UNDEFINED};
  assert(resourceOnCreateImage(device,&ci,nullptr,&dstImage)==VK_SUCCESS);
  VkMemoryRequirements req{};vkGetImageMemoryRequirements(device,dstImage,&req);
  VkDeviceMemory alloc{};
  const VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,nullptr,req.size,uint32_t(__builtin_ctz(req.memoryTypeBits))};
  assert(vkAllocateMemory(device,&ai,nullptr,&alloc)==VK_SUCCESS&&vkBindImageMemory(device,dstImage,alloc,0)==VK_SUCCESS);
  VkCommandBuffer cb{};
  const VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
  const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,0,nullptr};
  assert(vkAllocateCommandBuffers(device,&ca,&cb)==VK_SUCCESS&&vkBeginCommandBuffer(cb,&begin)==VK_SUCCESS);
  T().beginCommands(gpuHandle(cb));
  VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,0,VK_ACCESS_TRANSFER_WRITE_BIT,
    VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,
    dstImage,{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,layers}};
  VkBufferImageCopy region{0,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,layers},{},{2,2,1}};
  for(unsigned i=0;i<rounds;++i){
   vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
   region.bufferOffset=i%2?bytes:0;
   resourceOnCmdCopyBufferToImage(cb,staging.buffer,dstImage,barrier.newLayout,1,&region);
   barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;barrier.oldLayout=barrier.newLayout;
  }
  barrier.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;barrier.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
  region.bufferOffset=0;
  vkCmdCopyImageToBuffer(cb,dstImage,barrier.newLayout,result.buffer,1,&region);
  const VkMemoryBarrier read{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT};
  vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&read,0,nullptr,0,nullptr);
  assert(vkEndCommandBuffer(cb)==VK_SUCCESS);
  const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO,nullptr,0,nullptr,nullptr,1,&cb,0,nullptr};
  VkFence fence{};
  const VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,nullptr,0};
  assert(vkCreateFence(device,&fc,nullptr,&fence)==VK_SUCCESS&&vkQueueSubmit(queue,1,&submit,fence)==VK_SUCCESS);
  T().submitted(gpuHandle(cb));
  assert(vkWaitForFences(device,1,&fence,VK_TRUE,5000000000ull)==VK_SUCCESS);
  assert(!std::memcmp(output,data.data()+4*layers,bytes));
  T().beginCommands(gpuHandle(cb));
  const uint64_t set=901;
  T().pipelineCreated(902,903,{});T().descriptorLayout(904,{},{{0,1}});T().descriptorAllocated(set,905,904);
  T().bindPipeline(gpuHandle(cb),false,902);T().bindDescriptors(gpuHandle(cb),false,903,0,&set,1,nullptr,0);
  for(unsigned layer=0;layer<layers;++layer){
   T().imageView(906,gpuHandle(dstImage),0,layer);
   T().descriptorWrite(set,0,0,{ms::vkcap::ResourceKind::Texture,906});
   assert(T().boundResource(gpuHandle(cb),{ms::vkcap::ResourceKind::Texture,0,0})==
          ms::vkcap::crc32c(0,static_cast<uint8_t*>(output)+16*layer,16));
  }
  T().viewDestroyed(906);T().descriptorReleased(set);T().descriptorLayoutDestroyed(904);T().pipelineDestroyed(902);
  T().beginCommands(gpuHandle(cb));T().imageDestroyed(gpuHandle(dstImage));T().unmapped(mem);T().destroyed(buf);
  vkDestroyFence(device,fence,nullptr);vkFreeCommandBuffers(device,pool,1,&cb);
  vkDestroyImage(device,dstImage,nullptr);vkFreeMemory(device,alloc,nullptr);
  vkUnmapMemory(device,result.memory);vkUnmapMemory(device,staging.memory);
  releaseSkinBuffer(device,result);releaseSkinBuffer(device,staging);
  std::cout<<"Vulkan upload burst: PASS (2560 subresource writes, 128 tracked layer CRCs vs GPU readback)"<<std::endl;
 }
 if(qf[family].timestampValidBits){
  load(gpuCmdWriteTimestamp,"vkCmdWriteTimestamp");
  load(gpuGetQueryPoolResults,"vkGetQueryPoolResults");
  load(gpuDestroyQueryPool,"vkDestroyQueryPool");
  VkQueryPool queries{};
  const VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,nullptr,0,VK_QUERY_TYPE_TIMESTAMP,2,0};
  assert(vkCreateQueryPool(device,&qi,nullptr,&queries)==VK_SUCCESS);
  const VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
  const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,0,nullptr};
  VkCommandBuffer cb{};
  assert(vkAllocateCommandBuffers(device,&ca,&cb)==VK_SUCCESS);
  auto& state=tintState();auto& tracked=state.devices[device];
  tracked.singleSkinQueue=tracked.trackedSkinHostAccess=tracked.trackSkinQueries=true;
  state.queues[queue]={device,family};state.commands[cb]={device,TintCmd{pool}};
  assert(vkBeginCommandBuffer(cb,&begin)==VK_SUCCESS);
  vkCmdResetQueryPool(cb,queries,0,2);
  resourceOnCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,queries,0);
  resourceOnCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,queries,1);
  assert(vkEndCommandBuffer(cb)==VK_SUCCESS);
  const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO,nullptr,0,nullptr,nullptr,1,&cb,0,nullptr};
  const auto epoch=T().skinHostEpoch.load();
  for(int replay=0;replay<2;replay++){
   const SkinSubmitStamp stamp(epoch);
   resolveSkinSubmission(queue,{{cb}},stamp.serial);
   assert(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE)==VK_SUCCESS);
   assert(vkQueueWaitIdle(queue)==VK_SUCCESS);
   const SkinSubmitStamp newer(epoch);
   uint64_t ticks[2]{};
   assert(resourceOnGetQueryPoolResults(device,queries,0,2,sizeof ticks,ticks,sizeof(uint64_t),VK_QUERY_RESULT_64_BIT)==VK_SUCCESS);
   assert(tracked.skinQueryThrough==stamp.serial&&tracked.skinQueryThrough<newer.serial&&T().skinHostEpoch.load()==epoch);
  }
  resourceOnDestroyQueryPool(device,queries,nullptr);
  assert(tracked.skinQuerySubmits.empty());
  load(perfCreateQueries,"vkCreateQueryPool");
  load(perfResetQueries,"vkCmdResetQueryPool");
  tracked.timestampPeriod=pp.limits.timestampPeriod;
  tracked.timestampBits[family]=qf[family].timestampValidBits;
  tracked.families[pool]=family;tracked.unprotectedPools.insert(pool);
  auto& perf=T().perf;perf.configure(true,true);
  const VkCommandBufferBeginInfo once{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,nullptr};
  for(unsigned run=0;run<2;++run){
   VkCommandBuffer sample{};
   assert(vkAllocateCommandBuffers(device,&ca,&sample)==VK_SUCCESS);
   assert(vkBeginCommandBuffer(sample,&once)==VK_SUCCESS);
   TintCmd recording{pool};
   beginPerfQueries(device,tracked,sample,recording);
   assert(!recording.perfQueries);
   recording.beginFlags=once.flags;
   for(unsigned i=0;i<100&&!recording.perfQueries;i++)beginPerfQueries(device,tracked,sample,recording);
   assert(recording.perfQueries&&tracked.perfPages.size()==1);
   {PerfGpuScope skin(sample,recording.perfQueries.get(),RenderPerf::GpuSkin);}
   {PerfGpuScope draw(sample,recording.perfQueries.get(),RenderPerf::GpuDraw);}
   assert(vkEndCommandBuffer(sample)==VK_SUCCESS);
   auto batch=submit;batch.pCommandBuffers=&sample;
   assert(vkQueueSubmit(queue,1,&batch,VK_NULL_HANDLE)==VK_SUCCESS);
   recording.perfQueries->submitted=true;
   assert(vkQueueWaitIdle(queue)==VK_SUCCESS);
   vkFreeCommandBuffers(device,pool,1,&sample);
   if(run)perf.configure(true,false);
   recording.forgetPins();
   assert(perf.samples[RenderPerf::GpuSkin]==(run?0:1)&&perf.samples[RenderPerf::GpuDraw]==(run?0:1));
  }
  perf.configure(false,false);
  std::cout<<"Vulkan performance diagnostics: PASS (timestamp sampling, page reuse, session isolation)"<<std::endl;
  state.commands.erase(cb);state.queues.erase(queue);state.devices.erase(device);
  std::cout<<"Vulkan timestamp scope: PASS (GPU query pair, resubmission, newer pose preserved, pool retired)"<<std::endl;
 }
 vkDestroyCommandPool(device,pool,nullptr);
 vkDestroyDescriptorPool(device,dev.pool,nullptr);
 for(auto& pair:dev.iniBuffers)releaseSkinBuffer(device,pair.second);
 for(auto& page:dev.skinGatePages){
  vkUnmapMemory(device,page->gpu.memory);releaseSkinBuffer(device,page->gpu);releaseSkinBuffer(device,page->arguments);
 }
 for(auto* b:{&source,&target}){vkUnmapMemory(device,b->memory);releaseSkinBuffer(device,*b);}
 for(unsigned i=0;i<2;++i){
  vkDestroyImageView(device,view[i],nullptr);vkDestroyImage(device,image[i],nullptr);vkFreeMemory(device,memory[i],nullptr);
 }
 vkUnmapMemory(device,pixels.memory);releaseSkinBuffer(device,pixels);
 vkDestroyPipeline(device,images.variant.handle,nullptr);
 vkDestroyPipelineLayout(device,images.variant.layout,nullptr);
 vkDestroyDescriptorSetLayout(device,images.variant.setLayout,nullptr);
 vkDestroyPipeline(device,variant.handle,nullptr);
 vkDestroyPipelineLayout(device,variant.layout,nullptr);
 vkDestroyDescriptorSetLayout(device,variant.setLayout,nullptr);
 vkDestroyDevice(device,nullptr);
 vkDestroyInstance(instance,nullptr);
}
