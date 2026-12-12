#include <array>
#include <cstdint>
extern "C" int DobbyCodePatch(void*,uint8_t*,uint32_t){return -1;}
#include "vk_hook.cpp"
#include <iostream>
#include <cassert>
int main(){
 T().hotReload=true; T().allSkins=true; T().skinnedModel=true;
 void* lib=dlopen(nullptr,RTLD_NOW);if(!lib){std::cerr<<dlerror()<<"\n";return 77;}
 auto load=[&](auto& slot,const char* name){slot=reinterpret_cast<typename std::remove_reference_t<decltype(slot)>::value_type>(dlsym(lib,name));assert(slot.load());};
 #define UP(F) load(up##F,"vk" #F)
 UP(CreateDevice);UP(GetDeviceQueue);UP(GetPhysicalDeviceMemoryProperties);UP(GetPhysicalDeviceQueueFamilyProperties);
 UP(GetPhysicalDeviceFormatProperties);UP(CreateImage);UP(GetImageMemoryRequirements);UP(BindImageMemory);
 UP(AllocateMemory);UP(FreeMemory);UP(CreateBuffer);UP(DestroyBuffer);UP(GetBufferMemoryRequirements);
 UP(BindBufferMemory);UP(MapMemory);UP(UnmapMemory);UP(CreateCommandPool);UP(BeginCommandBuffer);
 UP(EndCommandBuffer);UP(CmdCopyBufferToImage);UP(CmdPipelineBarrier);UP(CreateFence);UP(GetFenceStatus);
 UP(DestroyFence);UP(QueueSubmit);UP(CreateComputePipelines);UP(CmdDispatch);
 #undef UP
 #define TT(F) load(tint##F,"vk" #F)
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
 const VkDeviceCreateInfo dc{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,nullptr,0,1,&qc,0,nullptr,0,nullptr,nullptr};

 VkDevice device{};assert(upCreateDevice.load()(p,&dc,nullptr,&device)==VK_SUCCESS);
 VkQueue queue{};upGetDeviceQueue.load()(device,family,0,&queue);
 TintDevice dev;dev.skinVersion=T().skinVersion;
 upGetPhysicalDeviceMemoryProperties.load()(p,&dev.upload.memory);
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
