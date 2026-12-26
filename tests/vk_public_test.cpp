// Actual offscreen Vulkan commands. Only presentation is simulated, after the
// queue submission. Fixture aliases point at generated shaders, never the APK.
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <ctime>
#include <unistd.h>
extern "C" int DobbyCodePatch(void*,uint8_t*,uint32_t){return -1;}
#include "../app/src/main/cpp/vk_hook.cpp"

namespace {
constexpr unsigned extent=32;
void check(::VkResult status){
 if(status!=VK_SUCCESS){std::cerr<<"Vulkan result "<<status<<std::endl;std::abort();}
}
// Save exactly what the driver receives, including variants constructed on
// the pipeline worker. Benchmarks run without this test-only callback.
VKAPI_ATTR ::VkResult VKAPI_CALL saveModule(VkDevice device,const VkShaderModuleCreateInfo* info,
                                            const VkAllocationCallbacks* allocator,VkShaderModule* module){
 static std::atomic<unsigned> serial{0};
 const std::string root=std::getenv("GIBOX_TEST_MODULES");
 std::ofstream file(root+"/"+std::to_string(++serial)+".spv",std::ios::binary);
 file.write(reinterpret_cast<const char*>(info->pCode),info->codeSize);
 file.close();
 assert(file);
 return vkCreateShaderModule(device,info,allocator,module);
}
struct Pixel {float r,g,b,a;};
struct Buffer {VkBuffer value{};VkDeviceMemory memory{};void* map=nullptr;};
struct Image {VkImage value{};VkDeviceMemory memory{};VkImageView view{};};
struct Trial {
 std::string root;
 VkInstance instance{};VkPhysicalDevice physical{};VkPhysicalDeviceProperties properties{};
 VkDevice device{};VkQueue queue{};unsigned family=0;
 VkPhysicalDeviceMemoryProperties memory{};
 VkCommandPool pool{};VkCommandBuffer cb{};VkFence fence{};
 VkDescriptorPool descriptors{};VkDescriptorSetLayout setLayout{};VkPipelineLayout layout{};
 VkSampler sampler{};VkFramebuffer fb{};VkRenderPass pass{};
 VkRect2D area{{0,0},{extent,extent}};
 Image target{},depth{};
 Buffer depthRead{},scene{},vertices{};
 Buffer staging{},readback{};
 std::array<Image,11> images{};
 std::array<VkDescriptorSet,11> sets{};
 Buffer constants{},transfer{};
 unsigned stride=256,timestampBits=0;
 uint64_t allocationBytes=0;
 void bindUniform(Buffer& source){
  for(auto set:sets){
   const VkDescriptorBufferInfo range{source.value,stride,48};
   const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,7,0,1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
                                    nullptr,&range,nullptr};
   tintOnUpdateDescriptorSets(device,1,&write,0,nullptr);
  }
 }
 void value(unsigned index,float ratio){
  std::memcpy(static_cast<uint8_t*>(constants.map)+stride*(1+index)+36,&ratio,4);
 }
 std::vector<VkPipeline> pipelines;
 TintDevice& live(){return tintState().devices.at(device);}
 uint32_t memoryType(const VkMemoryRequirements& req,VkMemoryPropertyFlags want)const{
  for(uint32_t i=0;i<memory.memoryTypeCount;++i)
   if((req.memoryTypeBits&(1u<<i))&&(memory.memoryTypes[i].propertyFlags&want)==want)return i;
  throw std::runtime_error("No matching memory type");
 }
 Buffer buffer(size_t bytes,VkBufferUsageFlags use){
  Buffer b;
  const ::VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,nullptr,0,bytes,use,VK_SHARING_MODE_EXCLUSIVE,0,nullptr};
  check(vkCreateBuffer(device,&ci,nullptr,&b.value));
  VkMemoryRequirements req{};vkGetBufferMemoryRequirements(device,b.value,&req);
  allocationBytes+=req.size;
  const VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,nullptr,req.size,
   memoryType(req,VK_MEMORY_PROPERTY_HOST_COHERENT_BIT|VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)};
  check(vkAllocateMemory(device,&ai,nullptr,&b.memory));check(vkBindBufferMemory(device,b.value,b.memory,0));
  check(vkMapMemory(device,b.memory,0,bytes,0,&b.map));
  T().created(gpuHandle(b.value),bytes,use);T().bound(gpuHandle(b.value),gpuHandle(b.memory),0);
  T().mapped(gpuHandle(b.memory),0,bytes,b.map);
  return b;
 }
 void drop(Buffer& b){
  T().unmapped(gpuHandle(b.memory));T().destroyed(gpuHandle(b.value));
  vkUnmapMemory(device,b.memory);vkDestroyBuffer(device,b.value,nullptr);vkFreeMemory(device,b.memory,nullptr);
 }
 Image image(VkFormat format,uint32_t width,VkImageUsageFlags use){
  Image i;
  const VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,nullptr,0,VK_IMAGE_TYPE_2D,format,
   {width,width,1},1,1,VK_SAMPLE_COUNT_1_BIT,VK_IMAGE_TILING_OPTIMAL,use,VK_SHARING_MODE_EXCLUSIVE,0,nullptr,VK_IMAGE_LAYOUT_UNDEFINED};
  check(vkCreateImage(device,&ci,nullptr,&i.value));
  VkMemoryRequirements req{};vkGetImageMemoryRequirements(device,i.value,&req);
  allocationBytes+=req.size;
  const VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,nullptr,req.size,memoryType(req,0)};
  check(vkAllocateMemory(device,&ai,nullptr,&i.memory));check(vkBindImageMemory(device,i.value,i.memory,0));
  T().imageCreated(gpuHandle(i.value),width,width,1,1,1,1,format==VK_FORMAT_R8G8B8A8_UNORM?4:16,format,2,1,1,use);
  const VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,nullptr,0,i.value,VK_IMAGE_VIEW_TYPE_2D,
    format,{},{VkImageAspectFlags(format==VK_FORMAT_D32_SFLOAT?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT),0,1,0,1}};
  check(tintOnCreateImageView(device,&vi,nullptr,&i.view));return i;
 }
 void drop(Image& i){
  tintOnDestroyImageView(device,i.view,nullptr);
  T().imageDestroyed(gpuHandle(i.value));vkDestroyImage(device,i.value,nullptr);vkFreeMemory(device,i.memory,nullptr);
 }
 VkShaderModule module(const std::string& name){
  auto bytes=ms::read(root+"/"+name+".spv");
  const VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,nullptr,0,bytes.size(),
                                     reinterpret_cast<const uint32_t*>(bytes.data())};
  VkShaderModule result{};check(tintOnCreateShaderModule(device,&ci,nullptr,&result));return result;
 }
 VkPipeline pipeline(const std::string& name,const std::string& vertex="quad.vert",bool geometry=false,bool atlas=false,unsigned vertexStride=12){
  auto vert=module(vertex),frag=module(name);
  VkPipelineShaderStageCreateInfo stages[]={
   {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_VERTEX_BIT,vert,"main",nullptr},
   {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_FRAGMENT_BIT,frag,"main",nullptr}};
  VkPipelineVertexInputStateCreateInfo vi{};vi.sType=VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
  VkVertexInputBindingDescription vb{0,vertexStride,VK_VERTEX_INPUT_RATE_VERTEX};
  VkVertexInputAttributeDescription attr{0,0,VK_FORMAT_R32G32B32_SFLOAT,0};
  if(atlas)attr={2,0,VK_FORMAT_R32G32_SFLOAT,4};
  if(geometry||atlas){vi.vertexBindingDescriptionCount=1;vi.pVertexBindingDescriptions=&vb;
   vi.vertexAttributeDescriptionCount=1;vi.pVertexAttributeDescriptions=&attr;}
  VkPipelineDepthStencilStateCreateInfo ds{};ds.sType=VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
  ds.depthTestEnable=ds.depthWriteEnable=geometry;ds.depthCompareOp=VK_COMPARE_OP_LESS;
  VkPipelineInputAssemblyStateCreateInfo ia{};ia.sType=VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
  ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkViewport vp{0,0,extent,extent,0,1};
  VkPipelineViewportStateCreateInfo vs{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,nullptr,0,1,&vp,1,&area};
  VkPipelineRasterizationStateCreateInfo rs{};rs.sType=VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;rs.lineWidth=1;
  VkPipelineMultisampleStateCreateInfo msaa{};msaa.sType=VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
  msaa.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
  VkPipelineColorBlendAttachmentState blend{};blend.colorWriteMask=15;
  VkPipelineColorBlendStateCreateInfo cs{};cs.sType=VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
  cs.attachmentCount=1;cs.pAttachments=&blend;
  VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,nullptr,0,2,stages,&vi,&ia,nullptr,
     &vs,&rs,&msaa,&ds,&cs,nullptr,layout,pass,0,{},-1};
  VkPipeline result{};check(tintOnCreateGraphicsPipelines(device,{},1,&gp,nullptr,&result));
  tintOnDestroyShaderModule(device,vert,nullptr);tintOnDestroyShaderModule(device,frag,nullptr);
  pipelines.push_back(result);return result;
 }
 void begin(){
  check(vkResetCommandPool(device,pool,0));
  const VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,nullptr};
  check(vkBeginCommandBuffer(cb,&bi));T().beginCommands(gpuHandle(cb));tintBegin(cb,bi.flags);
 }
 void send(){
  check(tintOnEndCommandBuffer(cb));
  const VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO,nullptr,0,nullptr,nullptr,1,&cb,0,nullptr};
  check(vkQueueSubmit(queue,1,&si,fence));submittedCommand(queue,cb);
  check(vkWaitForFences(device,1,&fence,VK_TRUE,10000000000ull));check(vkResetFences(device,1,&fence));
 }
 void start(bool fresh=true){
  if(fresh)begin();
  VkClearValue clear[2]{};clear[1].depthStencil.depth=1;
  const VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,pass,fb,area,2,clear};
  vkCmdBeginRenderPass(cb,&info,VK_SUBPASS_CONTENTS_INLINE);
 }
 void draw(VkPipeline shader,unsigned texture,unsigned count=3,unsigned row=0){
  const uint32_t dynamic=stride*row;
  tintOnCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,shader);
  tintOnCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&sets.at(texture),1,&dynamic);
  resourceOnCmdDraw(cb,count,1,0,0);
 }
 const Pixel* finish(bool needDepth=false){
  vkCmdEndRenderPass(cb);
  const VkBufferImageCopy region{0,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{},{extent,extent,1}};
  vkCmdCopyImageToBuffer(cb,target.value,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,readback.value,1,&region);
  if(needDepth){
   auto z=region;z.imageSubresource.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;
   vkCmdCopyImageToBuffer(cb,depth.value,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,depthRead.value,1,&z);
  }
  const VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT};
  vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&host,0,nullptr,0,nullptr);
  send();return static_cast<const Pixel*>(readback.map);
 }
 void present(){check(logicOnQueuePresent(queue,nullptr));}
 bool initialize(const std::string& folder){
  root=folder;
  const VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO,nullptr,"GIBox public tests",1,nullptr,0,VK_API_VERSION_1_1};
  const VkInstanceCreateInfo ic{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,nullptr,0,&app,0,nullptr,0,nullptr};
  if(vkCreateInstance(&ic,nullptr,&instance)!=VK_SUCCESS)return false;
  uint32_t n=0;check(vkEnumeratePhysicalDevices(instance,&n,nullptr));if(!n)return false;
  std::vector<VkPhysicalDevice> devices(n);check(vkEnumeratePhysicalDevices(instance,&n,devices.data()));
  physical=devices.front();vkGetPhysicalDeviceProperties(physical,&properties);vkGetPhysicalDeviceMemoryProperties(physical,&memory);
  std::cout<<"Public Vulkan device "<<properties.deviceName<<std::endl;
  vkGetPhysicalDeviceQueueFamilyProperties(physical,&n,nullptr);
  std::vector<VkQueueFamilyProperties> families(n);vkGetPhysicalDeviceQueueFamilyProperties(physical,&n,families.data());
  while(family<n&&!(families[family].queueFlags&VK_QUEUE_GRAPHICS_BIT))++family;
  if(family==n)return false;
  timestampBits=families[family].timestampValidBits;
  const float priority=1;
  const VkDeviceQueueCreateInfo qc{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,nullptr,0,family,1,&priority};
  uint32_t countExt=0;check(vkEnumerateDeviceExtensionProperties(physical,nullptr,&countExt,nullptr));
  std::vector<VkExtensionProperties> extensions(countExt);check(vkEnumerateDeviceExtensionProperties(physical,nullptr,&countExt,extensions.data()));
  const char* multi=VK_EXT_MULTI_DRAW_EXTENSION_NAME;
  VkPhysicalDeviceMultiDrawFeaturesEXT batch{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_FEATURES_EXT,nullptr,VK_FALSE};
  if(std::any_of(extensions.begin(),extensions.end(),[&](const auto& e){return !std::strcmp(e.extensionName,multi);})){
   VkPhysicalDeviceFeatures2 features{};features.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;features.pNext=&batch;
   vkGetPhysicalDeviceFeatures2(physical,&features);
  }
  const VkDeviceCreateInfo dc{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,batch.multiDraw?&batch:nullptr,0,1,&qc,0,nullptr,
                              batch.multiDraw?1u:0u,batch.multiDraw?&multi:nullptr,nullptr};
  check(vkCreateDevice(physical,&dc,nullptr,&device));vkGetDeviceQueue(device,family,0,&queue);
  gpuCmdDrawIndirect=vkCmdDrawIndirect;
  if(batch.multiDraw)gpuCmdDrawMultiEXT=reinterpret_cast<PFN_vkCmdDrawMultiEXT>(vkGetDeviceProcAddr(device,"vkCmdDrawMultiEXT"));
  #define LOAD(F) tint##F=vk##F
  LOAD(CreateImageView);LOAD(DestroyImageView);LOAD(CreateDescriptorSetLayout);LOAD(DestroyDescriptorSetLayout);
  LOAD(CreatePipelineLayout);LOAD(DestroyPipelineLayout);LOAD(AllocateDescriptorSets);LOAD(UpdateDescriptorSets);
  LOAD(CreateShaderModule);LOAD(DestroyShaderModule);LOAD(CreateGraphicsPipelines);LOAD(DestroyPipeline);
  if(std::getenv("GIBOX_TEST_MODULES"))tintCreateShaderModule=saveModule;
  LOAD(CreateDescriptorPool);
  LOAD(AllocateCommandBuffers);LOAD(FreeCommandBuffers);
  LOAD(CmdBindPipeline);LOAD(CmdBindDescriptorSets);
  #undef LOAD
  #define UP(F) up##F=vk##F
  UP(EndCommandBuffer);UP(CreateBuffer);UP(GetBufferMemoryRequirements);UP(AllocateMemory);UP(BindBufferMemory);UP(MapMemory);
  UP(GetPhysicalDeviceProperties);UP(GetPhysicalDeviceFormatProperties);
  UP(UnmapMemory);UP(DestroyBuffer);UP(FreeMemory);UP(CmdPipelineBarrier);
  #undef UP
  gpuCreateEvent=vkCreateEvent;gpuDestroyEvent=vkDestroyEvent;gpuGetEventStatus=vkGetEventStatus;
  gpuCmdSetEvent=vkCmdSetEvent;gpuResetEvent=vkResetEvent;
  cmdCopyBuffer=+[](void* raw,uint64_t a,uint64_t b,uint32_t count,const ms::vkcap::Copy* copies){
   vkCmdCopyBuffer(static_cast<VkCommandBuffer>(raw),reinterpret_cast<VkBuffer>(uintptr_t(a)),
                   reinterpret_cast<VkBuffer>(uintptr_t(b)),count,reinterpret_cast<const VkBufferCopy*>(copies));
  };
  gpuDestroyRenderPass=vkDestroyRenderPass;gpuCmdCopyBufferToImage=vkCmdCopyBufferToImage;gpuCmdDraw=vkCmdDraw;
  logicQueuePresent=+[](VkQueue,const VkPresentInfoKHR*){return VK_SUCCESS;};
  auto& t=T();t.enabled=true;t.renderTextures=true;t.hotReload=true;t.probeOnly=true;
  t.allForms=false;ms::vkhook::configureVulkanProbes({});
  ms::vkhook::stageVulkanRegistry(root,{},{});ms::vkhook::publishVulkanRegistry(true,{},{}, "original");
  assert(publicObservers&&texturePrograms.empty()&&sharedSkins.empty());
  auto& dev=tintState().devices[device];dev.upload.queued=true;dev.upload.usedFamily=family;
  dev.shaders.physical=physical;dev.upload.memory=memory;dev.trackedBufferWriters=true;
  dev.catalogVersion=t.registryVersion;tintState().queues[queue]={device,family};
  const VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,nullptr,0,family};
  check(vkCreateCommandPool(device,&pc,nullptr,&pool));
  const VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
  check(vkAllocateCommandBuffers(device,&ai,&cb));
  dev.unprotectedPools.insert(pool);dev.families[pool]=family;
  tintState().commands.emplace(cb,std::make_pair(device,TintCmd{pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY}));
  const VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,nullptr,0};check(vkCreateFence(device,&fi,nullptr,&fence));
  const VkAttachmentDescription color{0,VK_FORMAT_R32G32B32A32_SFLOAT,VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_STORE,
   VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
  const VkAttachmentReference ref{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  auto depthAttachment=color;depthAttachment.format=VK_FORMAT_D32_SFLOAT;
  const VkAttachmentDescription attachments[]{color,depthAttachment};
  const VkAttachmentReference z{1,VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
  const VkSubpassDescription sub{0,VK_PIPELINE_BIND_POINT_GRAPHICS,0,nullptr,1,&ref,nullptr,&z,0,nullptr};
  constexpr auto writes=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
  constexpr auto stages=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
  const VkSubpassDependency deps[]{
   {VK_SUBPASS_EXTERNAL,0,VK_PIPELINE_STAGE_TRANSFER_BIT,stages,VK_ACCESS_TRANSFER_READ_BIT,writes,0},
   {0,VK_SUBPASS_EXTERNAL,stages,VK_PIPELINE_STAGE_TRANSFER_BIT,writes,VK_ACCESS_TRANSFER_READ_BIT,0}};
  const VkRenderPassCreateInfo rpc{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,nullptr,0,2,attachments,1,&sub,2,deps};
  check(vkCreateRenderPass(device,&rpc,nullptr,&pass));
  target=image(color.format,extent,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
  depth=image(VK_FORMAT_D32_SFLOAT,extent,VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
  depthRead=buffer(extent*extent*sizeof(float),VK_BUFFER_USAGE_TRANSFER_DST_BIT);
  const VkImageView views[]{target.view,depth.view};
  const VkFramebufferCreateInfo fbc{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,nullptr,0,pass,2,views,extent,extent,1};
  check(vkCreateFramebuffer(device,&fbc,nullptr,&fb));
  readback=buffer(extent*extent*sizeof(Pixel),VK_BUFFER_USAGE_TRANSFER_DST_BIT);
  const VkDescriptorSetLayoutBinding binding{5,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,2,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr};
  const VkDescriptorSetLayoutBinding bindings[]{binding,{7,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
   {8,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_VERTEX_BIT,nullptr}};
  const VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,3,bindings};
  check(tintOnCreateDescriptorSetLayout(device,&sl,nullptr,&setLayout));
  const VkPipelineLayoutCreateInfo lc{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&setLayout,0,nullptr};
  check(tintOnCreatePipelineLayout(device,&lc,nullptr,&layout));
  const VkDescriptorPoolSize count[]={{binding.descriptorType,unsigned(sets.size())*2},{bindings[1].descriptorType,unsigned(sets.size())},
   {bindings[2].descriptorType,unsigned(sets.size())}};
  const VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,unsigned(sets.size()),3,count};
  check(vkCreateDescriptorPool(device,&dp,nullptr,&descriptors));
  VkSamplerCreateInfo sp{};sp.sType=VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  check(vkCreateSampler(device,&sp,nullptr,&sampler));
  staging=buffer(images.size()*64,VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
  begin();
  for(unsigned k=0;k<images.size();++k){
   auto& i=images[k];i=image(VK_FORMAT_R8G8B8A8_UNORM,4,VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT);
   std::fill_n(static_cast<uint32_t*>(staging.map)+16*k,16,0xff33ff01u+k);
   if(k==9)for(unsigned i=0;i<16;++i)if(i%4>=2)static_cast<uint32_t*>(staging.map)[16*k+i]=0xff33ff50;
   VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,0,VK_ACCESS_TRANSFER_WRITE_BIT,VK_IMAGE_LAYOUT_UNDEFINED,
    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,i.value,{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}};
   vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
   const VkBufferImageCopy copy{k*64,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{},{4,4,1}};
   resourceOnCmdCopyBufferToImage(cb,staging.value,i.value,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&copy);
   barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;barrier.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
   barrier.oldLayout=barrier.newLayout;barrier.newLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
   const VkDescriptorSetAllocateInfo sa{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,descriptors,1,&setLayout};
   check(tintOnAllocateDescriptorSets(device,&sa,&sets[k]));
   const VkDescriptorImageInfo descriptorsForDraw[]={{sampler,images[0].view,barrier.newLayout},{sampler,i.view,barrier.newLayout}};
   const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,sets[k],5,0,2,binding.descriptorType,
                                   descriptorsForDraw,nullptr,nullptr};
   tintOnUpdateDescriptorSets(device,1,&write,0,nullptr);
  }
  send();
  stride=std::max<uint32_t>(256,properties.limits.minUniformBufferOffsetAlignment);
  constants=buffer(8*stride,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
  T().allocatedCoherent(gpuHandle(constants.memory));
  transfer=buffer(8*stride,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT);
  std::memset(constants.map,0,stride*8);
  bindUniform(constants);
  scene=buffer(256,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);std::memset(scene.map,0,256);
  const VkDescriptorBufferInfo range{scene.value,0,256};
  for(auto set:sets){
   const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,8,0,1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                    nullptr,&range,nullptr};
   tintOnUpdateDescriptorSets(device,1,&write,0,nullptr);
  }
  constexpr float r=0.1875f;
  const float mesh[]={-r,-r,0,r,-r,0,-r,r,0,-r,r,0,r,-r,0,r,r,0};
  vertices=buffer(sizeof(mesh),VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
  std::memcpy(vertices.map,mesh,sizeof(mesh));
  return true;
 }
 void destroy(){
  vkDestroyFence(device,fence,nullptr);vkDestroyCommandPool(device,pool,nullptr);
  if(live().pool)vkDestroyDescriptorPool(device,live().pool,nullptr);
  for(auto& item:live().shaders.cached)customShader::release(device,shaderBuildApi(),item.second.variant);
  live().shaders.cached.clear();
  for(auto& entry:live().iniBuffers)releaseSkinBuffer(device,entry.second);
  for(auto p:pipelines)tintOnDestroyPipeline(device,p,nullptr);
  vkDestroyFramebuffer(device,fb,nullptr);vkDestroyRenderPass(device,pass,nullptr);
  vkDestroySampler(device,sampler,nullptr);vkDestroyDescriptorPool(device,descriptors,nullptr);
  tintOnDestroyPipelineLayout(device,layout,nullptr);tintOnDestroyDescriptorSetLayout(device,setLayout,nullptr);
  for(auto& i:images)drop(i);
  drop(depth);drop(depthRead);drop(vertices);drop(scene);drop(target);drop(staging);drop(readback);drop(constants);drop(transfer);
  for(auto& page:live().publicSamples.pages)releasePublicPage(device,*page);
  vkDestroyDevice(device,nullptr);vkDestroyInstance(instance,nullptr);
 }
};
// Fixed offscreen schedule. Timing and waits are exclusively test-side.
// Present runs the real public CPU phase without a window-system swapchain.
void measure(Trial& gpu,const std::string& mode){
 const bool disabled=mode=="off",diagnostic=mode=="trace";
 assert(disabled||diagnostic||mode=="on");
 const std::vector<std::string> mods{"SharedConsumer"};
 ms::vkhook::stageVulkanRegistry(gpu.root,mods,{});
 for(const auto& event:ms::vkhook::publishVulkanRegistry(!disabled,mods,{},"original"))std::cerr<<event<<std::endl;
 gpu.live().catalogVersion=T().registryVersion;
 if(!disabled){
  assert(texturePrograms.size()==1&&texturePrograms.front().original);
  const auto& program=texturePrograms.front();
  assert(program.original->publicIni&&program.original->presentPre);
  auto& running=gpu.live().textureLogic[{textureKey(0),true}];
  syncTextureLogic(gpu.live(),running,program,0,true);
 }
 static unsigned dispatches=0;
 upCmdDispatch=+[](VkCommandBuffer cmd,uint32_t x,uint32_t y,uint32_t z){++dispatches;vkCmdDispatch(cmd,x,y,z);};
 gpuCmdDispatchIndirect=+[](VkCommandBuffer cmd,VkBuffer buf,VkDeviceSize offset){++dispatches;vkCmdDispatchIndirect(cmd,buf,offset);};
 const auto shader=gpu.pipeline("sample0.frag");
 const auto unrelated=gpu.pipeline("sample7.frag");
 constexpr unsigned warm=100,frames=800,draws=32;
 const unsigned bits=gpu.timestampBits;
 VkQueryPool queries{};
 if(bits){
  const VkQueryPoolCreateInfo pool{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,nullptr,0,VK_QUERY_TYPE_TIMESTAMP,2,0};
  check(vkCreateQueryPool(gpu.device,&pool,nullptr,&queries));
 }
 const auto micros=[](){
  timespec time{};
  if(clock_gettime(CLOCK_THREAD_CPUTIME_ID,&time))std::abort();
  return time.tv_sec*1e6+time.tv_nsec*.001;
 };
 const auto resident=[](){
  long total=0,used=0;
  if(auto* f=std::fopen("/proc/self/statm","r")){
   if(std::fscanf(f,"%ld %ld",&total,&used)!=2)used=0;
   std::fclose(f);
  }
  return used*sysconf(_SC_PAGESIZE)/1024;
 };
 std::vector<double> present,graphics,record;
 for(auto* samples:{&present,&graphics,&record})samples->reserve(frames);
 unsigned retained=0;
 const auto before=resident();
 for(unsigned frame=0;frame<warm+frames;frame++){
  if(diagnostic&&(frame%120)==0){T().publicWindow(frame);retained+=unsigned(T().takeShaderDraws().size());}
  const auto start=micros();
  gpu.begin();
  if(queries){
   vkCmdResetQueryPool(gpu.cb,queries,0,2);
   vkCmdWriteTimestamp(gpu.cb,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,queries,0);
  }
  gpu.start(false);
  for(unsigned i=0;i<draws;++i)gpu.draw(i==draws-1?shader:unrelated,i==draws-1?0:9);
  vkCmdEndRenderPass(gpu.cb);
  if(queries)vkCmdWriteTimestamp(gpu.cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,queries,1);
  const auto recorded=micros()-start;
  gpu.send();
  const auto then=micros();
  gpu.present();
  const auto elapsed=micros()-then;
  if(frame<warm)continue;
  present.push_back(elapsed);record.push_back(recorded);
  if(queries){
   uint64_t stamp[2]{};
   check(vkGetQueryPoolResults(gpu.device,queries,0,2,sizeof stamp,stamp,sizeof(uint64_t),VK_QUERY_RESULT_64_BIT));
   const auto mask=bits<64?(uint64_t(1)<<bits)-1:~uint64_t(0);
   graphics.push_back(double((stamp[1]-stamp[0])&mask)*double(gpu.properties.limits.timestampPeriod)/1000.);
  }
 }
 if(!disabled){
  auto& engine=gpu.live().textureLogic.at({textureKey(0),true}).engine();
  const auto* count=engine.privateGlobal("$frames",texturePrograms.front().original->mainNs);
  assert(count&&count->value==warm+frames);
 }else{assert(gpu.live().textureLogic.empty());}
 if(queries)vkDestroyQueryPool(gpu.device,queries,nullptr);
 if(diagnostic)retained+=unsigned(T().takeShaderDraws().size());
 const auto stats=[](std::vector<double>& samples){
  if(samples.empty())return std::string("null");
  std::sort(samples.begin(),samples.end());
  double sum=0;for(double n:samples)sum+=n;
  return "["+std::to_string(sum/samples.size())+","+std::to_string(samples[samples.size()/2])+","+
         std::to_string(samples[(samples.size()*95-1)/100])+"]";
 };
 std::cout<<"BENCH {\"mode\":\""<<mode<<"\",\"frames\":"<<frames<<",\"warmup\":"<<warm<<",\"drawsPerFrame\":"<<draws
          <<",\"times\":\"mean,median,p95\",\"presentCpuUs\":"<<stats(present)<<",\"recordCpuUs\":"<<stats(record)
          <<",\"gpuUs\":"<<stats(graphics)<<",\"variants\":"<<gpu.live().shaders.cached.size()
          <<",\"dispatches\":"<<dispatches<<",\"captures\":"<<retained<<",\"readbacks\":"<<gpu.live().publicSamples.transfers
          <<",\"readbackBytes\":"<<gpu.live().publicSamples.transfers*4<<",\"gpuAllocBytes\":"<<gpu.allocationBytes
          <<",\"rssStartKiB\":"<<before<<",\"rssEndKiB\":"<<resident()<<"}"<<std::endl;
}
void tracking(Trial& gpu){
 std::array<VkPipeline,8> shaders{};
 for(unsigned i=0;i<shaders.size();++i)shaders[i]=gpu.pipeline("sample"+std::to_string(i)+".frag");
 for(const auto& message:T().takeTextureEvents())std::cerr<<message.first<<" "<<message.second<<std::endl;
 std::cout<<"public shader variants "<<publicObservers->fragments.size()<<" captured "<<gpu.live().shaders.originals.size()<<" verified "<<gpu.live().shaders.verifiedFragments.size()<<std::endl;
 assert(gpu.live().shaders.verifiedFragments.size()==7);
 assert(publicObservers->observationScopes.count("global\\tracking"));
 auto engine=publicLogic(gpu.live(),publicObservers);
 migoto::Engine first,second;first.linkPublic(engine);second.linkPublic(engine);
 auto read=[&](const std::string& name){return engine->globals.at("$\\global\\tracking\\"+name).value;};
 auto expect=[&](int state){
  int bits=0;
  for(auto key:{"climbing","gliding","raining","wet","swimming","underwater"})bits=2*bits+(read(key)!=0);
  if(bits!=state)std::cerr<<"tracking frame "<<engine->frameNumber<<" expected="<<state<<" got="<<bits<<std::endl;
  assert(bits==state);
  for(auto* mod:{&first,&second}){
   assert(mod->global("$swimming","global\\tracking")==engine->global("$swimming","global\\tracking"));
   assert(mod->global("$climbing","global\\tracking")->value==bool(bits&32));
  }
  for(auto key:{"underwatercheck","swimmingcheck","wetcheck","statuscheck","raincheck","jumpupiconcheck","dropdowniconcheck"})assert(!read(key));
 };
 unsigned draws=0;
 const auto frame=[&](std::initializer_list<std::pair<unsigned,unsigned>> calls,int state){
  gpu.start();
  for(const auto& [shader,tex]:calls){gpu.draw(shaders.at(shader),tex);++draws;}
  auto data=gpu.finish();
  if(calls.size()){
   const auto [shader,tex]=*(calls.end()-1);
   for(unsigned i=0;i<extent*extent;++i){
    assert(std::abs(data[i].r-(tex+1)/255.f)<1e-5f&&std::abs(data[i].g-(shader+1)/16.f)<1e-5f);
   }
  }else assert(data[0].a==0);
  gpu.present();expect(state);
 };
 constexpr int underwater=1,swim=2,wet=4,rain=8,glide=16,climb=32;
 gpu.present();expect(0); // Upload is not a draw.
 T().publicWindow(0);
 gpu.start();gpu.draw(shaders[0],0);vkCmdEndRenderPass(gpu.cb);check(vkEndCommandBuffer(gpu.cb));
 gpu.present();expect(0); // Recorded and discarded.
 assert(gpu.live().trackingSeen.empty());
 const auto dropped=T().takeShaderDraws();
 assert(dropped.size()==1&&dropped.front().evidence&&!dropped.front().evidence->recording->submitUs.load());
 T().publicWindow(8);
 gpu.start();gpu.draw(shaders[0],0,0);gpu.finish();gpu.present();expect(0);
 frame({{7,0},{0,9},{2,8}},0); // Wrong shader, wrong element, wrong sampler pair.
 frame({{0,0}},swim|wet);frame({{6,1}},swim|wet);
 assert(gpu.live().trackingSeen.size()==1);
 frame({{1,5}},underwater|swim|wet);assert(read("wettimeout")==30);
 for(unsigned i=0;i<30;++i){
  // Frame count, not elapsed seconds, controls the timeout.
  gpu.live().logicEpoch-=std::chrono::milliseconds(i%2==0?750:2);
  frame({{0,4}},i<29?wet:0);assert(read("wettimeout")==29-i);
 }
 frame({{2,8},{0,4}},0);assert(gpu.live().trackingSeen.size()==2);
 frame({{2,7},{0,4}},wet);assert(gpu.live().trackingSeen.size()==3);
 frame({{2,6},{0,4}},wet);frame({{3,7},{0,4}},wet);frame({{2,6}},0);
 assert(gpu.live().trackingSeen.size()==4);
 frame({{4,8}},rain);frame({{5,8},{0,3}},rain|glide);frame({{0,2},{0,3}},climb);
 // The mobile jump icon is also visible on land. Only the two icons
 // together in one Present interval mean climbing, in either draw order.
 frame({{0,2}},0);frame({{0,3}},glide);frame({{0,3},{0,2}},climb);
 frame({{0,2}},0);frame({{0,3},{1,5},{4,8}},glide|swim|underwater|wet|rain);
 frame({},0);frame({{0,0},{0,0}},swim|wet);frame({},0);
 assert(T().publicAudit.panelText().find("seen:6")!=std::string::npos);
 // A shared image must not trigger the elemental status rule when the
 // submitted triangle actually samples the unrelated right-hand sprite.
 {
  const auto shader=gpu.pipeline("atlas.frag","atlas.vert",false,true);
  auto uv=gpu.buffer(36,VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
  T().allocatedCoherent(gpuHandle(uv.memory));
  auto sprite=[&](float x,bool status){
   const float data[]={0,x,.1f,0,x+.2f,.1f,0,x,.4f};
   std::memcpy(uv.map,data,sizeof data);
   gpu.start();gpu.draw(shaders[2],6);
   const VkDeviceSize offset=0;
   vkCmdBindVertexBuffers(gpu.cb,0,1,&uv.value,&offset);
   T().bindVertex(gpuHandle(gpu.cb),0,gpuHandle(uv.value),0);
   gpu.draw(shader,9);
   const auto* pixels=gpu.finish();
   assert(std::abs(pixels[0].r-(status?10:80)/255.f)<1e-5f);
   assert(bool(read("statuscheck"))==status);
   gpu.present();expect(status?wet:0);
  };
  sprite(.1f,true);sprite(.6f,false);sprite(.1f,true);
  const auto events=T().publicAudit.snapshot(0).entries;
  for(const char* conditions:{"droplets=1 statusIcon=0","droplets=1 statusIcon=1","jump=1 down=1","jump=0 down=1"}){
   assert(std::any_of(events.begin(),events.end(),[&](const auto& e){
    return e.kind=="tracking-inputs"&&e.detail.find(conditions)!=std::string::npos;
   }));
  }
  gpu.drop(uv);T().freedMemory(gpuHandle(uv.memory));
  frame({},0);
 }
 // Lose the generation between the command recording and submission. Keep
 // the device object alive for the GPU, but discard its tracker identity.
 gpu.start();gpu.draw(shaders[0],0);
 const auto& firstImage=gpu.images.front();
 T().viewDestroyed(gpuHandle(firstImage.view));
 T().imageView(gpuHandle(firstImage.view),gpuHandle(firstImage.value),0,0);
 assert(gpu.finish()[0].a==1);gpu.present();expect(0);
 std::cout<<"Tracking offscreen PASS: 9 rules + mixed atlas, 6 shaders, 8 variants, "<<draws+6
          <<" draws with sampled color and submitted Present state"<<std::endl;
}
void health(Trial& gpu){
 auto bar=gpu.pipeline("bar.frag"),other=gpu.pipeline("unrelated.frag");
 auto& dev=gpu.live();
 auto e=publicLogic(dev,publicObservers);
 auto& samples=dev.publicSamples;
 assert(dev.shaders.verifiedFragments.count(bar)&&!dev.shaders.verifiedFragments.count(other));
 const auto& proof=dev.shaders.verifiedFragments.at(bar)->evidence;
 // Independently verify that the output's red channel alone isn't proof:
 // only a scalar controlling the actual threshold may be used.
 const auto& module=dev.shaders.originals.at(other)->stages[1].module;
 auto wrong=proof;wrong.module.bytes=module->code.size()*4;
 wrong.module.crc32c=*module->capturedHash;
 wrong.module.crc32=ms::crc32(reinterpret_cast<const uint8_t*>(module->code.data()),wrong.module.bytes);
 assert(!customShader::evidence::verified(wrong,module->code,"main",wrong.module.crc32c));
 wrong.fields[0].byte=32;
 assert(customShader::evidence::verified(wrong,module->code,"main",wrong.module.crc32c));
 migoto::Engine mod,also;
 for(auto* app:{&mod,&also}){
  app->linkPublic(e);
  app->load({{"",R"ini(
[CommandListRequest]
$\global\HealthBar\HPActive = 1
)ini"}},true);app->start();
 }
 auto activate=[&](bool active=true,double seconds=2){
  e->setFrameTime(seconds);
  if(active){
   for(auto* app:{&mod,&also}){const auto error=app->observe("CommandListRequest",{},false);if(!error.empty())std::cerr<<error<<std::endl;assert(error.empty());}
  }
  assert(e->global("$hpactive","global\\healthbar")->value==active);
 };
 const auto read=[&](const char* name){return e->global(name,"global\\healthbar")->value;};
 const auto expect=[&](float value,float total){
  gpu.present();
  if(std::abs(read("$health")-value)>1e-5||read("$total")!=total){
   std::cerr<<"health frame "<<e->frameNumber<<" HP="<<read("$health")<<" expected="<<value
            <<" total="<<read("$total")<<" expected="<<total<<" status="<<samples.status<<std::endl;
   for(auto& x:T().takeTextureEvents())std::cerr<<x.first<<" "<<x.second<<std::endl;
  }
  assert(std::abs(read("$health")-value)<=1e-5&&read("$total")==total);
  assert(read("$barcount")==0&&read("$hpactive")==0&&read("$bondoflifeactive")==0);
  assert(also.global("$health","global\\healthbar")==mod.global("$health","global\\healthbar"));
 };
 auto fill=[&](float ratio){
  gpu.value(0,0.875f);gpu.value(1,ratio);
  gpu.start();gpu.draw(other,9);gpu.draw(bar,9);gpu.draw(bar,9,3,1);
  const auto* pixels=gpu.finish();
  for(unsigned i=0;i<extent*extent;++i){
   assert(std::abs(pixels[i].r-ratio)<=1e-5f);
   assert(pixels[i].g==float(((i%extent)+0.5f)/extent<=ratio));
  }
 };
 // Record both values deliberately. The preceding Tracking window can still
 // be open on fast devices, so its expiry must not determine our expectation.
 T().publicWindow(15);
 activate(false);gpu.start();gpu.draw(other,10);assert(gpu.finish()[0].b==0.f);
 assert(!read("$bondoflifeactive"));expect(-1,0);
 const float mode=1.f;
 std::memcpy(static_cast<uint8_t*>(gpu.constants.map)+gpu.stride+4,&mode,4);
 T().publicWindow(16);
 activate(false);fill(.75f);expect(-1,2);assert(!samples.transfers);
 assert(T().publicAudit.panelText().find("HPActive:0 idle")!=std::string::npos);
 bool submittedRatio=false;unsigned submittedModes=0;
 for(const auto& draw:T().takeShaderDraws())if(draw.evidence&&draw.evidence->recording->submitUs.load()){
  if(draw.evidence->waterMode){
   const auto& field=*draw.evidence->waterMode;
   assert(field.slot.binding==7&&field.slot.set==0&&field.byte==4&&draw.evidence->pipeline==gpuHandle(other));
   for(const auto& b:draw.evidence->bindings)if(b.slot==field.slot&&b.uniform){
    assert(std::string_view(b.uniform->source)=="coherent-submit");
    const auto& label=draw.evidence->window->label;
    assert(label=="public-15"||label=="public-16");
    assert(b.uniform->words.at(field.byte/4)==(label=="public-15"?0u:0x3f800000u));
    submittedModes|=label=="public-15"?1u:2u;
   }
  }
  for(const auto& b:draw.evidence->bindings)if(b.slot.binding==7&&b.dynamic==gpu.stride&&b.uniform){
   assert(std::string_view(b.uniform->source)=="coherent-submit");
   assert(b.uniform->words.at(9)==0x3f400000u);
   submittedRatio=true;
  }
 }
 assert(submittedRatio&&submittedModes==3);
 activate(true,1);fill(.5f);expect(-1,2); // Original UpdateRate expression is false.
 assert(T().publicAudit.panelText().find("HPActive:1 requested")!=std::string::npos);
 for(float ratio:{0.f,.25f,.5f,.75f,1.f}){
  activate();fill(ratio);expect(ratio,2);
 }
 assert(samples.transfers==0&&samples.accepted==5);
 // Previous total = 2, now a third bar. A changing roster cannot publish
 // the previous active index. Next frame has an extra bar after the player.
 for(unsigned i=0;i<2;++i){
  activate();gpu.value(0,.125f);gpu.value(1,.625f);gpu.value(2,.25f);
  gpu.start();gpu.draw(gpu.pipelines.front(),10); // TextureOverrideBondOfLifeIcon
  for(unsigned row=0;row<3;++row)gpu.draw(bar,9,3,row);
  gpu.finish();assert(read("$bondoflifeactive")==1);expect(i?.625f:1.f,3);
 }
 activate();fill(.75f);expect(.625f,2);
 activate();fill(.75f);expect(.75f,2);
 // Copy the UBO from coherent staging memory and use the exact dynamic view.
 gpu.bindUniform(gpu.transfer);gpu.value(1,.375f);
 activate();gpu.begin();
 const ms::vkcap::Copy region{0,0,gpu.stride*8};
 onCmdCopyBuffer(gpu.cb,gpuHandle(gpu.constants.value),gpuHandle(gpu.transfer.value),1,&region);
 const VkMemoryBarrier visible{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_UNIFORM_READ_BIT};
 vkCmdPipelineBarrier(gpu.cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,0,1,&visible,0,nullptr,0,nullptr);
 gpu.start(false);gpu.draw(bar,9);gpu.draw(bar,9,3,1);
 assert(gpu.finish()[0].r==.375f);expect(.375f,2);assert(!samples.transfers);
 // A fresh recording has no CPU write provenance. The transfer destination
 // remains mapped to catch any accidental read through the old host pointer.
 activate(false);gpu.start();gpu.draw(bar,9);gpu.draw(bar,9,3,1);
 gpu.finish();expect(.375f,2);assert(!samples.transfers&&samples.pages.empty());
 const float fraction=.8125f;
 gpu.begin();
 vkCmdUpdateBuffer(gpu.cb,gpu.transfer.value,gpu.stride*2+36,4,&fraction);
 T().updated(gpuHandle(gpu.cb),gpuHandle(gpu.transfer.value),gpu.stride*2+36,4,&fraction);
 vkCmdPipelineBarrier(gpu.cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,0,1,&visible,0,nullptr,0,nullptr);
 gpu.send();
 activate();gpu.start();gpu.draw(bar,9);gpu.draw(bar,9,3,1);
 assert(gpu.finish()[0].r==fraction);expect(fraction,2);
 assert(samples.transfers==2&&samples.pages.size()==1);
 // The game's next CB only knows about its fragment read. It can overwrite
 // the same UBO without a host wait. Our copy must observe the *old* bar.
 activate();gpu.start();gpu.draw(bar,9);gpu.draw(bar,9,3,1);
 vkCmdEndRenderPass(gpu.cb);check(tintOnEndCommandBuffer(gpu.cb));
 VkCommandBuffer update{};
 const VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,gpu.pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
 check(tintOnAllocateCommandBuffers(gpu.device,&ai,&update));
 const VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,nullptr};
 check(vkBeginCommandBuffer(update,&bi));T().beginCommands(gpuHandle(update));tintBegin(update,bi.flags);
 vkCmdPipelineBarrier(update,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,0,nullptr);
 const float next=.3125f;
 vkCmdUpdateBuffer(update,gpu.transfer.value,gpu.stride*2+36,4,&next);
 T().updated(gpuHandle(update),gpuHandle(gpu.transfer.value),gpu.stride*2+36,4,&next);
 vkCmdPipelineBarrier(update,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,0,1,&visible,0,nullptr,0,nullptr);
 check(tintOnEndCommandBuffer(update));
 const VkCommandBuffer batch[]{gpu.cb,update};
 const VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO,nullptr,0,nullptr,nullptr,2,batch,0,nullptr};
 check(vkQueueSubmit(gpu.queue,1,&si,gpu.fence));
 for(auto command:batch)submittedCommand(gpu.queue,command);
 check(vkWaitForFences(gpu.device,1,&gpu.fence,VK_TRUE,10000000000ull));check(vkResetFences(gpu.device,1,&gpu.fence));
 expect(fraction,2);tintOnFreeCommandBuffers(gpu.device,gpu.pool,1,&update);
 activate();gpu.start();gpu.draw(bar,9);gpu.draw(bar,9,3,1);
 assert(gpu.finish()[0].r==next);expect(next,2);
 assert(samples.transfers==6&&samples.pages.size()==1);
 // Invalidate before Present. No later frame may receive this sample.
 const auto before=samples.accepted;
 activate();gpu.start();gpu.draw(bar,9);gpu.draw(bar,9,3,1);
 gpu.finish();gpu.bindUniform(gpu.constants);expect(next,2);
 assert(before==samples.accepted&&samples.pending.empty()&&samples.pages.size()==1);
 activate(false);fill(.125f);expect(next,2);
 std::cout<<"HealthBar offscreen PASS: 5 ratios, dynamic offsets, changed order, extra bars, copies, CPU and GPU; samples="
          <<samples.accepted<<" rejected="<<samples.rejected<<" transfers="<<samples.transfers<<" bytes="<<4*samples.transfers<<std::endl;
}
// Exercise the actual distributable INI. If supplied, also load a package
// generated through the Java importer and the real per-MOD Vulkan registry.
void probeIni(migoto::Engine& engine,const std::string& ns,uint32_t ib,unsigned first){
 const auto keys=engine.keyStates();
 const auto key=std::find_if(keys.begin(),keys.end(),[](const auto& k){return k.choices==8;});
 assert(key!=keys.end());
 const auto read=[&](const char* scope,const char* name){
  const auto* var=engine.global(name,scope);
  assert(var);return var->value;
 };
 migoto::DrawInfo original;
 original.live=true;original.offsetRegex=true;
 original.callerGeometry=migoto::DrawArguments{true,3,1,first};
 original.call={{"first_index",float(first)},{"index_count",3}};
 original.bindings["ib"]=migoto::Ref::game(ib);original.checks={"ib"};
 auto* request=engine.global("$hpactive","global\\healthbar");
 assert(request);
 auto* face=engine.global("$faceoffset","global\\offset");
 assert(face);
 const auto active=request->value,initialFace=face->value;
 face->value=.25f; // Simulate another caller's persistent faceOffset between draws.
 const float vertical[]={0,.1f,-.1f,.5f,-.5f,.1f,0,0};
 for(unsigned i=0;i<8;++i){
  request->value=0; // caller-side setup, emulating the preceding HealthBar post
  engine.keySelect(key->name,int(i));engine.frame(10.+.1*i);
  assert(read(ns.c_str(),"$step")==float(i));
  assert(read(ns.c_str(),"$hp")==read("global\\healthbar","$health"));
  int flags=0;
  for(auto name:{"$climbing","$gliding","$raining","$wet","$swimming","$underwater"}){
   flags=2*flags+int(read("global\\tracking",name)!=0);
  }
  assert(read(ns.c_str(),"$flags")==flags);
  auto unrelated=original;unrelated.bindings["ib"]=migoto::Ref::game(~ib);
  auto untouched=engine.draw(unrelated);
  assert(!untouched.shaderRegex.offset.enabled()&&!request->value);
  const auto result=engine.draw(original);
  for(const auto& error:result.unsupportedCommands)std::cerr<<error<<std::endl;
  assert(!result.unsupported&&!result.matched.empty()&&request->value==float(i!=7));
  const auto& offset=result.shaderRegex.offset;
  assert(offset.params[0]==vertical[i]&&offset.params[1]==(i==5?.5f:0.f));
  assert(!read("global\\offset","$active")&&read("global\\offset","$faceoffset")==.25f);
 }
 face->value=initialFace;request->value=active;
 std::cout<<"Shared validation INI PASS: eight live presets, scoped IB, HP requests, published states and Offset cleanup"<<std::endl;
}
void publicProbe(Trial& gpu){
 const auto shared=publicLogic(gpu.live(),publicObservers);
 migoto::Engine probe;
 probe.linkPublic(shared);
 const auto main=ms::text(gpu.root+"/probe.ini");
 probe.load({{"",main+"\n[TextureOverrideProbe]\nhash = 13572468\nmatch_first_index = 3\nrun = CommandListCheck\n"}},true);
 probe.start();
 probeIni(probe,"",0x13572468,3);
 const auto* actual=std::getenv("GIBOX_TEST_PUBLIC_PROBE_DIR");
 if(!actual)actual=gpu.root.c_str();
 const std::vector<std::string> selected{"GIBox-Public-Test"};
 ms::vkhook::stageVulkanRegistry(actual,selected,{});
 for(const auto& message:ms::vkhook::publishVulkanRegistry(true,selected,{}, "original"))std::cerr<<message<<std::endl;
 assert(texturePrograms.size()==1);
 const auto& program=texturePrograms.front();
 assert(program.original&&program.original->offsetRegex&&program.original->presentPre&&program.original->publicIni);
 auto& running=gpu.live().textureLogic[{textureKey(0),true}];
 syncTextureLogic(gpu.live(),running,program,0,true);
 auto rules=ms::JsonParser(ms::text(std::string(actual)+"/models/GIBox-Public-Test/texture.json")).parse().at("diag").at("rules").array;
 assert(!rules.empty());
 probeIni(running.engine(),program.original->mainNs,*ms::vkcap::drawHash(rules.front().at("hash").string),
          unsigned(rules.front().at("first").number));
}
// Both callers share the installed INI and its post lists. The ORFix API
// consumes the five saved material references before Clear. No assumption
// about Android lighting or original pass membership is made by this test.
void componentSnapshots(Trial& gpu){
 auto shared=publicLogic(gpu.live(),publicObservers);
 const std::string ini=R"ini(
[ResourceGeometry]
[ResourcePaint]
[ResourceLight]
[ResourceNormal]
[ResourceGlow]
[ResourceTattoo]
[ResourceMask]
[TextureOverrideSurface]
hash = 13572468
handling = skip
ib = ResourceGeometry
Resource\GIMI\Diffuse = ref ResourcePaint
Resource\GIMI\LightMap = ref ResourceLight
Resource\GIMI\NormalMap = ref ResourceNormal
Resource\GIMI\NatlanGlow = ref ResourceGlow
Resource\GIMI\NatlanTattoo = ref ResourceTattoo
run = CommandList\GIMI\SetTextures
$\global\offset\offset = 0.1
run = CommandList\global\offset\Offset
ps-t69 = ResourceMask
$\TexFx\glow = 0.5
$\TexFx\bloom = 0.75
$\TexFx\alpha = 1
run = CommandList\TexFx\T
drawindexed = 3, 0, 0
ps-t69 = null
$\global\offset\offset = -0.5
run = CommandList\global\offset\Offset
drawindexed = 3, 3, 0
)ini";
 ms::LogicSpec spec;spec.files.push_back({"","",ini});
 spec.resources={{"resourcegeometry","mesh"},{"resourcepaint","paint"},{"resourcelight","light"},{"resourcenormal","normal"},{"resourceglow","glow"},{"resourcetattoo","tattoo"}};
 auto& fields=spec.parts["Surface"];
 fields.push_back({"ib","Surface","ib"});
 for(auto name:{"diffuse","lightmap","normalmap","natlanglow","natlantattoo"}){
  auto slot=std::string("mat-")+name;
  spec.materialCalls["commandlist\\gimi\\settextures"][slot]=std::string("resource\\gimi\\")+name;
  fields.push_back({slot,"Surface",slot});
 }
 migoto::Engine raw;raw.linkPublic(shared);raw.materialCalls=spec.materialCalls;
 raw.load({{"",ini}},true);raw.start();
 ms::LogicDriver skin(spec,{},ms::LogicDriver::Source::VulkanModel,{},shared);
 migoto::DrawInfo input;input.live=true;input.shaderRegex=true;input.offsetRegex=true;
 input.callerGeometry=migoto::DrawArguments{true,6,1,0};
 input.call={{"first_index",0},{"index_count",6},{"instance_count",1},{"first_instance",0}};
 input.checks={"ib"};input.bindings["ib"]=migoto::Ref::game(0x13572468);
 for(bool outline:{false,true}){
  input.shaderRegexOutline=outline;
  auto result=raw.draw(input);
  for(const auto& error:result.unsupportedCommands)std::cerr<<error<<std::endl;
  assert(!result.unsupported&&result.skip&&result.draws.size()==2);
  auto live=input;live.packedMaterials=true;
  auto packed=skin.drawLive("Surface",live);
  for(const auto& error:packed.unsupported)std::cerr<<error<<std::endl;
  assert(!packed.original&&packed.packed==2&&packed.effects.size()==2);
  for(unsigned i=0;i<2;++i){
   auto& draw=result.draws[i];
   assert(draw.bindings.at("mat-diffuse")==migoto::Ref::mod("resourcepaint"));
   assert(draw.bindings.at("mat-lightmap")==migoto::Ref::mod("resourcelight"));
   assert(draw.bindings.at("mat-normalmap")==migoto::Ref::mod("resourcenormal"));
   assert(draw.bindings.at("mat-natlanglow")==migoto::Ref::mod("resourceglow"));
   assert(draw.bindings.at("mat-natlantattoo")==migoto::Ref::mod("resourcetattoo"));
   const auto& effect=packed.effects[i];
   assert(draw.shaderRegex.offset==effect.offset&&effect.offset.params[0]==(i?-.5f:.1f));
   assert(draw.shaderRegex.textures==effect.textures&&draw.shaderRegex.params==effect.params);
   assert(draw.shaderRegex.transparency==effect.transparency);
  }
  const auto& first=packed.effects.front();
  assert(first.textures[0]==migoto::Ref::mod("resourcemask")&&first.transparency);
  assert(first.params[1]==.5f&&first.params[2]==.75f);
  assert(!shared->global("$active","global\\offset")->value);
  assert(!shared->global("$offset","global\\offset")->value);
 }
 std::cout<<"Public command snapshots PASS: Offset, TexFx and ORFix API across raw and packed draws"<<std::endl;
}
// Select the real validation package through the live key table, then obtain
// the INI match from an actual IB upload and execute the planned pipeline.
void scopedOffset(Trial& gpu,VkPipeline pipeline){
 const std::vector<std::string> selected{"GIBox-Public-Test"};
 ms::vkhook::stageVulkanRegistry(gpu.root,selected,{});
 ms::vkhook::publishVulkanRegistry(true,selected,{}, "original");
 auto& dev=gpu.live();dev.catalogVersion=T().registryVersion;
 assert(texturePrograms.size()==1&&texturePrograms[0].original&&texturePrograms[0].original->offsetRegex);
 auto& running=dev.textureLogic[{textureKey(0),true}];
 syncTextureLogic(dev,running,texturePrograms.front(),0,true);
 auto keys=running.engine().keyStates();
 auto key=std::find_if(keys.begin(),keys.end(),[](const auto& k){return k.choices==8;});
 assert(key!=keys.end());
 const uint16_t indices[]={0,0,0,0,1,2,3,4,5};
 auto ib=gpu.buffer(sizeof(indices),VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
 std::memcpy(ib.map,indices,sizeof indices);
 const auto hash=ms::vkcap::crc32c(0,reinterpret_cast<const uint8_t*>(indices),sizeof(indices));
 assert(textureIBPrograms.count(hash)||textureHashPrograms.count(hash));
 cmdDrawIndexed=+[](void* cb,uint32_t n,uint32_t instances,uint32_t first,int32_t base,uint32_t start){
  vkCmdDrawIndexed(static_cast<VkCommandBuffer>(cb),n,instances,first,base,start);
 };
 for(int step:{1,2,6,7}){
  running.engine().keySelect(key->name,step);
  running.engine().frame(10.+.1*step);
  const auto* hp=running.engine().global("$hpactive","global\\healthbar");
  gpu.start();
  const VkDeviceSize zero=0;
  const auto id=gpuHandle(gpu.cb);
  uint32_t dynamic=0;
  tintOnCmdBindPipeline(gpu.cb,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
  tintOnCmdBindDescriptorSets(gpu.cb,VK_PIPELINE_BIND_POINT_GRAPHICS,gpu.layout,0,1,&gpu.sets[0],1,&dynamic);
  vkCmdBindVertexBuffers(gpu.cb,0,1,&gpu.vertices.value,&zero);
  vkCmdBindIndexBuffer(gpu.cb,ib.value,0,VK_INDEX_TYPE_UINT16);
  T().indexBound(gpuHandle(ib.value),0,id,VK_INDEX_TYPE_UINT16);
  const auto current=[&](uint32_t first){
   ms::vkcap::RenderDraw draw{true,6,1,first,0,0};
   T().drawIndexed(id,6,1,first,0,0,nullptr,&draw.indices);
   assert(std::any_of(draw.indices.begin(),draw.indices.end(),[hash](const auto& i){return i.hash==hash;}));
   return planTextureDraw(gpu.cb,draw);
  };
  const auto wrong=current(0);
  assert(!wrong||wrong->passive());
  auto plan=current(3);
  const float dy=step==1?.1f:step==2?-.1f:0.f;
  if(dy!=0){
   if(!plan||!plan->offsetOnly()){
    for(const auto& e:T().takeTextureEvents())std::cerr<<e.first<<" "<<e.second<<std::endl;
    std::cerr<<"scoped offset step="<<step<<" prepared="<<bool(plan)<<" pipeline="<<bool(plan&&plan->pipeline)
             <<" sets="<<(plan?plan->bindings.size():0)<<" HP="<<hp->value<<" recorded="<<dev.pipelines.count(pipeline)<<std::endl;
   }
   assert(plan&&plan->offsetOnly()&&plan->callerOffset->params[0]==dy);
   ms::LogicDriver::LiveDraw model;
   model.total=3;model.instances.resize(3);
   model.instances[1].procedural=migoto::DrawArguments{false,3,1,0};
   model.dispatches.emplace(2,migoto::IssuedDraw{});
   model.texFxRequests.resize(1);model.texFxRequests.front().nativeGeometry=true;
   inheritCallerOffset(model,*plan->callerOffset);
   assert(model.callerEffect.offset.params[0]==dy&&model.effects[0].offset.params[0]==dy);
   assert(model.texFxRequests.front().issued.shaderRegex.offset.params[0]==dy);
   assert(!model.effects[1].offset.enabled()&&!model.effects[2].offset.enabled());
   recordRegexDraw(gpu.cb,{true,6,1,3,0,0},{plan->pipeline,plan->bindings.front()});
   plan->writesStorage=true;assert(!plan->offsetOnly());plan->writesStorage=false;
   plan->before.emplace_back(TextureExecution::Graphics{});assert(!plan->offsetOnly());
  }else{
   assert(!plan||plan->passive());
   vkCmdDrawIndexed(gpu.cb,6,1,3,0,0);
  }
  assert(hp&&hp->value==float(step!=7));
  const auto* pixels=gpu.finish();
  auto visible=std::find_if(pixels,pixels+extent*extent,[](const auto& pixel){return pixel.a!=0;});
  assert(visible!=pixels+extent*extent);
  assert(std::abs(visible->g-(static_cast<float*>(gpu.scene.map)[13]+dy))<1e-5f);
  gpu.present();
  assert(!hp->value);
 }
 gpu.drop(ib);
 // Feed the App's numbered selections through the same Present queue as
 // other mods. The reply must identify the press even on a repeated choice.
 uint64_t seq=100;
 for(int step:{0,1,2,3,4,5,6,7,7}){
  ++seq;
  T().queueSkinKeys({{selected.front(),key->name,0,step,0,false,seq,0}});
  gpu.present();
  const auto snapshot=T().logicStatus();
  const auto& reply=snapshot.at(selected.front());
  assert(reply.seq==seq&&reply.result=="applied");
  assert(reply.variables.at("$step")==step);
  assert(reply.keys.size()==1&&reply.keys.front().current==step&&reply.keys.front().choices==8);
 }
 std::cout<<"Public key receipts PASS: eight choices and repeat through Present"<<std::endl;
 std::cout<<"Public IB overlay PASS: indexed GPU draw, firstIndex, active and passive callers, pose-gate inputs and restore"<<std::endl;
}
void offsets(Trial& gpu){
 using namespace customShader::offset;
 auto& dev=gpu.live();
 auto common=publicLogic(dev,publicObservers);
 const auto read=[&](const char* key){return common->global(key,"global\\offset")->value;};
 assert(common->global("$active","global\\offset"));
 migoto::Engine left,right;
 for(auto* mod:{&left,&right}){
  mod->linkPublic(common);
  mod->load({{"",R"ini(
[Constants]
global $dy = 0
global $factor = 0
[ShaderOverridePosition]
hash = 0123456789abcdef
$\global\offset\offset = $dy
$\global\offset\faceOffset = $factor
run = CommandList\global\offset\Offset
[ShaderOverrideTwice]
hash = 0123456789abcde0
$\global\offset\offset = $dy
run = CommandList\global\offset\OffsetFace
drawindexed = 3, 0, 0
$\global\offset\offset = -$dy
run = CommandList\global\offset\Offset
drawindexed = 3, 3, 0
)ini"}},true);
  mod->start();
 }
 auto issue=[](migoto::Engine& engine,float dy,float factor,float type=2,bool twice=false){
  engine.global("$dy","")->value=dy;
  engine.global("$factor","")->value=factor;
  migoto::DrawInfo d;d.live=true;d.offsetRegex=true;d.call["draw_type"]=type;
  d.shaderLists.push_back(twice?"ShaderOverrideTwice":"ShaderOverridePosition");
  d.bindings["vs-cb12"]=d.bindings["vs-cb13"]=migoto::Ref::game(121);
  d.readCpuBuffer=[](const migoto::Ref&,uint64_t byte)->std::optional<float>{
   const float linked[3]={.1875f,.28125f,.625f};
   if(byte<48||byte>=60)return {};
   return linked[(byte-48)/4];
  };
  auto result=engine.draw(d);
  for(const auto& s:result.unsupportedCommands)std::cerr<<s<<std::endl;
  assert(!result.unsupported);return result;
 };
 auto first=issue(left,.1f,.5f).shaderRegex;
 assert((first.offset.params==std::array<float,4>{.1f,.5f,0,1}));
 assert(first.offset.centers[0][1]==.28125f&&first.offset.centers[1]==first.offset.centers[0]);
 assert(!read("$active")&&!read("$offset")&&read("$faceoffset")==.5f&&read("$facescale")==1);
 assert(!left.params.at({169,'x'})&&!left.params.at({169,'y'})&&left.params.at({171,'x'})==1);
 const auto other=issue(right,-.1f,0).shaderRegex;
 assert(first.offset.params[0]==.1f&&other.offset.params[0]==-.1f);
 assert(!issue(left,1,0,1).shaderRegex);
 auto two=issue(right,.5f,0,2,true);
 assert(two.draws.size()==2&&two.draws[0].shaderRegex.offset.params[0]==.5f&&two.draws[1].shaderRegex.offset.params[0]==-.5f);
 assert(!read("$active")&&!read("$offset"));
 std::vector<VkPipeline> shaders;
 assert(publicObservers->vertices.size()==14);
 auto plan=[&](VkPipeline pipeline,const migoto::ShaderRegexInputs& request){
  TintCmd cmd{};cmd.pipeline=pipeline;cmd.graphicsSetsUsed=1;
  auto noImage=[](unsigned,const std::string&)->std::optional<unsigned>{return {};};
  return planShaderRegex(gpu.device,dev,cmd,request,"test",noImage);
 };
 auto prepare=[&](){
  while(!dev.shaders.pending.empty()||dev.shaders.running.valid()){
   serviceCustomShaders(gpu.device,dev);
   if(dev.shaders.running.valid())dev.shaders.running.wait(); // test harness only
  }
  while(!dev.warmIniBuffers.empty())prepareIniBuffer(gpu.device,dev,dev.warmIniBuffers);
  for(const auto& row:dev.shaders.cached)if(!row.second.variant.handle){
   std::cerr<<row.second.variant.reason<<std::endl;assert(false);
  }
 };
 for(unsigned i=0;i<rules.size();++i){
  shaders.push_back(gpu.pipeline("position.frag","position"+std::to_string(i)+".vert",true));
  assert(dev.shaders.verifiedVertices.count(shaders.back()));
  if(!i){assert(!plan(shaders.front(),first).pipeline);prepare();assert(!plan(shaders.front(),first).pipeline);}
 }
 assert(!plan(shaders.front(),first).pipeline);prepare();
 assert(plan(shaders.front(),first).pipeline);
 assert(!plan(shaders.front(),{}).pipeline);
 auto missing=first;missing.offset.unavailable=1;
 assert(!plan(shaders.front(),missing).pipeline);
 auto& binary=*dev.shaders.originals.at(shaders.front())->stages[0].module;
 auto wrong=*dev.shaders.verifiedVertices.at(shaders.front())->shader->offsetPatch;
 auto rejected=[&](){
  try{(void)Patch(binary.code,"main").build(wrong,1);}catch(const std::exception&){return true;}
  return false;
 };
 wrong.transforms[0].input=1;assert(rejected());wrong.transforms[0].input=0;
 wrong.transforms[1].historyOutput=0; // The debug world output is not the history projection.
 assert(rejected());
 const auto decoy=ms::read(gpu.root+"/bias.vert.spv");
 std::vector<uint32_t> code(decoy.size()/4);
 std::memcpy(code.data(),decoy.data(),decoy.size());
 wrong.transforms.resize(1);
 bool biasRejected=false;
 try{(void)Patch(code,"main").build(wrong,1);}catch(const std::exception&){biasRejected=true;}
 assert(biasRejected);
 auto indirect=gpu.buffer(sizeof(VkDrawIndirectCommand)+4,VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
 const VkDrawIndirectCommand args{6,1,0,0};
 std::memcpy(static_cast<uint8_t*>(indirect.map)+4,&args,sizeof(args));
 const VkMultiDrawInfoEXT ranges[]={{0,3},{3,3}};
 size_t pixels=0,draws=0,indirects=0,batches=0;
 float historyError=0,depthError=0;
 for(auto shader:shaders){
  const auto& spec=*dev.shaders.verifiedVertices.at(shader)->shader->offsetPatch;
  const float sign=spec.pc=="Reflections"?-1.f:1.f;
  const float w=spec.pc=="ShadowBangs"||spec.pc=="ShadowLOD"?1.25f:1.f;
  auto scene=static_cast<float*>(gpu.scene.map);
  std::fill(scene,scene+64,0.f);
  for(int i=0;i<4;i++)for(int k=0;k<4;k++)scene[i*16+k*5]=1;
  scene[12]=.0625f;scene[13]=.03125f;scene[14]=.5f;
  scene[16+5]=sign;scene[16+6]=.125f;scene[16+15]=w;
  scene[32+13]=-.0625f;
  for(const auto& [dy,face]:std::array<std::pair<float,float>,8>{{{0,0},{.1f,0},{-.1f,0},{.5f,0},{-.5f,0},
                                                                {.125f,.5f},{-.1f,-.25f},{0,0}}}){
   auto input=issue(left,dy,face).shaderRegex;
   auto result=plan(shader,input);
   if(input&&!result.pipeline){prepare();result=plan(shader,input);}
   assert(bool(result.pipeline)==bool(input));
   gpu.start();
   const VkDeviceSize zero=0;
   vkCmdBindVertexBuffers(gpu.cb,0,1,&gpu.vertices.value,&zero);
   vkCmdBindPipeline(gpu.cb,VK_PIPELINE_BIND_POINT_GRAPHICS,shader);
   uint32_t dynamic=0;
   vkCmdBindDescriptorSets(gpu.cb,VK_PIPELINE_BIND_POINT_GRAPHICS,gpu.layout,0,1,&gpu.sets[0],1,&dynamic);
   ms::vkcap::RenderDraw draw{false,6,1,0,0,0};
   if(dy==.5f||dy==-.5f){draw.indirect={ms::vkcap::NativeIndirectDraw::Indirect,gpuHandle(indirect.value),4,0,0,1,sizeof(args)};++indirects;}
   if(face!=0&&gpuCmdDrawMultiEXT.load()){
    draw.multi={ranges,nullptr,2,sizeof(ranges[0]),true};++batches;
   }
   if(result.pipeline)recordRegexDraw(gpu.cb,draw,result);
   else vkCmdDraw(gpu.cb,6,1,0,0);
   const auto* data=gpu.finish(true);++draws;
   const float k=centerSlot(spec.pc)?face:0;
   const float x=scene[12]-(.1875f-scene[12])*k;
   const float y=scene[13]+dy-(.28125f-scene[13])*k;
   const float previous=scene[32+13]+dy-(.28125f-scene[32+13])*k;
   const float z=scene[14]-(.625f-scene[14])*k;
   unsigned visible=0;
   for(unsigned i=0;i<extent*extent;i++){
    const float u=((i%extent+.5f)*2/extent-1)*w,v=((i/extent+.5f)*2/extent-1)*w*sign;
    auto edge=std::max(std::abs(u-x),std::abs(v-y))-.1875f;
    if(std::abs(edge)<.0005f)continue; // top-left ties vary with raster precision
    const auto& pixel=data[i];const float depth=static_cast<float*>(gpu.depthRead.map)[i];
    if(edge>0){assert(pixel.a==0&&depth==1.f);continue;}
    ++visible;++pixels;
    assert(std::abs(pixel.r-x)<1e-5f&&std::abs(pixel.g-y)<1e-5f&&std::abs(pixel.b-z)<1e-5f);
    const float de=std::abs(depth-(z+.125f*v)/w);
    const float he=std::abs(pixel.a-1-previous);
    depthError=std::max(depthError,de);historyError=std::max(historyError,he);
    // Depth interpolation uses fixed-point coverage coordinates; budget half
    // a subpixel times the reference slope, independently of position error.
    const auto subpixels=std::min(gpu.properties.limits.subPixelPrecisionBits,24u);
    assert(de<=.125f/(extent*float(1u<<subpixels))+1e-6f&&he<1e-5f);
   }
   assert(visible>0);
  }
 }
 gpu.drop(indirect);
 scopedOffset(gpu,shaders.front());
 // Removing a companion invalidates the entire family, even if current's pipeline is cached.
 dev.shaders.forgetPublic(shaders.back());
 assert(!plan(shaders.front(),first).pipeline);
 std::cout<<"Offset offscreen PASS: "<<shaders.size()<<" VS, "<<draws<<" draws, "<<pixels
          <<" covered pixels + D32 depth, position, history, reflection, face & clean; indirect="<<indirects
          <<" multi="<<batches<<" depthMax="<<depthError<<" historyMax="<<historyError<<std::endl;
}
// No model, no texture asset, no manually supplied match. Execute the same
// dispatch, binding, DrawIndexed and successful-submit hooks as the game.
void streamControls(Trial& gpu){
 const std::vector<std::string> selected{"Stream","Unrelated"};
 ms::vkhook::stageVulkanRegistry(gpu.root,selected,{});
 ms::vkhook::publishVulkanRegistry(true,selected,{},"original");
 auto& dev=gpu.live();dev.catalogVersion=T().registryVersion;
 assert(texturePrograms.size()==2&&T().observeVertexInputs&&sharedSkins.empty());
 auto& logic=dev.textureLogic[{textureKey(0),true}];
 syncTextureLogic(dev,logic,texturePrograms.front(),0,true);
 auto& engine=logic.engine();
 auto& other=dev.textureLogic[{textureKey(1),true}];
 syncTextureLogic(dev,other,texturePrograms.at(1),1,true);
 auto value=[&](const char* name){return engine.global(name,"")->value;};
 const auto keys=engine.keyStates();
 auto key=std::find_if(keys.begin(),keys.end(),[](const auto& k){return k.choices==2;});
 assert(key!=keys.end());
 unsigned seq=0;
 auto press=[&](int choice,bool accepted,int colour){
  const auto section=engine.keys.at(key-keys.begin()).section();
  ++seq;
  T().queueSkinKeys({{selected.front(),section,0,choice,0,false,seq,0},
                     {selected.back(),section,0,choice,0,false,seq,0}});
  gpu.present();
  using Result=migoto::Engine::KeyResult;
  assert(other.engine().appResult==Result::Blocked&&other.engine().global("$colour","")->value==0);
  assert(engine.appSeq==seq&&engine.appResult==(accepted?Result::Applied:Result::Blocked));
  assert(value("$active")==0&&value("$colour")==colour);
 };
 T().skinnedModel=true;T().allSkins=true;
 upCreateComputePipelines=vkCreateComputePipelines;upCmdDispatch=vkCmdDispatch;
 auto d=gpu.device;auto c=gpu.cb;
 VkDescriptorSetLayout layouts[2]{};
 VkDescriptorSetLayoutBinding slots[4]{};
 for(unsigned i=0;i<4;i++)slots[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
 VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,4,slots};
 check(tintOnCreateDescriptorSetLayout(d,&li,nullptr,&layouts[0]));
 slots[0].descriptorType=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;li.bindingCount=1;
 check(tintOnCreateDescriptorSetLayout(d,&li,nullptr,&layouts[1]));
 VkPipelineLayout layout{};
 const VkPipelineLayoutCreateInfo lc{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,2,layouts,0,nullptr};
 check(tintOnCreatePipelineLayout(d,&lc,nullptr,&layout));
 auto kernel=gpu.module("stream.comp");
 // Synthetic kernel is local to this fixture. Production requires the native shader family.
 dev.skin.kernels.insert(kernel);
 VkPipeline compute{};
 const VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,nullptr,0,
  {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_COMPUTE_BIT,kernel,"main",nullptr},layout,{},-1};
 check(skinOnCreateComputePipelines(d,{},1,&ci,nullptr,&compute));
 assert(dev.skin.compute.count(compute));
 gpu.pipelines.push_back(compute);
 tintOnDestroyShaderModule(d,kernel,nullptr);
 VkDescriptorPool pool{};VkDescriptorSet sets[2]{};
 VkDescriptorPoolSize sizes[]={{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,4},{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1}};
 const VkDescriptorPoolCreateInfo pc{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,2,2,sizes};
 check(vkCreateDescriptorPool(d,&pc,nullptr,&pool));
 const VkDescriptorSetAllocateInfo sa{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool,2,layouts};
 check(tintOnAllocateDescriptorSets(d,&sa,sets));
 const uint32_t n=3;
 const std::vector<uint16_t> indices{0,1,2};
 const size_t bytes=indices.size()*2;
 auto ib=gpu.buffer(bytes,VK_BUFFER_USAGE_INDEX_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT);
 std::vector<float> position(n*10),blend(n*8);
 for(unsigned i=0;i<n;i++){
  position[10*i]=i%3==1?3:-1;position[10*i+1]=i%3==2?3:-1;
  position[10*i+5]=position[10*i+6]=position[10*i+9]=blend[8*i]=1;
 }
 VkDescriptorBufferInfo views[5]{};
 VkWriteDescriptorSet writes[5]{};
 Buffer streams[5]{};
 const VkDeviceSize lengths[]={40*n,32*n,64,40*n,4};
 for(unsigned i=0;i<5;i++){
  streams[i]=gpu.buffer(lengths[i],(i==4?VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT:VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)|
   VK_BUFFER_USAGE_TRANSFER_DST_BIT|(i==3?VK_BUFFER_USAGE_VERTEX_BUFFER_BIT:0));
  views[i]={streams[i].value,0,lengths[i]};
  writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,sets[i==4],i%4,0,1,
             i==4?VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&views[i],nullptr};
 }
 tintOnUpdateDescriptorSets(d,5,writes,0,nullptr);
 float matrix[16]{};for(unsigned i=0;i<4;i++)matrix[i*5]=1;
 gpu.begin();
 auto update=[&](VkBuffer buffer,const void* data,size_t size){
  for(size_t offset=0;offset<size;offset+=65536){
   auto count=std::min(size-offset,size_t(65536));
   auto p=static_cast<const char*>(data)+offset;
   vkCmdUpdateBuffer(c,buffer,offset,count,p);T().updated(gpuHandle(c),gpuHandle(buffer),offset,count,p);
  }
 };
 update(streams[0].value,position.data(),lengths[0]);update(streams[1].value,blend.data(),lengths[1]);
 update(streams[2].value,matrix,64);update(streams[4].value,&n,4);
 std::memcpy(ib.map,indices.data(),bytes);
 auto barrier=[&](VkPipelineStageFlags from,VkPipelineStageFlags to,VkAccessFlags src,VkAccessFlags dst){
  VkMemoryBarrier dependency{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,src,dst};
  vkCmdPipelineBarrier(c,from,to,0,1,&dependency,0,nullptr,0,nullptr);
 };
 barrier(VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_TRANSFER_WRITE_BIT,
         VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_UNIFORM_READ_BIT);
 tintOnCmdBindPipeline(c,VK_PIPELINE_BIND_POINT_COMPUTE,compute);
 tintOnCmdBindDescriptorSets(c,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,2,sets,0,nullptr);
 skinOnCmdDispatch(c,(n+63)/64,1,1);
 barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT);
 gpu.send();
 assert(value("$active")==0);
 const VkCommandBufferAllocateInfo next{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,gpu.pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
 check(vkAllocateCommandBuffers(d,&next,&gpu.cb));
 c=gpu.cb;
 tintState().commands.emplace(c,std::make_pair(d,TintCmd{gpu.pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY}));
 press(1,false,0);
 auto graphics=gpu.pipeline("stream.frag","stream.vert",true,false,40);
 cmdDrawIndexed=+[](void* cb,uint32_t count,uint32_t instances,uint32_t first,int32_t base,uint32_t start){
  vkCmdDrawIndexed(static_cast<VkCommandBuffer>(cb),count,instances,first,base,start);
 };
 const auto draw=[&]{
  gpu.start();
  tintOnCmdBindPipeline(c,VK_PIPELINE_BIND_POINT_GRAPHICS,graphics);
  const VkDeviceSize zero=0;
  vkCmdBindVertexBuffers(c,0,1,&streams[3].value,&zero);
  T().bindVertex(gpuHandle(c),0,gpuHandle(streams[3].value),0);
  vkCmdBindIndexBuffer(c,ib.value,0,VK_INDEX_TYPE_UINT16);
  T().indexBound(gpuHandle(ib.value),0,gpuHandle(c),VK_INDEX_TYPE_UINT16);
  onCmdDrawIndexed(c,indices.size(),1,0,0,0);
  assert(value("$active")==0);
 };
 const bool priorInspect=T().inspectResources,priorForms=T().allForms;
 T().inspectResources=true;T().allForms=true;T().lodWindow(true,true,{{3,0,3}});
 draw();vkCmdEndRenderPass(c);check(tintOnEndCommandBuffer(c)); // discarded
 assert(T().lodWindow(false).empty());
 press(-1,false,0);
 draw();assert(gpu.finish()[0].r==1);
 const auto lod=T().lodWindow(true,false);
 assert(lod.size()==1&&lod.front().raw==ms::vkcap::crc32c(0,indices.data(),bytes));
 assert(lod.front().draw.buffer==gpuHandle(ib.value)&&lod.front().draw.count==3&&lod.front().draw.indexBits==16);
 T().inspectResources=priorInspect;T().allForms=priorForms;
 assert(value("$active")==1&&value("$done")==1);
 press(1,true,1);
 const auto saved=T().savedLogic(texturePrograms.front().persistFile,"");
 assert(saved&&saved->at("$colour")==1&&!saved->count("$active"));
 const auto file=gpu.root+"/restart.json";
 std::ofstream(file)<<ms::logicPersistText("",*saved);
 migoto::Engine restarted;restarted.load(texturePrograms.front().original->files,true);
 restarted.start(ms::readLogicPersist(file,""));
 assert(restarted.global("$colour","")->value==1&&restarted.global("$active","")->value==0);
 press(-1,false,1);
 draw();gpu.finish();assert(value("$active")==1);press(-1,true,0);
 position[2]=.25f; // A different stream; identical bytes would legitimately match directly.
 gpu.begin();update(streams[3].value,position.data(),lengths[3]);
 barrier(VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT);
 gpu.send();draw();gpu.finish();press(1,false,0);
 for(auto& b:streams)gpu.drop(b);
 gpu.drop(ib);
 vkDestroyDescriptorPool(d,pool,nullptr);
 tintOnDestroyPipelineLayout(d,layout,nullptr);
 for(auto l:layouts)tintOnDestroyDescriptorSetLayout(d,l,nullptr);
 std::cout<<"Stream controls PASS: cross-recording Compute -> VB -> DrawIndexed -> key -> Present, discard and overwrite"<<std::endl;
}
}
int main(int argc,char** argv){
 assert(argc==2||argc==3);Trial gpu;
 const bool validation=argc==2||std::string(argv[2])=="trace";
 T().publicAudit.enabled=validation;T().publicAudit.panel=argc==2;T().inspectShaders=validation;
 if(!gpu.initialize(argv[1]))return 77;
 if(argc==3){measure(gpu,argv[2]);gpu.destroy();return 0;}
 tracking(gpu);
 const auto observed=T().takeShaderDraws();
 bool sampled=false,probed=false;
 for(const auto& item:observed)if(item.evidence&&item.fragment&&item.vertex&&item.evidence->recording->submitUs.load()){
  for(const auto& binding:item.evidence->bindings)if(binding.slot.kind==ms::vkcap::ResourceKind::Texture){
   if(binding.set&&binding.setGeneration&&binding.hash&&binding.format&&binding.width)sampled=true;
   const auto& hint=item.evidence->textureProbe;
   if(hint&&binding.slot==hint->slot&&binding.hash==hint->hash&&binding.slot.element==1)probed=true;
  }
 }
 assert(probed&&sampled&&T().publicAudit.panelText().find("Tracking 6/6")!=std::string::npos);
 health(gpu);
 const auto report=T().publicAudit.snapshot(0);
 for(const auto* kind:{"tracking","health","sample","sample-rejected"}){
  assert(std::any_of(report.entries.begin(),report.entries.end(),[&](const auto& event){return event.kind==kind;}));
 }
 std::cout<<"Public validation PASS: real VkSubmit, texture hash, views, modules, non-submitted draw and live state"<<std::endl;
 componentSnapshots(gpu);
 offsets(gpu);
 publicProbe(gpu);
 streamControls(gpu);
 gpu.destroy();
}
