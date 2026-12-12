// The Vulkan side of the index-buffer hash diagnostic (vk_capture.hpp), off by default. Two exported entry points of
// the system loader libvulkan.so are hooked, vkGetInstanceProcAddr and vkGetDeviceProcAddr: when the game asks for one
// of the buffer functions below, it gets a wrapper that tells the tracker what happened and then calls the loader's
// exported function of that name with the same arguments. The default path is observational. The opt-in tint test
// temporarily binds a private descriptor set around a confirmed draw, without changing the game's descriptor sets.
// Installed at the module's start, before the game creates its Vulkan device; a function the game resolved earlier is
// simply not seen.
//
// No inline hook (Dobby) in libvulkan.so: on the 0.7.56 device (Android 16, BTI hardware) the system libraries are
// mapped with branch target checks, so an indirect branch may only land on a "bti" / "paciasp" instruction. Dobby
// relocated the exported stub's direct "b" into the loader's internal GetInstanceProcAddr as "br x17", which lands on a
// function only ever reached by direct branches: SIGILL ILL_ILLOPC at its first instruction, x17 = pc. Here exactly one
// instruction of each stub is rewritten: its direct "b" becomes a direct "b" into a page of ours within 128 MiB, which
// goes on to the wrapper; the original target is reached from that page by a direct "b" too. A stub of another shape is
// left alone and its first words are logged.
#include "vk_capture.hpp"
#include "dobby.h"
#include <array>
#include "gimi_text.hpp"
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <functional>
#include <filesystem>
#include <future>
#include <initializer_list>
#include <dlfcn.h>
#include <map>
#include <string>
#include <sstream>
#include <sys/mman.h>
#include <sys/stat.h>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <unistd.h>
#include <utility>
#include <variant>
#include <vector>
#if (defined(__ANDROID__) && !defined(GIBOX_HOST_TEST)) || defined(GIBOX_VK_TINT_TEST)
#define GIBOX_VK_TINT 1
#include <vulkan/vulkan_core.h>
#include "model.hpp"
#include "logic_game.hpp"
#include "loading_images.hpp"
#include "pc_hashes.hpp"
#include "texture_diag.hpp"
#include "ui_input.hpp"
#include "vk_attachments.hpp"
#include "vk_custom_shader.hpp"
#endif

#if !defined(VK_VERSION_1_4) && defined(VK_KHR_map_memory2)
using PFN_vkMapMemory2 = PFN_vkMapMemory2KHR;
using PFN_vkUnmapMemory2 = PFN_vkUnmapMemory2KHR;
using VkMemoryMapInfo = VkMemoryMapInfoKHR;
using VkMemoryUnmapInfo = VkMemoryUnmapInfoKHR;
#endif

#if defined(VK_KHR_maintenance6) && !defined(VK_VERSION_1_4)
using VkBindDescriptorSetsInfo = VkBindDescriptorSetsInfoKHR;
using PFN_vkCmdBindDescriptorSets2 = PFN_vkCmdBindDescriptorSets2KHR;
#endif

#ifndef VK_API_VERSION_1_4
#define VK_API_VERSION_1_4 VK_MAKE_API_VERSION(0, 1, 4, 0)
#endif

namespace {
// The few Vulkan declarations used (vulkan_core.h; LP64 layout, VKAPI_CALL is empty on arm64).
using VkResult=int32_t;using PFN=void(*)();
struct VkBufferCreateInfo {int32_t sType;const void* pNext;uint32_t flags;uint64_t size;uint32_t usage;int32_t sharingMode;uint32_t queueFamilyIndexCount;const uint32_t* pQueueFamilyIndices;};
static_assert(offsetof(VkBufferCreateInfo,size)==24&&offsetof(VkBufferCreateInfo,usage)==32,"VkBufferCreateInfo layout");
struct VkBindBufferMemoryInfo {int32_t sType;const void* pNext;uint64_t buffer,memory,memoryOffset;};
static_assert(offsetof(VkBindBufferMemoryInfo,buffer)==16&&offsetof(VkBindBufferMemoryInfo,memoryOffset)==32,"VkBindBufferMemoryInfo layout");
static_assert(sizeof(ms::vkcap::Copy)==24,"VkBufferCopy layout");

using GetProc=PFN(*)(void*,const char*);
using CreateBuffer=VkResult(*)(void*,const VkBufferCreateInfo*,const void*,uint64_t*);
using DestroyBuffer=void(*)(void*,uint64_t,const void*);
using BindBufferMemory=VkResult(*)(void*,uint64_t,uint64_t,uint64_t);
using BindBufferMemory2=VkResult(*)(void*,uint32_t,const VkBindBufferMemoryInfo*);
using MapMemory=VkResult(*)(void*,uint64_t,uint64_t,uint64_t,uint32_t,void**);
using UnmapMemory=void(*)(void*,uint64_t);
using FreeMemory=void(*)(void*,uint64_t,const void*);
using CmdCopyBuffer=void(*)(void*,uint64_t,uint64_t,uint32_t,const ms::vkcap::Copy*);
using CmdBindIndexBuffer=void(*)(void*,uint64_t,uint64_t,int32_t);
using BeginCommandBuffer=VkResult(*)(void*,const void*);
using CmdDrawIndexed=void(*)(void*,uint32_t,uint32_t,uint32_t,int32_t,uint32_t);

GetProc instanceProcOriginal=nullptr,deviceProcOriginal=nullptr;
PFN onGetDeviceProcAddr(void* device,const char* name);
std::atomic<CreateBuffer> createBuffer{nullptr};std::atomic<DestroyBuffer> destroyBuffer{nullptr};
std::atomic<BindBufferMemory> bindBufferMemory{nullptr};std::atomic<BindBufferMemory2> bindBufferMemory2{nullptr},bindBufferMemory2KHR{nullptr};
std::atomic<MapMemory> mapMemory{nullptr};std::atomic<UnmapMemory> unmapMemory{nullptr};std::atomic<FreeMemory> freeMemory{nullptr};
std::atomic<CmdCopyBuffer> cmdCopyBuffer{nullptr};std::atomic<CmdBindIndexBuffer> cmdBindIndexBuffer{nullptr};
std::atomic<BeginCommandBuffer> beginCommandBuffer{nullptr};
std::atomic<CmdDrawIndexed> cmdDrawIndexed{nullptr};
ms::vkcap::Tracker& T(){return ms::vkcap::tracker();}

#ifdef GIBOX_VK_TINT
// The test replaces the sampled RGB channels, keeping alpha, with another view of the same image. No upload or
// queue operations are required. Only ordinary, single-image bindings of a fully observed set 0 are accepted.
#define TINT_FUNCTIONS(X) \
 X(CreateImageView) X(DestroyImageView) X(DestroyImage) X(CreateSampler) X(DestroySampler) X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) \
 X(CreatePipelineLayout) X(DestroyPipelineLayout) X(CreateShaderModule) X(DestroyShaderModule) X(CreateGraphicsPipelines) X(DestroyPipeline) \
 X(AllocateDescriptorSets) X(UpdateDescriptorSets) X(FreeDescriptorSets) X(ResetDescriptorPool) X(DestroyDescriptorPool) \
 X(AllocateCommandBuffers) X(FreeCommandBuffers) X(ResetCommandBuffer) X(ResetCommandPool) X(DestroyCommandPool) X(DestroyDevice) \
 X(CmdBindPipeline) X(CmdBindDescriptorSets) X(CmdSetViewport)
#define UPLOAD_HOOKS(X) X(CreateDevice) X(GetDeviceQueue) X(GetDeviceQueue2) X(CreateCommandPool) X(QueueSubmit)
#define UPLOAD_API(X) X(GetPhysicalDeviceMemoryProperties) X(GetPhysicalDeviceQueueFamilyProperties) X(GetPhysicalDeviceFormatProperties) X(GetPhysicalDeviceImageFormatProperties) X(GetPhysicalDeviceProperties) \
 X(CreateImage) X(GetImageMemoryRequirements) X(BindImageMemory) X(AllocateMemory) X(FreeMemory) X(CreateBuffer) X(DestroyBuffer) \
 X(CreateBufferView) X(DestroyBufferView) \
 X(GetBufferMemoryRequirements) X(BindBufferMemory) X(MapMemory) X(UnmapMemory) X(BeginCommandBuffer) X(EndCommandBuffer) \
 X(CmdCopyBufferToImage) X(CmdPipelineBarrier) X(CreateFence) X(GetFenceStatus) X(ResetFences) X(WaitForFences) X(DestroyFence) X(DeviceWaitIdle)
#define SKIN_HOOKS(X) X(CreateComputePipelines) X(CmdDispatch) X(CmdBindVertexBuffers)
#define RESOURCE_HOOKS(X) X(CreateImage) X(CmdCopyBufferToImage) X(CmdCopyBufferToImage2) X(CmdCopyBufferToImage2KHR) X(CmdDraw) \
 X(CmdCopyImage) X(CmdCopyImage2) X(CmdCopyImage2KHR) X(CmdBlitImage) X(CmdResolveImage) X(CmdClearColorImage)
#define RESOURCE_BUFFER_HOOKS(X) X(CmdUpdateBuffer) X(CmdFillBuffer) X(CmdCopyBuffer2) X(CmdCopyBuffer2KHR) \
 X(CmdCopyImageToBuffer) X(CmdCopyImageToBuffer2) X(CmdCopyImageToBuffer2KHR) X(CmdCopyQueryPoolResults) \
 X(CmdBindVertexBuffers2) X(CmdBindVertexBuffers2EXT) X(CmdExecuteCommands) X(QueueSubmit2) X(QueueSubmit2KHR) \
 X(CmdDispatchBase) X(CmdDispatchBaseKHR) X(MapMemory2) X(MapMemory2KHR) X(UnmapMemory2) X(UnmapMemory2KHR)
#define SKIN_HOST_ACCESS(X) X(GetFenceStatus) X(WaitForFences) X(QueueWaitIdle) X(DeviceWaitIdle) \
 X(GetEventStatus) X(GetQueryPoolResults) X(WaitSemaphores) X(WaitSemaphoresKHR) \
 X(GetSemaphoreCounterValue) X(GetSemaphoreCounterValueKHR) X(FlushMappedMemoryRanges) X(InvalidateMappedMemoryRanges)
#define SKIN_EVENT_WAITS(X) X(CmdWaitEvents) X(CmdWaitEvents2) X(CmdWaitEvents2KHR)
#define SHADER_PASS_HOOKS(X) X(CreateRenderPass) X(CreateRenderPass2) X(CreateRenderPass2KHR) X(DestroyRenderPass)
#define ATTACHMENT_HOOKS(X) X(CreateFramebuffer) X(DestroyFramebuffer) X(CreateSwapchainKHR) X(GetSwapchainImagesKHR) X(DestroySwapchainKHR) \
 X(CmdBeginRenderPass) X(CmdBeginRenderPass2) X(CmdBeginRenderPass2KHR) \
 X(CmdNextSubpass) X(CmdNextSubpass2) X(CmdNextSubpass2KHR) X(CmdEndRenderPass) X(CmdEndRenderPass2) X(CmdEndRenderPass2KHR) \
 X(CmdBeginConditionalRenderingEXT) X(CmdEndConditionalRenderingEXT) X(CmdBeginQuery) X(CmdEndQuery) \
 X(CmdSetStencilReference) X(CmdSetScissor) X(CmdClearAttachments) X(CmdClearDepthStencilImage) \
 X(CmdDrawIndirect) X(CmdDrawIndexedIndirect) X(CmdDispatchIndirect) X(CmdDrawIndirectCount) X(CmdDrawIndexedIndirectCount) \
 X(CmdDrawIndirectCountKHR) X(CmdDrawIndexedIndirectCountKHR) X(CmdDrawMultiEXT) X(CmdDrawMultiIndexedEXT) X(CmdBeginRendering) X(CmdBeginRenderingKHR)
#define TINT_DECLARE(F) std::atomic<PFN_vk##F> tint##F{nullptr};
TINT_FUNCTIONS(TINT_DECLARE)
#ifdef VK_KHR_maintenance6
TINT_DECLARE(CmdBindDescriptorSets2)
TINT_DECLARE(CmdBindDescriptorSets2KHR)
#endif
TINT_DECLARE(CmdSetViewportWithCount)
TINT_DECLARE(CmdSetViewportWithCountEXT)
TINT_DECLARE(CreateDescriptorPool)
TINT_DECLARE(UpdateDescriptorSetWithTemplate)
std::atomic<PFN_vkUpdateDescriptorSetWithTemplate> tintUpdateDescriptorSetWithTemplateKHR{nullptr};
std::atomic<PFN_vkQueuePresentKHR> logicQueuePresent{nullptr};
std::atomic<PFN_vkCreateSemaphore> gpuCreateSemaphore{nullptr};
std::atomic<PFN_vkDestroySemaphore> gpuDestroySemaphore{nullptr};
#undef TINT_DECLARE
#define UPLOAD_DECLARE(F) std::atomic<PFN_vk##F> up##F{nullptr};
UPLOAD_HOOKS(UPLOAD_DECLARE)
UPLOAD_API(UPLOAD_DECLARE)
SKIN_HOOKS(UPLOAD_DECLARE)
#undef UPLOAD_DECLARE
#define RESOURCE_DECLARE(F) std::atomic<PFN_vk##F> gpu##F{nullptr};
RESOURCE_HOOKS(RESOURCE_DECLARE)
RESOURCE_BUFFER_HOOKS(RESOURCE_DECLARE)
SKIN_HOST_ACCESS(RESOURCE_DECLARE)
SKIN_EVENT_WAITS(RESOURCE_DECLARE)
SHADER_PASS_HOOKS(RESOURCE_DECLARE)
ATTACHMENT_HOOKS(RESOURCE_DECLARE)
#undef RESOURCE_DECLARE
using BindIndexRange=void (VKAPI_PTR *)(VkCommandBuffer,VkBuffer,VkDeviceSize,VkDeviceSize,VkIndexType);
std::atomic<BindIndexRange> gpuCmdBindIndexBuffer2{nullptr},gpuCmdBindIndexBuffer2KHR{nullptr};
std::atomic<PFN_vkCmdSetScissorWithCount> gpuCmdSetScissorWithCount{nullptr};
std::atomic<PFN_vkCmdSetScissorWithCountEXT> gpuCmdSetScissorWithCountEXT{nullptr};
using ms::vkcap::ResourceKind;
using ms::vkcap::ResourceBinding;
namespace customShader=ms::vkshader;
namespace attachments=ms::vkattachments;
template<class T>uint64_t gpuHandle(T handle){return uint64_t(reinterpret_cast<uintptr_t>(handle));}
template<auto& Call>::VkResult trackMapMemory(VkDevice device,const VkMemoryMapInfo* info,void** data){
 const auto result=Call.load()(device,info,data);
 if(result==VK_SUCCESS&&info&&data&&*data){T().mapped(gpuHandle(info->memory),info->offset,info->size,*data);}
 return result;
}
template<auto& Call>::VkResult trackUnmapMemory(VkDevice device,const VkMemoryUnmapInfo* info){
 if(info){T().unmapped(gpuHandle(info->memory));}
 return Call.load()(device,info);
}
::VkResult resourceOnMapMemory2(VkDevice d,const VkMemoryMapInfo* info,void** data){return trackMapMemory<gpuMapMemory2>(d,info,data);}
::VkResult resourceOnMapMemory2KHR(VkDevice d,const VkMemoryMapInfoKHR* info,void** data){return trackMapMemory<gpuMapMemory2KHR>(d,info,data);}
::VkResult resourceOnUnmapMemory2(VkDevice d,const VkMemoryUnmapInfo* info){return trackUnmapMemory<gpuUnmapMemory2>(d,info);}
::VkResult resourceOnUnmapMemory2KHR(VkDevice d,const VkMemoryUnmapInfoKHR* info){return trackUnmapMemory<gpuUnmapMemory2KHR>(d,info);}

uint32_t dxgiImageFormat(VkFormat format){
 switch(format){
  case VK_FORMAT_R32G32B32A32_SFLOAT:return 2;
  case VK_FORMAT_R16G16B16A16_SFLOAT:return 10;
  case VK_FORMAT_R16G16B16A16_UNORM:return 11;
  case VK_FORMAT_R32G32_SFLOAT:return 16;
  case VK_FORMAT_A2B10G10R10_UNORM_PACK32:return 24;
  case VK_FORMAT_B10G11R11_UFLOAT_PACK32:return 26;
  case VK_FORMAT_R8G8B8A8_UNORM:return 28;
  case VK_FORMAT_R8G8B8A8_SRGB:return 29;
  case VK_FORMAT_R8G8B8A8_SNORM:return 31;
  case VK_FORMAT_R16G16_SFLOAT:return 34;
  case VK_FORMAT_R16G16_UNORM:return 35;
  case VK_FORMAT_D32_SFLOAT:return 40;
  case VK_FORMAT_R32_SFLOAT:return 41;
  case VK_FORMAT_D24_UNORM_S8_UINT:return 45;
  case VK_FORMAT_R8G8_UNORM:return 49;
  case VK_FORMAT_R8G8_SNORM:return 51;
  case VK_FORMAT_R16_SFLOAT:return 54;
  case VK_FORMAT_D16_UNORM:return 55;
  case VK_FORMAT_R16_UNORM:return 56;
  case VK_FORMAT_R8_UNORM:return 61;
  case VK_FORMAT_R8_SNORM:return 63;
  case VK_FORMAT_BC1_RGB_UNORM_BLOCK:case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:return 71;
  case VK_FORMAT_BC1_RGB_SRGB_BLOCK:case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:return 72;
  case VK_FORMAT_BC2_UNORM_BLOCK:return 74;
  case VK_FORMAT_BC2_SRGB_BLOCK:return 75;
  case VK_FORMAT_BC3_UNORM_BLOCK:return 77;
  case VK_FORMAT_BC3_SRGB_BLOCK:return 78;
  case VK_FORMAT_BC4_UNORM_BLOCK:return 80;
  case VK_FORMAT_BC4_SNORM_BLOCK:return 81;
  case VK_FORMAT_BC5_UNORM_BLOCK:return 83;
  case VK_FORMAT_BC5_SNORM_BLOCK:return 84;
  case VK_FORMAT_B8G8R8A8_UNORM:return 87;
  case VK_FORMAT_B8G8R8A8_SRGB:return 91;
  case VK_FORMAT_BC6H_UFLOAT_BLOCK:return 95;
  case VK_FORMAT_BC6H_SFLOAT_BLOCK:return 96;
  case VK_FORMAT_BC7_UNORM_BLOCK:return 98;
  case VK_FORMAT_BC7_SRGB_BLOCK:return 99;
  default:return 0;
 }
}
migoto::ImageDimensions imageDescription(const ms::vkcap::SampledShape& shape){
 const uint32_t bindings=(shape.usage&VK_IMAGE_USAGE_SAMPLED_BIT?0x08u:0)|(shape.usage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT?0x20u:0)|
                         (shape.usage&VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT?0x40u:0);
 constexpr uint32_t ordinary=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|
   VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
 const auto known=!shape.usage?0u:(shape.usage&~ordinary)?0x68u:0xe8u;
 return {shape.width,shape.height,shape.layers,shape.mips,shape.dimensions,shape.depth,shape.samples,
         dxgiImageFormat(VkFormat(shape.format)),bindings,known};
}
migoto::BufferDescription bufferDescription(const ms::vkcap::BufferShape& shape){
 const uint32_t bindings=(shape.usage&VK_BUFFER_USAGE_VERTEX_BUFFER_BIT?0x01u:0)|(shape.usage&VK_BUFFER_USAGE_INDEX_BUFFER_BIT?0x02u:0)|
                         (shape.usage&VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT?0x04u:0)|
                         (shape.usage&VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT?0x08u:0);
 constexpr uint32_t ordinary=VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_INDEX_BUFFER_BIT|VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|
   VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
 const auto known=!shape.usage?0u:(shape.usage&~ordinary)?(0x07u|(bindings&8u)):0x8fu;
 return {shape.bytes,0,bindings,known};
}

std::array<unsigned,3> imageBlock(VkFormat format){
 if(format>=VK_FORMAT_ASTC_4x4_UNORM_BLOCK&&format<=VK_FORMAT_ASTC_12x12_SRGB_BLOCK){
  constexpr unsigned blocks[][2]={{4,4},{5,4},{5,5},{6,5},{6,6},{8,5},{8,6},{8,8},{10,5},{10,6},{10,8},{10,10},{12,10},{12,12}};
  const auto& b=blocks[(format-VK_FORMAT_ASTC_4x4_UNORM_BLOCK)/2];return {b[0],b[1],16};
 }
 if(format>=VK_FORMAT_BC1_RGB_UNORM_BLOCK&&format<=VK_FORMAT_BC7_SRGB_BLOCK)
  return {4,4,(format<=VK_FORMAT_BC1_RGBA_SRGB_BLOCK||(format>=VK_FORMAT_BC4_UNORM_BLOCK&&format<=VK_FORMAT_BC4_SNORM_BLOCK))?8u:16u};
 if(format>=VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK&&format<=VK_FORMAT_EAC_R11G11_SNORM_BLOCK)
  return {4,4,(format<=VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK||format==VK_FORMAT_EAC_R11_UNORM_BLOCK||format==VK_FORMAT_EAC_R11_SNORM_BLOCK)?8u:16u};
 switch(format){
  case VK_FORMAT_R8_UNORM:case VK_FORMAT_R8_SRGB:return {1,1,1};
  case VK_FORMAT_R8G8_UNORM:case VK_FORMAT_R16_SFLOAT:case VK_FORMAT_R16_UNORM:case VK_FORMAT_R5G6B5_UNORM_PACK16:return {1,1,2};
  case VK_FORMAT_R8G8B8_UNORM:case VK_FORMAT_R8G8B8_SRGB:return {1,1,3};
  case VK_FORMAT_R8G8B8A8_UNORM:case VK_FORMAT_R8G8B8A8_SRGB:case VK_FORMAT_B8G8R8A8_UNORM:case VK_FORMAT_B8G8R8A8_SRGB:
  case VK_FORMAT_A2B10G10R10_UNORM_PACK32:case VK_FORMAT_R16G16_SFLOAT:case VK_FORMAT_R32_SFLOAT:return {1,1,4};
  case VK_FORMAT_R16G16B16A16_SFLOAT:case VK_FORMAT_R16G16B16A16_UNORM:case VK_FORMAT_R32G32_SFLOAT:return {1,1,8};
  case VK_FORMAT_R32G32B32A32_SFLOAT:return {1,1,16};
  default:return {};
 }
}
void captureAttachmentImage(VkDevice device,VkImage image,const VkImageCreateInfo& info);
void invalidateSceneImageWrite(VkCommandBuffer command,VkImage image);
::VkResult resourceOnCreateImage(VkDevice d,const VkImageCreateInfo* p,const VkAllocationCallbacks* a,VkImage* out){
 const auto result=gpuCreateImage.load()(d,p,a,out);
 constexpr auto attachment=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
 if(result==VK_SUCCESS&&p&&out&&(p->usage&attachment)){captureAttachmentImage(d,*out,*p);}
 constexpr auto writable=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_STORAGE_BIT;
 if(result==VK_SUCCESS&&T().gpuEnabled()&&p&&out&&(p->usage&VK_IMAGE_USAGE_SAMPLED_BIT)){
  const bool hashable=p->imageType==VK_IMAGE_TYPE_2D&&!(p->usage&writable)&&p->samples==VK_SAMPLE_COUNT_1_BIT;
  const auto block=hashable?imageBlock(p->format):std::array<unsigned,3>{};
  T().imageCreated(gpuHandle(*out),p->extent.width,p->extent.height,p->mipLevels,p->arrayLayers,
                   block[0],block[1],block[2],unsigned(p->format),unsigned(p->imageType)+1,p->extent.depth,p->samples,p->usage,dxgiImageFormat(p->format));
 }
 return result;
}
template<class R>void resourceImageCopies(VkCommandBuffer c,VkBuffer b,VkImage image,unsigned n,const R* copies){
 if(n&&copies){invalidateSceneImageWrite(c,image);}
 if(!copies||!T().gpuEnabled())return;
 for(unsigned i=0;i<n;i++){
  const auto& r=copies[i];const auto& sub=r.imageSubresource;
  if(sub.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT)continue;
  const bool complete=sub.layerCount==1&&!r.imageOffset.x&&!r.imageOffset.y&&!r.imageOffset.z&&r.imageExtent.depth==1;
  if(sub.layerCount>256)T().imageChanged(gpuHandle(c),gpuHandle(image),sub.mipLevel,1,sub.baseArrayLayer+256,sub.layerCount-256);
  for(unsigned j=0;j<std::min(sub.layerCount,256u);j++)T().copiedImage(gpuHandle(c),gpuHandle(b),gpuHandle(image),
   {r.bufferOffset,r.bufferRowLength,sub.mipLevel,sub.baseArrayLayer+j,r.imageExtent.width,r.imageExtent.height,complete,
    uint32_t(r.imageOffset.x),uint32_t(r.imageOffset.y),r.bufferImageHeight,j,
    r.imageOffset.x>=0&&r.imageOffset.y>=0&&!r.imageOffset.z&&r.imageExtent.depth==1});
 }
}
void resourceOnCmdCopyBufferToImage(VkCommandBuffer c,VkBuffer b,VkImage i,VkImageLayout l,uint32_t n,const VkBufferImageCopy* r){
 resourceImageCopies(c,b,i,n,r);gpuCmdCopyBufferToImage.load()(c,b,i,l,n,r);
}
void resourceCopyBufferToImage2(VkCommandBuffer c,const VkCopyBufferToImageInfo2* p){if(p)resourceImageCopies(c,p->srcBuffer,p->dstImage,p->regionCount,p->pRegions);}
void resourceOnCmdCopyBufferToImage2(VkCommandBuffer c,const VkCopyBufferToImageInfo2* p){resourceCopyBufferToImage2(c,p);gpuCmdCopyBufferToImage2.load()(c,p);}
void resourceOnCmdCopyBufferToImage2KHR(VkCommandBuffer c,const VkCopyBufferToImageInfo2* p){resourceCopyBufferToImage2(c,p);gpuCmdCopyBufferToImage2KHR.load()(c,p);}
void resourceCopyBuffer2(VkCommandBuffer c,const VkCopyBufferInfo2* p){if(p&&p->pRegions)for(unsigned i=0;i<p->regionCount;i++){
 const auto& r=p->pRegions[i];const ms::vkcap::Copy copy{r.srcOffset,r.dstOffset,r.size};T().copied(gpuHandle(p->srcBuffer),gpuHandle(p->dstBuffer),&copy,1,gpuHandle(c));}}
void resourceOnCmdCopyBuffer2(VkCommandBuffer c,const VkCopyBufferInfo2* p){resourceCopyBuffer2(c,p);gpuCmdCopyBuffer2.load()(c,p);}
void resourceOnCmdCopyBuffer2KHR(VkCommandBuffer c,const VkCopyBufferInfo2* p){resourceCopyBuffer2(c,p);gpuCmdCopyBuffer2KHR.load()(c,p);}
void resourceOnCmdUpdateBuffer(VkCommandBuffer c,VkBuffer b,VkDeviceSize o,VkDeviceSize n,const void* data){
 T().updated(gpuHandle(c),gpuHandle(b),o,n,data);gpuCmdUpdateBuffer.load()(c,b,o,n,data);
}
void resourceOnCmdFillBuffer(VkCommandBuffer c,VkBuffer b,VkDeviceSize o,VkDeviceSize n,uint32_t data){
 T().updated(gpuHandle(c),gpuHandle(b),o,n,nullptr,data);gpuCmdFillBuffer.load()(c,b,o,n,data);
}
void resourceOnCmdCopyImageToBuffer(VkCommandBuffer c,VkImage img,VkImageLayout layout,VkBuffer dst,
                                    uint32_t count,const VkBufferImageCopy* regions){
 T().updated(gpuHandle(c),gpuHandle(dst),0,VK_WHOLE_SIZE,nullptr);
 gpuCmdCopyImageToBuffer.load()(c,img,layout,dst,count,regions);
}
void resourceOnCmdCopyImageToBuffer2(VkCommandBuffer c,const VkCopyImageToBufferInfo2* info){
 if(info){T().updated(gpuHandle(c),gpuHandle(info->dstBuffer),0,VK_WHOLE_SIZE,nullptr);}
 gpuCmdCopyImageToBuffer2.load()(c,info);
}
void resourceOnCmdCopyImageToBuffer2KHR(VkCommandBuffer c,const VkCopyImageToBufferInfo2* info){
 if(info){T().updated(gpuHandle(c),gpuHandle(info->dstBuffer),0,VK_WHOLE_SIZE,nullptr);}
 gpuCmdCopyImageToBuffer2KHR.load()(c,info);
}
void resourceOnCmdCopyQueryPoolResults(VkCommandBuffer c,VkQueryPool pool,uint32_t first,uint32_t count,
                                       VkBuffer dst,VkDeviceSize offset,VkDeviceSize stride,VkQueryResultFlags flags){
 T().updated(gpuHandle(c),gpuHandle(dst),offset,VK_WHOLE_SIZE,nullptr);
 gpuCmdCopyQueryPoolResults.load()(c,pool,first,count,dst,offset,stride,flags);
}
struct PublicPass;
bool renderTextureDraw(VkCommandBuffer command,const ms::vkcap::RenderDraw& draw,PublicPass& observation);
void resourceOnCmdDraw(VkCommandBuffer c,uint32_t n,uint32_t i,uint32_t first,uint32_t instance);
template<class R>void resourceImageWrites(VkCommandBuffer c,VkImage dst,uint32_t n,const R* regions){
 if(n&&regions){invalidateSceneImageWrite(c,dst);}
 if(regions&&T().gpuEnabled())for(uint32_t i=0;i<n;i++){
  const auto& r=regions[i].dstSubresource;T().imageChanged(gpuHandle(c),gpuHandle(dst),r.mipLevel,1,r.baseArrayLayer,r.layerCount);
 }
}
template<class R>void resourceCopyImages(VkCommandBuffer c,VkImage s,VkImage d,uint32_t n,const R* p){
 if(n&&p){invalidateSceneImageWrite(c,d);}
 if(p&&T().gpuEnabled())for(uint32_t i=0;i<n;i++){
  const auto& r=p[i];
  auto copy=[&](const VkImageSubresourceLayers& sub,const VkOffset3D& offset,unsigned layer){
   return ms::vkcap::ImageCopy{0,0,sub.mipLevel,sub.baseArrayLayer+layer,r.extent.width,r.extent.height,
                             sub.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT&&!offset.x&&!offset.y&&!offset.z&&r.extent.depth==1};
  };
  for(unsigned layer=0;layer<std::min(r.dstSubresource.layerCount,256u);layer++){
   auto from=copy(r.srcSubresource,r.srcOffset,layer);from.whole=from.whole&&layer<r.srcSubresource.layerCount;
   T().copiedTexture(gpuHandle(c),gpuHandle(s),gpuHandle(d),from,copy(r.dstSubresource,r.dstOffset,layer));
  }
 }
}
void resourceOnCmdCopyImage(VkCommandBuffer c,VkImage s,VkImageLayout sl,VkImage d,VkImageLayout dl,uint32_t n,const VkImageCopy* p){
 resourceCopyImages(c,s,d,n,p);gpuCmdCopyImage.load()(c,s,sl,d,dl,n,p);
}
void resourceOnCmdCopyImage2(VkCommandBuffer c,const VkCopyImageInfo2* p){
 if(p){resourceCopyImages(c,p->srcImage,p->dstImage,p->regionCount,p->pRegions);}
 gpuCmdCopyImage2.load()(c,p);
}
void resourceOnCmdCopyImage2KHR(VkCommandBuffer c,const VkCopyImageInfo2* p){
 if(p){resourceCopyImages(c,p->srcImage,p->dstImage,p->regionCount,p->pRegions);}
 gpuCmdCopyImage2KHR.load()(c,p);
}
void resourceOnCmdBlitImage(VkCommandBuffer c,VkImage s,VkImageLayout sl,VkImage d,VkImageLayout dl,uint32_t n,const VkImageBlit* p,VkFilter filter){
 resourceImageWrites(c,d,n,p);gpuCmdBlitImage.load()(c,s,sl,d,dl,n,p,filter);
}
void resourceOnCmdResolveImage(VkCommandBuffer c,VkImage s,VkImageLayout sl,VkImage d,VkImageLayout dl,uint32_t n,const VkImageResolve* p){
 resourceImageWrites(c,d,n,p);gpuCmdResolveImage.load()(c,s,sl,d,dl,n,p);
}
void resourceOnCmdClearColorImage(VkCommandBuffer c,VkImage i,VkImageLayout l,const VkClearColorValue* v,uint32_t n,const VkImageSubresourceRange* p){
 if(n&&p){invalidateSceneImageWrite(c,i);}
 if(p&&T().gpuEnabled())for(uint32_t j=0;j<n;j++)T().imageChanged(gpuHandle(c),gpuHandle(i),p[j].baseMipLevel,p[j].levelCount,p[j].baseArrayLayer,p[j].layerCount);
 gpuCmdClearColorImage.load()(c,i,l,v,n,p);
}
void trackExecutedResources(VkCommandBuffer c,uint32_t n,const VkCommandBuffer* p);
void resourceOnCmdExecuteCommands(VkCommandBuffer c,uint32_t n,const VkCommandBuffer* p){
 if(T().gpuBuffersEnabled()&&p)for(uint32_t i=0;i<n;i++)T().executeCommands(gpuHandle(c),gpuHandle(p[i]));
 if((T().hotReload||T().renderTextures)&&n&&p){trackExecutedResources(c,n,p);}
 gpuCmdExecuteCommands.load()(c,n,p);
}
void submittedCommand(VkQueue queue,VkCommandBuffer command,bool supported=true,uint64_t hostEpoch=0);
void resolveSkinSubmit2(VkQueue queue,uint32_t n,const VkSubmitInfo2* p);
void restoreSkinGate(VkCommandBuffer command);
uint64_t skinSubmitHostEpoch(uint32_t n,const VkSubmitInfo2* p);
::VkResult resourceSubmitted2(VkQueue queue,::VkResult result,uint32_t n,const VkSubmitInfo2* p,uint64_t hostEpoch){
 if(p)for(uint32_t i=0;i<n;i++)for(uint32_t j=0;j<p[i].commandBufferInfoCount;j++){
  const auto& info=p[i].pCommandBufferInfos[j];
  if(result==VK_SUCCESS){submittedCommand(queue,info.commandBuffer,!p[i].flags&&info.deviceMask<=1,hostEpoch);}
  else{restoreSkinGate(info.commandBuffer);}
 }
 return result;
}
void serviceUploads(VkQueue queue);
::VkResult resourceOnQueueSubmit2(VkQueue q,uint32_t n,const VkSubmitInfo2* p,VkFence f){
 if(T().renderTextures){serviceUploads(q);}
 const auto epoch=skinSubmitHostEpoch(n,p);
 resolveSkinSubmit2(q,n,p);
 return resourceSubmitted2(q,gpuQueueSubmit2.load()(q,n,p,f),n,p,epoch);
}
::VkResult resourceOnQueueSubmit2KHR(VkQueue q,uint32_t n,const VkSubmitInfo2* p,VkFence f){
 if(T().renderTextures){serviceUploads(q);}
 const auto epoch=skinSubmitHostEpoch(n,p);
 resolveSkinSubmit2(q,n,p);
 return resourceSubmitted2(q,gpuQueueSubmit2KHR.load()(q,n,p,f),n,p,epoch);
}

constexpr size_t tintBindings=12,tintSetLimit=256;
using TintViews=std::array<VkImageView,tintBindings>;
using TintSamplers=std::array<VkSampler,tintBindings>;
using TintBuffers=std::array<std::tuple<VkBuffer,VkDeviceSize,VkDeviceSize>,tintBindings>;
using SkinTextureSlots=std::array<unsigned,3>;
constexpr unsigned maxSkinVertexBindings=8;
struct SkinAttributeLayout {
 unsigned stride=0;
 std::array<uint8_t,32> bytes{}; // 0 is unused, otherwise the byte offset in the MOD's attribute stream plus one
 bool operator<(const SkinAttributeLayout& other)const{return std::tie(stride,bytes)<std::tie(other.stride,other.bytes);}
 bool packed()const{
  if(stride!=20)return false;
  for(unsigned i=0;i<stride;i++)if(bytes[i]&&bytes[i]!=i+1)return false;
  return true;
 }
};
struct SkinDrawLayout {
 unsigned bindings=0; // bitmask for streams that need rebinding, excluding the game's constant streams
 SkinAttributeLayout attributes;
};
struct VertexFormat {
 unsigned stride=0;
 VkVertexInputRate rate{};
 std::vector<std::pair<uint32_t,VkFormat>> attributes;
 bool operator==(const VertexFormat& rhs)const{
  return std::tie(stride,rate,attributes)==std::tie(rhs.stride,rhs.rate,rhs.attributes);
 }
};
struct TintImg {VkImageViewCreateInfo info{};uint64_t generation=0;std::array<VkImageView,2> colored{};};
using MixedBindings=std::array<std::pair<VkDescriptorType,VkShaderStageFlags>,tintBindings>;
struct MixedLayout {MixedBindings bindings;uint32_t writtenMask,imageMask;};
struct TintSet {
 VkDescriptorPool pool{};uint32_t shape=0,written=0;
 std::array<VkDescriptorImageInfo,tintBindings> images{};
 struct Cache {VkDescriptorSet set{};uint64_t generation=0,serial=0;};std::array<Cache,2> cache{};
 std::map<std::tuple<TintViews,TintSamplers,TintBuffers,uint32_t>,Cache> textureCache{};
 std::shared_ptr<const MixedLayout> mixed{};
 std::map<unsigned,VkDescriptorBufferInfo> buffers{};
};
struct CommandPins {
 std::set<VkDescriptorSet> sets;
 std::set<VkBuffer> buffers;
 std::set<uint64_t> catalogs;
 std::set<VkPipeline> pipelines{};
};
uint64_t commandPinsRevision=1; // guarded by TintState::mutex
uint64_t geometryRevision=1;
struct ResumedPass;
struct CompositionRecording;
struct DeferredRecording;
struct RecordedFragmentRate {
 PFN_vkCmdSetFragmentShadingRateKHR command{};
 VkExtent2D size{};
 std::array<VkFragmentShadingRateCombinerOpKHR,2> combiners{};
};
std::atomic<bool> trackShaderViewports{false};
struct RecordedViewports {
 std::vector<VkViewport> values;
 uint32_t known=0,count=0;
 PFN_vkCmdSetViewportWithCount countSetter=nullptr;
 void set(uint32_t first,uint32_t n,const VkViewport* source,PFN_vkCmdSetViewportWithCount setter){
  countSetter=setter;
  if(setter){known=0;}
  count=setter?n:0;
  if(!source||!n||first>=32||n>32-first){known=count=0;return;}
  if(values.size()<first+n){values.resize(first+n);}
  std::copy_n(source,n,values.begin()+first);
  known|=(UINT32_MAX>>(32-n))<<first;
 }
};
struct SkinSource {
 VkBuffer rest{},weights{};unsigned vertices=0,bones=0;uint64_t revision=0;
 ms::vkcap::SkinInputIdentity restIdentity{},blendIdentity{},outputIdentity{};
 uint64_t preparedCatalog=0;
 std::vector<unsigned> preparedProfiles{};
 uint64_t inputCatalog=0;
 std::vector<unsigned> verifiedInputs{};
};
struct SkinVertices {
 uint32_t first=0,end=0;
 // At most two windows. Closing smaller holes may do extra work but cannot
 // exclude an input that a later draw or another material actually uses.
 uint32_t gapBegin=0,gapEnd=0;
 uint32_t count()const{return end-first;}
 uint32_t processed()const{return count()-(gapEnd-gapBegin);}
 bool covers(SkinVertices needed)const{
  if(!needed.count())return true;
  if(first>needed.first||end<needed.end)return false;
  return gapBegin==gapEnd||needed.end<=gapBegin||needed.first>=gapEnd||
         (needed.gapBegin<=gapBegin&&needed.gapEnd>=gapEnd);
 }
 void include(SkinVertices other){
  if(!other.count())return;
  if(!count()){*this=other;return;}
  if(covers(other))return;
  if(other.covers(*this)){*this=other;return;}
  std::array<std::pair<uint32_t,uint32_t>,4> spans{};
  size_t n=0;
  for(const auto range:{*this,other}){
   if(range.gapEnd>range.gapBegin){
    spans[n++]={range.first,range.gapBegin};spans[n++]={range.gapEnd,range.end};
   }else spans[n++]={range.first,range.end};
  }
  std::sort(spans.begin(),spans.begin()+n);
  first=spans[0].first;end=spans[0].second;gapBegin=gapEnd=0;
  for(size_t i=1;i<n;++i){
   if(spans[i].first>end&&spans[i].first-end>gapEnd-gapBegin){
    gapBegin=end;gapEnd=spans[i].first;
   }
   end=std::max(end,spans[i].second);
  }
 }
};
struct SkinProduction {
 uint64_t revision;
 VkBuffer vertex;
 SkinVertices coverage{0,UINT32_MAX};
};
struct SkinSubmission {
 SkinProduction output;
 VkQueue queue;
 uint64_t execution,hostEpoch;
};
using SkinOutputKey=std::pair<VkBuffer,uint64_t>;
struct SkinUse {
 std::shared_ptr<const ms::VulkanSkinPayload> mesh;
 std::set<std::pair<uint32_t,uint32_t>> ranges;
};
using SkinUses=std::map<std::pair<uint64_t,uint64_t>,SkinUse>; // source dispatch, packed mesh version
struct SkinNeed {
 SkinOutputKey key;
 VkBuffer vertex{};
 ms::vkcap::ResourceBinding range{};
 VkBuffer rest{},blend{};
 ms::vkcap::SkinInputIdentity restIdentity{},blendIdentity{};
 unsigned vertices=0,bones=0;
 SkinVertices required{};
};
struct SkinGatePage;
// An overlay is shared by all successful geometry branches of one scene side.
// Only private, fully reinitialised scratch is touched before this final draw.
struct LayerVote {
 size_t first=0;
 unsigned enabled=0;
 bool armed=false;
};
using LayerVotes=std::array<std::shared_ptr<LayerVote>,2>;
struct SkinGate {
 std::vector<SkinNeed> needs;
 std::vector<uint32_t> instances; // element 0 is the native fallback; all others belong to the INI branch
 unsigned profile=0;
 size_t first=0;
 bool replacement=false;
 SkinUse use{};
 VkBuffer current{};
 uint64_t revision=0,meshVersion=0;
 unsigned textures=0;
 ms::vkcap::SkinOrder failure=ms::vkcap::SkinOrder::SubmitContext;
 std::shared_ptr<LayerVotes> layers{};
};
std::atomic<size_t> activeSkinGateRecordings{0};
struct SkinGateRecording {
 std::shared_ptr<SkinGatePage> page;
 std::vector<SkinGate> gates;
 size_t entries=0;
 uint64_t catalog=0;
 bool submitted=false;
 SkinGateRecording(){activeSkinGateRecordings.fetch_add(1,std::memory_order_relaxed);}
 ~SkinGateRecording(){activeSkinGateRecordings.fetch_sub(1,std::memory_order_relaxed);}
};
void mergeSkinUse(SkinUses& destination,const SkinUses::key_type& identity,const SkinUse& use){
 if(destination.size()>=128&&!destination.count(identity)){T().skinUsageOmitted.fetch_add(1,std::memory_order_relaxed);return;}
 auto& combined=destination[identity];combined.mesh=use.mesh;
 for(const auto& range:use.ranges){
  if(combined.ranges.size()>=128&&!combined.ranges.count(range)){T().skinUsageOmitted.fetch_add(1,std::memory_order_relaxed);continue;}
  combined.ranges.insert(range);
 }
}
void mergeSkinUses(SkinUses& destination,const SkinUses& source){
 for(const auto& [identity,use]:source)mergeSkinUse(destination,identity,use);
}
uint64_t consumedSkinVertices(const SkinUses& uses){
 struct Coverage {
  std::weak_ptr<const ms::VulkanSkinPayload> mesh;
  decltype(SkinUse::ranges) ranges;
  uint64_t vertices;
 };
 static thread_local std::vector<Coverage> recent;
 uint64_t count=0;
 for(const auto& entry:uses){
  const auto& use=entry.second;
  const auto found=std::find_if(recent.begin(),recent.end(),[&](const auto& cached){
   return cached.mesh.lock()==use.mesh&&cached.ranges==use.ranges;
  });
  if(found!=recent.end()){
   count+=found->vertices;
   std::rotate(found,std::next(found),recent.end());
   continue;
  }
  const auto& mesh=*use.mesh;
  std::vector<bool> used(mesh.vertices);
  uint64_t covered=0,vertices=0;
  for(const auto& [first,end]:use.ranges){
   for(uint64_t i=std::max<uint64_t>(covered,first);i<end;i++){
    const auto* index=mesh.indices.data()+i*mesh.indexBytes;
    const auto vertex=mesh.indexBytes==2?uint32_t(index[0])|(uint32_t(index[1])<<8):ms::u32(index);
    if(vertex<mesh.vertices&&!used[vertex]){used[vertex]=true;++vertices;}
   }
   covered=std::max<uint64_t>(covered,end);
  }
  if(recent.size()>=32){recent.erase(recent.begin());}
  recent.push_back({use.mesh,use.ranges,vertices});
  count+=vertices;
 }
 return count;
}
struct PublicRecording;
struct TintCmd {
 VkCommandPool pool{};
 VkCommandBufferLevel level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;
 VkPipeline pipeline{};VkPipelineLayout layout{};VkDescriptorSet set{};
 VkPipelineLayout sampledLayout{};std::array<VkDescriptorSet,8> sampledSets{};
 uint32_t graphicsSetsUsed=0;
 std::shared_ptr<const customShader::PipelineLayout> boundSetZeroLayout{};
 VkPipeline compute{};VkPipelineLayout computeLayout{};std::array<VkDescriptorSet,2> computeSets{};
 VkPipelineLayout computeRestoreLayout{};
 std::shared_ptr<const customShader::PipelineLayout> computeRestoreRecipe{};
 std::array<VkDescriptorSet,8> computeRestoreSets{};
 std::array<std::vector<uint32_t>,8> computeRestoreOffsets{};
 bool computeRestoreUnknown=false;
 std::array<VkBuffer,maxSkinVertexBindings> vertex{};std::array<VkDeviceSize,maxSkinVertexBindings> vertexOffset{};
 VkBuffer index{};VkDeviceSize indexOffset=0;VkIndexType indexType=VK_INDEX_TYPE_MAX_ENUM;
 VkDeviceSize indexSize=VK_WHOLE_SIZE;BindIndexRange indexRange=nullptr;
 std::set<VkBuffer> skinProduced{};
 std::map<SkinOutputKey,SkinProduction> sharedProduced{};
 std::map<VkBuffer,SkinSource> skinSources{};
 VkCommandBufferUsageFlags beginFlags=0;
 std::unique_ptr<SkinGateRecording> skinGates{};
 std::shared_ptr<PublicRecording> publicRecording{};
 bool waitsForHost=false;
 SkinUses skinUses{};
 std::set<uint64_t> skinCatalogs{};
 std::set<VkBuffer> gpuBuffers{};
 std::set<VkDescriptorSet> gpuSets{};
 std::set<VkPipeline> gpuPipelines{};
 std::set<std::shared_ptr<const void>,std::owner_less<std::shared_ptr<const void>>> attachmentPins{};
 attachments::Recording targets{};
 std::shared_ptr<const ResumedPass> isolatedPass{};
 std::shared_ptr<const ResumedPass> preservedPass{};
 bool conditionalRendering=false;
 uint32_t openQueries=0;
 bool queryStateUnknown=false;
 RecordedViewports recordedViewports{};
 std::array<std::optional<uint32_t>,2> stencilReference{};
 RecordedFragmentRate fragmentRate{};
 bool fragmentRateKnown=false;
 std::unique_ptr<CompositionRecording> composition{};
 std::unique_ptr<DeferredRecording> deferred{};
 void pin(VkDescriptorSet value){if(gpuSets.insert(value).second){++commandPinsRevision;}}
 void pinBuffer(VkBuffer value){if(gpuBuffers.insert(value).second){++commandPinsRevision;}}
 void pinCatalog(uint64_t value){if(skinCatalogs.insert(value).second){++commandPinsRevision;}}
 void pinPipeline(VkPipeline value){if(gpuPipelines.insert(value).second){++commandPinsRevision;}}
 void forgetPins(){if(!gpuSets.empty()||!gpuBuffers.empty()||!skinCatalogs.empty()||!gpuPipelines.empty()){++commandPinsRevision;}}
};
struct TextureGpu {
 VkImage image{};VkDeviceMemory memory{};VkImageView view{};uint64_t bytes=0;
 VkFormat format=VK_FORMAT_UNDEFINED;unsigned mips=0;uint64_t payload=0,submittedAt=0;
};
using TemporaryImageKey=std::tuple<uint64_t,std::string,attachments::ImageSpec>;
using TemporaryImageGroupKey=std::vector<TemporaryImageKey>;
using ResumeKey=std::pair<VkRenderPass,uint64_t>;
using OutputFramebufferKey=std::tuple<ResumeKey,VkFramebuffer,uint64_t,std::vector<std::pair<VkImageView,uint64_t>>,std::optional<uint16_t>,bool>;
struct OwnedRenderTarget : customShader::RenderTarget {
 VkDevice device{};
 PFN_vkDestroyRenderPass destroy=nullptr;
 ~OwnedRenderTarget(){if(pass){destroy(device,pass,nullptr);}}
};
struct ResumedPass {
 static constexpr uint64_t preservationWindow=8; // graphics queue submissions
 VkRenderPass handle{};
 VkRenderPass first{},final{};
 uint64_t used=0;
 bool unavailable=false;
 VkFramebuffer framebuffer{};
 std::vector<std::shared_ptr<const void>> views{};
 std::shared_ptr<const customShader::RenderTarget> independent{};
 std::map<std::pair<VkFramebuffer,uint64_t>,uint64_t> preservationDemand;
 void expectPreservation(const attachments::Recording& recording,uint64_t clock){
  for(auto it=preservationDemand.begin();it!=preservationDemand.end();){
   if(clock-it->second>preservationWindow){it=preservationDemand.erase(it);}
   else{++it;}
  }
  preservationDemand[{recording.framebuffer,recording.framebufferGeneration}]=clock;
 }
 bool expectsPreservation(const attachments::Recording& recording,uint64_t clock)const{
  const auto found=preservationDemand.find({recording.framebuffer,recording.framebufferGeneration});
  return found!=preservationDemand.end()&&clock-found->second<=preservationWindow;
 }
};
struct ResumeRequest {
 attachments::ResumePass resume;
 std::optional<std::pair<attachments::ResumePass,attachments::ResumePass>> preservation;
};
struct OutputFramebufferRequest {
 attachments::ResumePass renderPass;
 std::optional<customShader::RenderTargetLayout> independent;
};
struct PresentImage {
 VkImageView view{};
 VkCommandBuffer command{};
 VkFence fence{};
 VkSemaphore rendered{};
 bool pending=false,submitted=false,rejected=false;
 TintCmd state{};
};
enum class PresentResult {Empty,Sync,Swapchain,Busy,Plan,Submit,Drawn,Count};
struct TemporaryImage {
 TextureGpu gpu;
 migoto::Ref reference;
 uint64_t lastUse=0,retryAt=0;
 uint64_t retainUntil=0;
 const char* error=nullptr;
 const char* waiting="Vulkan 临时附件尚未就绪";
};
struct TemporaryImageGroup {
 uint64_t lastUse=0,retryAt=0;
 const char* error=nullptr;
 bool queued=false;
};
struct SkinImageFile {std::string dir,generation;uint64_t size=0;std::string manifest{};};
struct SkinImage {
 std::shared_ptr<const SkinImageFile> file;ms::TexRef ref;bool linear=false;
 std::string raw{};bool circle=false;float aspect=0;int fit=-1;
 std::string mipFile{};
 std::optional<ms::texdiag::ModTexture::Blocks> blocks{};
 std::string label{};
 std::string copyTarget{};
 std::shared_ptr<ms::Texture> decodedPublic{};
};
using ImageKey=std::tuple<std::string,std::string,std::string,std::string,uint64_t,uint64_t,unsigned,unsigned,
                          bool,bool,float,int,std::string>;
ImageKey imageKey(const SkinImage& image){
 return {image.file->dir,image.file->generation,image.file->manifest,image.raw,image.ref.off,image.ref.len,
         image.ref.w,image.ref.h,image.linear,image.circle,image.aspect,image.fit,image.copyTarget};
}
struct ResidentImage {TextureGpu gpu;uint64_t used=0;};
struct TextureRoute {
 uint32_t check=0;std::optional<uint32_t> ib;
 std::vector<ms::vkcap::ResourceMatch> terms;
 int64_t first=-1,count=-1,firstVertex=-1,vertices=-1,limit=-1;
 int64_t instances=-1,firstInstance=-1;
 std::optional<int32_t> baseVertex;
 uint32_t total=0;
 unsigned thisSet=0,thisBinding=~0u,ui=0;
 bool semantic=false;
};
struct IniGeometry {
 static constexpr unsigned blockSize=128;
 using Range=std::pair<uint32_t,uint32_t>;
 ms::Bytes bytes;
 unsigned stride=0,indexWidth=0;
 VkFormat typedFormat=VK_FORMAT_UNDEFINED;
 bool texels=false;
 std::vector<Range> indexBlocks;
 uint32_t index(size_t i)const{
  const auto* p=bytes.data()+i*indexWidth;
  const uint32_t low=uint32_t(p[0])|(uint32_t(p[1])<<8);
  return indexWidth==2?low:low|(uint32_t(p[2])<<16)|(uint32_t(p[3])<<24);
 }
 static void include(Range& range,Range values){
  range.first=std::min(range.first,values.first);range.second=std::max(range.second,values.second);
 }
 void buildIndexRanges(){
  if(!indexWidth)return;
  const auto count=bytes.size()/indexWidth;
  const auto blocks=(count+blockSize-1)/blockSize;
  size_t leaves=1;
  while(leaves<blocks){leaves*=2;}
  indexBlocks.assign(leaves*2,{UINT32_MAX,0});
  for(size_t i=0;i<count;i++){const auto value=index(i);include(indexBlocks[leaves+i/blockSize],{value,value});}
  for(size_t i=leaves-1;i>0;i--){
   include(indexBlocks[i],indexBlocks[i*2]);include(indexBlocks[i],indexBlocks[i*2+1]);
  }
 }
 std::optional<Range> range(uint32_t first,uint32_t count)const{
  uint64_t begin=first,end=uint64_t(first)+count;
  if(indexBlocks.empty()||!count||end>bytes.size()/indexWidth)return {};
  Range result{UINT32_MAX,0};
  while(begin<end&&begin%blockSize){const auto value=index(begin++);include(result,{value,value});}
  while(begin<end&&end%blockSize){const auto value=index(--end);include(result,{value,value});}
  for(size_t a=indexBlocks.size()/2+begin/blockSize,b=indexBlocks.size()/2+end/blockSize;a<b;a/=2,b/=2){
   if(a&1){include(result,indexBlocks[a++]);}
   if(b&1){include(result,indexBlocks[--b]);}
  }
  return result;
 }
};
using IniGeometryAsset=std::shared_ptr<const IniGeometry>;
// File-backed, immutable INI buffers can be shared by model and standalone draw programs.
// The catalog worker checks bytes before publishing an asset. Its pointer is the GPU cache key.
IniGeometryAsset internIniGeometry(std::shared_ptr<IniGeometry> asset){
 using Key=std::tuple<size_t,unsigned,unsigned,VkFormat,bool,uint32_t>;
 static std::mutex mutex;
 static std::multimap<Key,std::weak_ptr<const IniGeometry>> cached;
 const auto hash=ms::vkcap::crc32c(0,asset->bytes.data(),asset->bytes.size());
 const Key key{asset->bytes.size(),asset->stride,asset->indexWidth,asset->typedFormat,asset->texels,hash};
 {
  std::lock_guard<std::mutex> lock(mutex);
  if(cached.size()>=4096){
   for(auto it=cached.begin();it!=cached.end();){if(it->second.expired())it=cached.erase(it);else ++it;}
  }
  auto [it,end]=cached.equal_range(key);
  while(it!=end){
   if(auto existing=it->second.lock()){
    if(existing->bytes==asset->bytes)return existing;
    ++it;
   }else it=cached.erase(it);
  }
 }
 if(asset->indexWidth)asset->buildIndexRanges();
 std::lock_guard<std::mutex> lock(mutex);
 auto [it,end]=cached.equal_range(key);
 for(;it!=end;++it){
  if(auto existing=it->second.lock();existing&&existing->bytes==asset->bytes)return existing;
 }
 if(cached.size()<4096)cached.emplace(key,asset);
 return asset;
}
using ModelShaderStates=std::map<std::string,customShader::ShaderPtr>;
struct ShaderResourceAssets {
 std::map<std::string,IniGeometryAsset> buffers;
 std::map<std::string,std::pair<VkFilter,VkSamplerAddressMode>> shaderSamplers;
 std::set<std::string> parameterBuffers;
 bool computeImages=false;
};
struct PublicIni {
 ModelShaderStates modelStates;
 customShader::ShaderPtr texFxComposite;
 ShaderResourceAssets graphicsAssets;
 struct Observer {
  std::string section;
  std::vector<ms::vkcap::ResourceMatch> terms;
  std::optional<float> filter{};
  bool commands=false;
  std::optional<ms::vkcap::ResourceSlot> slot{};
  bool textureOnly=false;
  std::optional<uint32_t> originalHash{};
  std::map<std::string,migoto::FuzzyNumber> ranges{};
  bool matches(const ms::vkcap::RenderDraw& draw,uint32_t first)const{
   for(const auto& [key,test]:ranges){
    if(draw.opaque())return false;
    if(key=="instance_count"){if(!test.matches(draw.instances))return false;}
    else if(key=="first_instance"){if(!test.matches(draw.firstInstance))return false;}
    else if(key==(draw.indexed?"first_index":"first_vertex")){if(!test.matches(first))return false;}
    else if(key==(draw.indexed?"index_count":"vertex_count")){if(!test.matches(draw.count))return false;}
    else return false;
   }
   return true;
  }
 };
 std::vector<migoto::IniFile> files;
 std::string persistFile;
 std::shared_ptr<const migoto::CpuBuffers> cpuBuffers;
 struct Buffer {std::string definition;IniGeometryAsset asset;};
 std::map<std::string,Buffer> buffers;
 struct Image {std::string definition;SkinImage asset;};
 std::map<std::string,Image> images;
 std::array<std::unordered_map<uint32_t,std::vector<Observer>>,6> observers;
 // A bare TextureOverride hash is not a declaration of a resource type.
 // A slot restriction is present only for an explicit Android selector.
 std::unordered_map<uint32_t,std::vector<Observer>> indexObservers,resourceObservers;
 std::map<std::string,int> priorities;
 std::set<std::string> filterSections;
 bool observesResources()const{return !indexObservers.empty()||!resourceObservers.empty();}
 std::array<uint32_t,2> observerStages{};
 std::set<std::string> observedSections;
 std::set<std::string> observationScopes,namespaces;
 bool bundledGuide=false;
 // Runtime takes the prepared engine. A later import still needs the
 // declarations without inspecting mutable render-thread state.
 migoto::IniSet declarations;
 std::map<std::string,migoto::ResourceDef> definitions;
 mutable std::shared_ptr<migoto::Engine> prepared;
};
// Only immutable draw facts survive recording. Do not retain a DrawInfo
// callback referring to the recording thread, TintCmd or current descriptor sets.
struct PublicResourceCall {
 struct Hit {const PublicIni::Observer* rule;ms::vkcap::ObservationIdentity id;};
 std::vector<Hit> hits;
 migoto::DrawArguments args;
 std::optional<std::array<uint32_t,2>> extent;
 std::map<std::string,float> filters;
};
std::atomic<unsigned> livePublicRecordings{0};
struct PublicRecording {
 std::shared_ptr<const PublicIni> program;
 uint64_t version=0;
 std::vector<std::shared_ptr<const PublicResourceCall>> calls;
 bool overflow=false;
 PublicRecording(){livePublicRecordings.fetch_add(1,std::memory_order_relaxed);}
 ~PublicRecording(){livePublicRecordings.fetch_sub(1,std::memory_order_relaxed);}
 void add(const std::shared_ptr<const PublicResourceCall>& call){
  if(calls.size()>=4096){overflow=true;calls.clear();}
  if(!overflow)calls.push_back(call);
 }
};
struct TextureProgram {
 struct Original : ShaderResourceAssets {
  struct Override {
   uint32_t hash;std::string name;TextureRoute route;ms::vkcap::ResourceSlot primary;
   std::optional<uint32_t> textureHash{};
  };
  std::string mainNs;
  std::vector<migoto::IniFile> files;
  std::vector<std::string> appKeyFiles;
  std::shared_ptr<const PublicIni> publicIni;
  std::set<std::string> publicOverrides;
  std::set<uint32_t> hashes;
  std::set<uint32_t> sampledWidths,sampledHeights,sampledFormats,bufferSizes,bufferBindings;
  bool descriptorMatches()const{return !sampledWidths.empty()||!sampledHeights.empty()||!sampledFormats.empty()||!bufferSizes.empty()||!bufferBindings.empty();}
  std::vector<Override> overrides;
  std::vector<std::pair<std::string,TextureRoute>> shaders;
  std::map<std::string,float> shaderFilters;
  std::set<std::string> filterOnlyShaders;
  std::map<std::string,std::string> images;
  std::map<std::string,std::string> copies;
  std::map<uint32_t,unsigned> staticTextures;
  std::map<std::string,customShader::ShaderPtr> customShaders;
  bool usesLibraries=false;
  bool shaderRegex=false;
  bool iniParamTexture=false;
  bool presentPre=false;
 };
 uint64_t resourceVersion=0;
 std::string ini;
 std::vector<TextureRoute> rules;
 std::map<std::string,std::vector<int>> vars;
 std::map<std::string,int> defaults;
 std::map<std::string,std::vector<std::array<unsigned,3>>> images;
 std::map<std::string,std::string> linearAlternative;
 std::string persistFile,bundleSession;
 bool loading=false;
 std::optional<Original> original;
};
constexpr std::array<const char*,3> gimiTextures{"Diffuse","LightMap","NormalMap"};
std::string gimiTextureSlot(size_t role){return "ps-t"+std::to_string(512+role);}
bool gimiTextureSlot(const std::string& slot){return slot=="ps-t512"||slot=="ps-t513"||slot=="ps-t514";}
void addGimiTextureApi(std::vector<migoto::IniFile>& files){
 const auto referencesApi=std::any_of(files.begin(),files.end(),[](const auto& f){
  return migoto::lower(f.text).find("commandlist\\gimi\\settexture")!=std::string::npos;
 });
 if(!referencesApi)return;
 migoto::IniSet entries;
 for(const auto& file:files){entries.add(file);}
 std::string api="namespace = GIMI\n";
 for(const auto* name:gimiTextures){
  if(!entries.find(std::string("Resource\\GIMI\\")+name)){api+="[Resource"+std::string(name)+"]\n";}
 }
 for(const auto* list:{"SetTexture","SetTextures"}){
  if(entries.find(std::string("CommandList\\GIMI\\")+list))continue;
  api+="[CommandList"+std::string(list)+"]\n";
  for(size_t i=0;i<gimiTextures.size();i++){
   auto resource="Resource"+std::string(gimiTextures[i]);
   api+=gimiTextureSlot(i)+" = ref unless_null "+resource+"\n"+resource+" = null\n";
  }
 }
 files.push_back({"GIBox-GIMI.ini",std::move(api)});
}
void addBuiltInShaders(std::vector<migoto::IniFile>& files){
 const bool needed=std::any_of(files.begin(),files.end(),[](const auto& file){
  return migoto::lower(file.text).find("builtincustomshader")!=std::string::npos;
 });
 if(!needed)return;
 migoto::IniSet entries;
 for(const auto& file:files){entries.add(file);}
 std::string builtins;
 for(const auto* spelling:{"Enable","Disable"}){
  const auto name=std::string("BuiltInCustomShader")+spelling+"ScissorClipping";
  if(entries.find(name))continue;
  builtins+="["+name+"]\nscissor_enable = "+(std::strcmp(spelling,"Enable")==0?"true":"false")+
    "\nrasterizer_state_merge = true\ndraw = from_caller\nhandling = skip\n";
 }
 if(!builtins.empty()){files.push_back({"",std::move(builtins)});}
}
using UploadPixels=std::vector<std::pair<std::shared_ptr<ms::Texture>,bool>>;
constexpr uint64_t maxResidentSkinTextures=192ull<<20,skinTextureBatch=16ull<<20,gpuBudget=256ull<<20;
struct TextureUpload {
 struct Timing {uint64_t firstMatch=0;bool firstBound=false;};
 using AllocationKey=std::tuple<unsigned,unsigned,unsigned,VkFormat>;
 using Allocations=std::map<AllocationKey,uint64_t>;
 VkPhysicalDeviceMemoryProperties memory{};std::set<uint32_t> families;
 std::set<VkFormat> compressedFormats;
 Allocations allocations;
 VkFormat rejectedFormat=VK_FORMAT_UNDEFINED;
 unsigned maxTextureSide=4096;
 bool attempted=false,queued=false;uint32_t usedFamily=0;
 std::vector<TextureGpu> images{TextureGpu{},TextureGpu{}};
 std::vector<ImageKey> imageKeys;
 std::vector<SkinImage> assets;
 std::map<ImageKey,ResidentImage> resident;
 std::map<VkImageView,ResidentImage*> residentViews;
 std::map<ImageKey,Timing> textureTiming;
 VkCommandPool pool{};VkBuffer staging{};VkDeviceMemory stagingMemory{};VkFence fence{};
 std::shared_ptr<const void> initializingResource{};
 uint64_t imageBytes=0;
 uint64_t version=0,clock=0,readVersion=0,nextAttempt=0,meshDemand=0;
 UploadPixels decoded;
 std::set<unsigned> requested,warm,protectedWarm,unavailable,overBudget;
 std::set<unsigned> presentWarm;
 std::vector<unsigned> readingIds;
 std::future<UploadPixels> reading;
};
struct SkinBuffer {
 VkBuffer buffer{};
 VkDeviceMemory memory{};
 VkDeviceSize size=0,allocation=0;
 uint64_t generation=0;
 VkBufferView texelView{};
 const char* texelError=nullptr;
};
struct CompositionUniform {
 static constexpr VkDeviceSize size=8*sizeof(float);
 SkinBuffer gpu;
 void* mapped=nullptr;
 bool composed=false;
 uint64_t used=0,serial=0;
 const CompositionUniform* scene=nullptr; // Both flags belong to the same command recording.
 std::vector<std::shared_ptr<bool>> requiredLayers;
 bool ready()const{
  if(!scene)return composed;
  return scene->composed&&!requiredLayers.empty()&&
         std::all_of(requiredLayers.begin(),requiredLayers.end(),[](const auto& layer){return *layer;});
 }
 void write(float ready)const{std::memcpy(mapped,&ready,sizeof ready);}
};
struct CompositionToken {
 VkBuffer buffer{};
 uint64_t serial=0;
 explicit operator bool()const{return bool(buffer);}
};
std::atomic<unsigned> pendingCompositionRecordings{0};
uint64_t compositionSerial=0; // guarded by TintState::mutex
struct CompositionRecording {
 std::vector<std::shared_ptr<CompositionUniform>> uniforms;
 bool sealed=false;
 CompositionRecording(){pendingCompositionRecordings.fetch_add(1,std::memory_order_relaxed);}
 ~CompositionRecording(){seal(false);}
 void seal(bool executable){
  if(sealed)return;
  // Queue submission makes the completed host-coherent writes visible. Keep
  // both the contents and the lease until the game resets or frees this recording.
  for(const auto& flag:uniforms){
   if(executable&&flag->ready()){flag->write(1.f);}
  }
  for(const auto& flag:uniforms){flag->scene=nullptr;flag->requiredLayers.clear();}
  sealed=true;
  pendingCompositionRecordings.fetch_sub(1,std::memory_order_relaxed);
 }
 CompositionRecording(const CompositionRecording&)=delete;
 CompositionRecording& operator=(const CompositionRecording&)=delete;
};
// A depth-only view and the depth-stencil attachment can refer to the same plane.
// Framebuffer and descriptor view handles alone cannot establish that relationship.
struct SceneImage {
 VkImage image{};
 uint64_t generation=0;
 uint32_t mip=0,layer=0;
 bool operator==(const SceneImage& rhs)const{
  return std::tie(image,generation,mip,layer)==std::tie(rhs.image,rhs.generation,rhs.mip,rhs.layer);
 }
 bool operator!=(const SceneImage& rhs)const{return !(*this==rhs);}
 explicit operator bool()const{return bool(image);}
};
enum SceneInput { SceneNormals,SceneAlbedo,SceneSpecular,SceneDepth,SceneInputCount };
enum class SceneDraw { Other,DepthCopy,Directional,Local,Sky };
struct SceneShader {
 SceneDraw kind=SceneDraw::Other;
 std::array<std::optional<customShader::Interface::Slot>,SceneInputCount> inputs{};
};
struct SceneDescriptors {
 VkPipelineLayout layout{};
 std::array<VkDescriptorSet,8> sets{};
 std::array<std::vector<uint32_t>,8> offsets{};
};
struct NativeSceneDraw {
 VkPipeline pipeline{};
 std::shared_ptr<const customShader::Graphics> recipe;
 attachments::Recording targets{};
 SceneShader shader{};
 SceneDescriptors descriptors;
 std::array<VkDescriptorImageInfo,SceneInputCount> samples{};
 std::array<SceneImage,SceneInputCount> images{};
 ms::vkcap::RenderDraw draw{};
 std::array<VkBuffer,maxSkinVertexBindings> vertices{};
 std::array<VkDeviceSize,maxSkinVertexBindings> offsets{};
 VkBuffer index{};
 VkDeviceSize indexOffset=0,indexSize=VK_WHOLE_SIZE;
 VkIndexType indexType=VK_INDEX_TYPE_MAX_ENUM;
 BindIndexRange indexRange=nullptr;
 std::optional<VkViewport> viewport;
 std::optional<VkRect2D> scissor;
 std::optional<std::array<uint32_t,2>> stencil;
 std::optional<RecordedFragmentRate> rate;
};
struct DeferredLayer {
 std::array<migoto::Ref,4> material;
 migoto::Ref depth,depthSample;
 std::array<migoto::Ref,2> lighting;
 bool recorded=false;
 bool unconditional=false;
 std::shared_ptr<LayerVote> vote{};
};
// A loader can return a trampoline or the device's extension entry. Keep a
// distinct wrapper for each original so even an untracked command is forwarded.
std::array<std::atomic<PFN_vkCmdSetFragmentShadingRateKHR>,4> fragmentRateEntries{};
std::atomic<bool> fragmentRateTrackingIncomplete{false};
std::atomic<unsigned> deferredDrawScopes{0};
struct DeferredRecording {
 enum class Pass { Geometry,Between,DepthCopy,Lighting };
 Pass pass=Pass::Geometry;
 VkExtent2D size{};
 std::array<SceneImage,3> colors{};
 SceneImage depth{},depthOutput{},copiedDepth{};
 std::array<SceneImage,3> lightInputs{};
 unsigned depthDraws=0,directional=0,local=0;
 bool sky=false;
 SceneDescriptors descriptors;
 std::optional<VkRect2D> scissor;
 std::optional<NativeSceneDraw> depthCopy;
 std::optional<NativeSceneDraw> skyState;
 std::vector<NativeSceneDraw> lights;
 bool replayStateMissing=false;
 std::array<DeferredLayer,2> layers;
 CompositionToken transparency{};
 customShader::ShaderPtr compositor;
 bool diagnostics=true;
 bool compositeRecorded=false;
 DeferredRecording()=default;
 ~DeferredRecording(){setPass(Pass::Between);}
 bool observingDraws()const{return pass==Pass::DepthCopy||pass==Pass::Lighting;}
 void setPass(Pass next){
  const bool previously=observingDraws();
  pass=next;
  if(previously&&!observingDraws()){deferredDrawScopes.fetch_sub(1,std::memory_order_relaxed);}
  else if(!previously&&observingDraws()){
   descriptors={};scissor.reset();
   deferredDrawScopes.fetch_add(1,std::memory_order_relaxed);
  }
 }
 DeferredRecording(const DeferredRecording&)=delete;
 DeferredRecording& operator=(const DeferredRecording&)=delete;
};
struct TemporaryBufferKey {
 uint64_t scope;
 std::string name;
 VkDeviceSize size;
 VkBufferUsageFlags usage;
 uint32_t stride=0;
 bool initialize=false;
 uint32_t misc=0;
 auto key()const{return std::tie(scope,name,size,usage,stride,initialize,misc);}
 bool operator<(const TemporaryBufferKey& other)const{return key()<other.key();}
};
struct TemporaryBuffer {
 SkinBuffer gpu;
 migoto::Ref reference;
 VkBufferUsageFlags usage=0;
 uint64_t lastUse=0,retryAt=0;
 VkDeviceSize required=0;
};
enum SkinStream {Rest=0,Weights,Attributes,Indices,Count,SkinStreamCount};
struct SkinSet {VkDescriptorPool pool{};uint32_t shape=0,bits=0;std::array<VkDescriptorBufferInfo,4> buffers{};};
struct SkinOutput {SkinBuffer buffer;bool queued=false;uint64_t revision=0,used=0;bool nativeOutput=false;bool drawn=false;};
struct SkinGatePage {
 static constexpr size_t entries=2048;
 SkinBuffer gpu,arguments;
 void* mapped=nullptr;
};
struct SharedSkinDraw {ms::Submesh range;ms::When when;SkinTextureSlots images{~0u,~0u,~0u};bool flippedUv=false;
 std::vector<std::string> resourceKeys{};SkinVertices vertices{};};
struct SkinLogicPass {
 const ms::LogicSpec::Pass* pass=nullptr;
 std::map<std::string,std::optional<std::vector<size_t>>> rows{};
 std::optional<uint32_t> alias{};
 std::string gpu{};
 std::map<std::string,std::optional<size_t>,std::less<>> transparencyRows{};
 std::map<std::string,SharedSkinDraw,std::less<>> convertedLayers{};
 struct Slice {ms::Submesh source;size_t row;};
 std::map<std::string,std::optional<size_t>,std::less<>> drawRows{};
 std::map<std::string,std::vector<Slice>,std::less<>> drawSlices{};
 bool resourceRowsOnly=false;
};
bool samePackedRange(const SharedSkinDraw& a,const SharedSkinDraw& b){
 return a.range.start==b.range.start&&a.range.count==b.range.count&&a.images==b.images&&a.flippedUv==b.flippedUv;
}
std::optional<std::pair<std::string_view,ms::Submesh>> packedSlice(std::string_view key){
 constexpr std::string_view prefix="kind=drawindexed;count=";
 if(key.substr(0,prefix.size())!=prefix)return {};
 key.remove_prefix(prefix.size());
 const auto field=[&](uint32_t& out){
  const auto end=key.find(';');if(end==key.npos)return false;
  const auto parsed=std::from_chars(key.data(),key.data()+end,out);
  if(parsed.ec!=std::errc{}||parsed.ptr!=key.data()+end)return false;
  key.remove_prefix(end+1);return true;
 };
 ms::Submesh source{};
 if(!field(source.count)||!source.count||key.substr(0,6)!="start=")return {};
 key.remove_prefix(6);
 if(!field(source.start)||key.substr(0,5)!="base=")return {};
 return std::pair{key,source};
}
void indexPackedRow(SkinLogicPass& route,std::string_view key,size_t row,const std::vector<SharedSkinDraw>& draws){
 auto [at,inserted]=route.drawRows.try_emplace(std::string(key),row);
 if(!inserted){
  if(!at->second||samePackedRange(draws[*at->second],draws[row]))return;
  at->second.reset();
 }
 if(const auto slice=packedSlice(key);slice&&slice->second.count==draws[row].range.count){
  route.drawSlices[std::string(slice->first)].push_back({slice->second,row});
 }
}
std::optional<SharedSkinDraw> findPackedRow(const SkinLogicPass& route,std::string_view key,const std::vector<SharedSkinDraw>& draws){
 if(const auto exact=route.drawRows.find(key);exact!=route.drawRows.end()){
  if(!exact->second)return {};
  const auto& row=draws[*exact->second];
  return SharedSkinDraw{row.range,{},row.images,row.flippedUv};
 }
 const auto slice=packedSlice(key);
 if(!slice)return {};
 const auto found=route.drawSlices.find(slice->first);
 if(found==route.drawSlices.end())return {};
 const auto& range=slice->second;
 std::optional<SharedSkinDraw> selected;
 for(const auto& entry:found->second){
  if(range.start<entry.source.start||uint64_t(range.start)+range.count>uint64_t(entry.source.start)+entry.source.count)continue;
  const auto& row=draws[entry.row];
  SharedSkinDraw candidate{{row.range.start+(range.start-entry.source.start),range.count},{},row.images,row.flippedUv};
  if(selected&&!samePackedRange(*selected,candidate))return {};
  selected=std::move(candidate);
 }
 return selected;
}
bool orderLogicRows(const std::string& signature,const std::vector<SharedSkinDraw>& draws,std::vector<size_t>& rows){
 if(rows.size()<2)return true;
 constexpr char field[]="kind=drawindexed;count=";
 std::vector<uint32_t> counts;
 for(size_t at=signature.find(field);at!=signature.npos;at=signature.find(field,at)){
  const auto begin=at+sizeof(field)-1;
  const auto end=signature.find(';',begin);
  if(end==signature.npos)return false;
  uint32_t count=0;
  if(signature.compare(begin,end-begin,"auto")!=0){
   const auto last=signature.data()+end;
   const auto parsed=std::from_chars(signature.data()+begin,last,count);
   if(parsed.ec!=std::errc{}||parsed.ptr!=last||!count)return false;
  }
  counts.push_back(count);
  at=end+1;
 }
 if(counts.size()!=rows.size())return false;
 if(std::equal(counts.begin(),counts.end(),rows.begin(),[&](uint32_t count,size_t row){
  return !count||count==draws[row].range.count;
 }))return true;
 // The converter stores rows in order of first use across outfits. A later outfit can insert a row earlier
 // in the INI sequence. Restore that sequence when the recorded index counts identify each packed row.
 std::map<uint32_t,size_t> byCount;
 for(auto row:rows){
  if(!byCount.emplace(draws[row].range.count,row).second)return false;
 }
 for(size_t i=0;i<counts.size();i++){
  const auto found=byCount.find(counts[i]);
  if(found==byCount.end())return false;
  rows[i]=found->second;
  byCount.erase(found);
 }
 return true;
}
void indexLogicRows(SkinLogicPass& route,const ms::LogicSpec& logic,const std::vector<SharedSkinDraw>& draws,
                    bool transparency=false,std::optional<size_t> frame={}){
 if(!route.pass)return;
 const ms::Assignment defaults;
 for(size_t i=frame.value_or(0);!route.resourceRowsOnly&&i<(frame?*frame+1:logic.choices.size());i++){
  const auto& choice=logic.choices[i];const auto at=choice.find(route.pass->name);
  if(at==choice.end())continue;
  std::vector<size_t> rows;
  for(size_t j=0;j<draws.size();j++){
   if(draws[j].range.count&&ms::drawn(draws[j].when,frame?defaults:logic.assignments[i])){rows.push_back(j);}
  }
  if(!orderLogicRows(at->second,draws,rows)){
   route.rows[at->second].reset();
   continue;
  }
  auto [entry,inserted]=route.rows.try_emplace(at->second,std::move(rows));
  if(inserted||!entry->second)continue;
  const auto& prior=*entry->second;
  const bool same=prior.size()==rows.size()&&std::equal(prior.begin(),prior.end(),rows.begin(),[&](size_t a,size_t b){
   const auto& x=draws[a];const auto& y=draws[b];
   return x.range.start==y.range.start&&x.range.count==y.range.count&&x.images==y.images;
  });
  if(!same){entry->second.reset();}
 }
 const bool explicitRows=std::any_of(draws.begin(),draws.end(),[](const auto& draw){return !draw.resourceKeys.empty();});
 for(size_t i=0;i<draws.size();i++)for(const auto& key:draws[i].resourceKeys){indexPackedRow(route,key,i,draws);}
 constexpr std::string_view nextDraw="|kind=drawindexed;count=";
 for(const auto& [signature,rows]:route.rows){
  if(!rows||rows->empty())continue;
  if(rows->size()>1){
   // Legacy manifests identify individual ranges by count. An automatic range or
   // repeated count is insufficient evidence for reusing it in a separate draw.
   if(signature.find("kind=drawindexed;count=auto;")!=signature.npos)continue;
   std::set<uint32_t> counts;
   for(auto row:*rows){counts.insert(draws[row].range.count);}
   if(counts.size()!=rows->size())continue;
  }
  const std::string_view text=signature;
  std::vector<std::string_view> keys;
  size_t start=migoto::startsWith(signature,"original|")?9:0;
  if(text.substr(start,5)!="kind="||text.back()!='|')continue;
  for(size_t next=text.find(nextDraw,start);next!=text.npos;next=text.find(nextDraw,start)){
   keys.push_back(text.substr(start,next+1-start));start=next+1;
  }
  keys.push_back(text.substr(start));
  if(keys.size()!=rows->size())continue;
  for(size_t i=0;i<keys.size();++i){
   const auto row=(*rows)[i];
   if(!explicitRows&&(rows->size()==1||logic.ordered)){indexPackedRow(route,keys[i],row,draws);}
   if(!transparency)continue;
   auto [found,inserted]=route.transparencyRows.try_emplace(std::string(keys[i]),row);
   if(!inserted&&found->second){
    const auto& a=draws[*found->second];const auto& b=draws[row];
    if(a.range.count!=b.range.count||a.range.start!=b.range.start||a.images!=b.images||a.flippedUv!=b.flippedUv){
     found->second.reset();
    }
   }
  }
 }
}
bool selectPackedRows(const SkinLogicPass& route,const ms::LogicDriver::LiveDraw& draw,
                      const std::vector<SharedSkinDraw>& rows,std::vector<SharedSkinDraw>& selected){
 if(draw.packedSignatureEnds.size()!=draw.packed)return false;
 size_t begin=draw.original?9:0;
 for(const auto end:draw.packedSignatureEnds){
  if(end<=begin||end>draw.signature.size())return false;
  const auto row=findPackedRow(route,std::string_view(draw.signature).substr(begin,end-begin),rows);
  if(!row)return false;
  selected.push_back(std::move(*row));
  begin=end;
 }
 return begin==draw.signature.size();
}
// Several shader passes may issue the same packed geometry with different render states.
// Match the converted choice with one occurrence per range, then restore the INI draw order.
bool repeatedShaderRows(const SkinLogicPass& route,const ms::LogicDriver::LiveDraw& draw,std::vector<size_t>& rows){
 if(draw.packedSignatureEnds.size()!=draw.packed||draw.packed<2||draw.shaderStacks.size()!=draw.instances.size())return false;
 std::string choice=draw.original?"original|":"";
 size_t begin=choice.size(),packed=0;
 std::map<std::string_view,size_t> ranges;
 std::set<size_t> ordinary;
 for(size_t i=0;i<draw.instances.size();++i){
  if(!draw.instances[i].packedGeometry()||draw.dispatches.count(i))continue;
  if(packed>=draw.packed)return false;
  const auto end=draw.packedSignatureEnds[packed++];
  if(end<=begin||end>draw.signature.size())return false;
  const std::string_view range(draw.signature.data()+begin,end-begin);
  begin=end;
  const auto [entry,first]=ranges.emplace(range,ranges.size());
  if(first){choice.append(range);}
  const auto index=entry->second;
  if(draw.shaderStacks[i].empty()&&!ordinary.insert(index).second)return false;
  rows.push_back(index);
 }
 if(packed!=draw.packed||begin!=draw.signature.size()||ranges.size()==packed)return false;
 const auto found=route.rows.find(choice);
 if(found==route.rows.end()||!found->second||found->second->size()!=ranges.size())return false;
 for(auto& index:rows){index=(*found->second)[index];}
 return true;
}
struct SharedSkin {
 uint64_t resourceVersion=0;
 std::shared_ptr<ms::VulkanSkinPayload> mesh=std::make_shared<ms::VulkanSkinPayload>();
 unsigned originalVertices=0,bones=0;std::vector<unsigned> images;
 std::vector<std::vector<SharedSkinDraw>> iniDraws;ms::Variants variants;ms::When replaceWhen;
 std::vector<SkinVertices> liveVertexBounds;
 std::optional<SkinVertices> allLiveVertices{};
 std::shared_ptr<const ms::LogicSpec> logic;
 std::shared_ptr<const PublicIni> publicIni;
 std::shared_ptr<const std::vector<migoto::IniFile>> effectLibraries;
 std::map<std::string,unsigned> effectImages;
 std::shared_ptr<const ModelShaderStates> modelStates;
 std::shared_ptr<const ShaderResourceAssets> shaderAssets;
 std::map<std::string,unsigned> shaderImages;
 std::vector<unsigned> presentImages;
 std::optional<ms::Assignment> frameState;
 std::set<unsigned> frameEffectImages;
 size_t animationFrame=0;
 bool frameEffectsMissing=false;
 bool presentDrivenGeometry=false;
 customShader::ShaderPtr modelShader(const std::string& name)const{
  if(modelStates){
   auto found=modelStates->find(name);
   if(found!=modelStates->end())return found->second;
  }
  if(publicIni){
   auto found=publicIni->modelStates.find(name);
   if(found!=publicIni->modelStates.end())return found->second;
  }
  return {};
 }
 std::string persistFile,bundleSession;
 std::vector<SkinLogicPass> logicPasses;
 bool requireInputEvidence=false;
 std::optional<std::pair<uint32_t,uint32_t>> pcSkinInputs;
 std::vector<ms::vkcap::ResourceMatch> gpuSkinInputs;
 bool animated=false;
 bool rigid=false;
 bool generic()const{return !iniDraws.empty();}
};
struct SkinLogic {
 std::shared_ptr<const ms::LogicSpec> owner;
 ms::LogicDriver driver;
 std::string persistFile,persistNamespace;
 std::shared_ptr<const ms::vkcap::SkinChoiceSnapshot> choices;
 bool initialized=false;
 ms::Assignment pushed;
 std::map<std::string,uint64_t> appliedEdits;
 bool editsChanged=false;
 std::map<std::pair<uint64_t,size_t>,ms::LogicDriver::RelatedDraw> skinPasses;
 std::set<std::string> unsupportedCommands;
 SkinLogic(std::shared_ptr<const ms::LogicSpec> spec,const std::string& file,
           const std::shared_ptr<const std::vector<migoto::IniFile>>& effects={},
           ms::LogicDriver::Source source=ms::LogicDriver::Source::VulkanModel,
           std::shared_ptr<migoto::Engine> publicScope={},const std::string& session={},
           std::shared_ptr<migoto::Engine> engine={},bool engineReady=false):
  SkinLogic(spec,file,effects,source,T().logicState(file,session.empty()?spec->mainNs:""),
            std::move(publicScope),session,std::move(engine),engineReady){}
 SkinLogic(std::shared_ptr<const ms::LogicSpec> spec,const std::string& file,
           const std::shared_ptr<const std::vector<migoto::IniFile>>& effects,ms::LogicDriver::Source source,
           const std::shared_ptr<const ms::vkcap::LogicPersist>& saved,std::shared_ptr<migoto::Engine> publicScope,
           const std::string& session,std::shared_ptr<migoto::Engine> engine,bool engineReady):
  owner(std::move(spec)),driver(*owner,saved?saved->values:std::map<std::string,float>{},
   source,publicScope||!effects?std::vector<migoto::IniFile>{}:*effects,publicScope,std::move(engine),engineReady),
  persistFile(file),persistNamespace(session.empty()?owner->mainNs:""),
  appliedEdits(saved?saved->appEdits:std::map<std::string,uint64_t>{}){}
 void save(){
  if(persistFile.empty()||(!driver.persistChanged()&&!editsChanged))return;
  auto values=driver.persistent();
  if(!values.empty()){T().rememberLogic(persistFile,{persistNamespace,std::move(values),appliedEdits},true);}
  editsChanged=false;
 }
 void release(){
  if(driver.uniqueCore()){driver.releasePublicReferences();}
 }
};
struct SharedGpuSkin {
 std::array<SkinBuffer,SkinStreamCount> input{};VkDescriptorSet count{};bool ready=false;
 uint64_t resourceVersion=0;
 std::map<SkinAttributeLayout,SkinBuffer> attributeBuffers;
 std::shared_ptr<const ms::vkcap::SkinChoiceSnapshot> choices;ms::Assignment assignment;
 std::optional<ms::Assignment> vertexAssignment;
 std::shared_ptr<const ms::vkcap::SkinChoiceSnapshot> vertexChoices;
 std::vector<SkinVertices> selectedVertices;
};
using SkinInputPair=std::pair<ms::vkcap::SkinInputIdentity,ms::vkcap::SkinInputIdentity>;
constexpr uint32_t skinStorage=0x40000000,skinUniform=0x40000001;
constexpr size_t maxSkinOutputs=40,maxSkinSets=128;
constexpr size_t maxSkinCountVariants=32;
struct SkinAllocations {
 std::array<SkinBuffer,SkinStreamCount> input{};bool ready=false;
 std::map<VkBuffer,SkinOutput> output;
 std::vector<SkinBuffer> retired;
 std::vector<VkDescriptorSet> retiredSets,retiredUniforms;
 std::map<std::pair<VkBuffer,VkBuffer>,VkDescriptorSet> remaps;
 std::vector<SharedGpuSkin> profiles;
 std::map<std::pair<VkBuffer,uint64_t>,SkinOutput> sharedOutput;
 std::map<std::tuple<VkBuffer,VkBuffer,uint64_t,VkDeviceSize,VkDeviceSize,uint64_t,uint32_t,uint32_t>,VkDescriptorSet> sharedRemaps;
 struct CountBinding {SkinBuffer buffer;VkDescriptorSet set;uint64_t used;};
 std::map<uint32_t,CountBinding> vertexCounts;
 bool countPressure=false;
 VkDescriptorPool pool{};VkDescriptorSetLayout storage{},uniform{};VkDescriptorSet count{};size_t allocated=0;
};
struct SkinDevice : SkinAllocations {
 VkDeviceSize storageAlignment=0;
 std::set<VkShaderModule> kernels;
 std::map<VkShaderModule,uint32_t> vertexCodes;
 std::map<VkShaderModule,std::array<uint8_t,32>> vertexSemantics;
 std::map<VkPipeline,unsigned> graphics;
 std::map<VkPipeline,SkinDrawLayout> drawLayouts;
 std::map<VkPipeline,std::string> rejectedLayouts;
 std::map<VkPipeline,ms::vkcap::Profiles> layoutSamples;
 std::set<VkPipelineLayout> layouts;
 std::map<VkPipeline,VkPipelineLayout> compute;
 std::map<VkPipeline,VkPipelineLayout> descriptorCompute;
 std::map<VkDescriptorSet,SkinSet> sets;
 std::map<VkBuffer,SkinSource> seenOutputs;
 std::map<VkBuffer,SkinSource> recordedOrigins;
 std::map<SkinOutputKey,SkinSubmission> submittedOutputs;
 uint64_t poseRevision=0;
 std::map<std::pair<VkBuffer,VkBuffer>,ms::vkcap::Profiles> sourceProfiles;
 std::map<std::pair<VkBuffer,VkBuffer>,std::pair<ms::vkcap::SkinInputIdentity,ms::vkcap::SkinInputIdentity>> sourceVersions;
 struct SkinRuleCache {SkinInputPair inputs;uint64_t catalog;std::shared_ptr<const ms::vkcap::Profiles> active;};
 std::map<std::pair<VkBuffer,VkBuffer>,SkinRuleCache> sourceMisses,earlySources;
};
struct StagedCatalog;
struct ShaderPipelines {
 static constexpr size_t maxVariants=128,maxRecipes=2048,maxCapturedBytes=48u<<20;
 using Key=std::tuple<VkPipeline,std::vector<uint64_t>,std::optional<customShader::RenderTargetLayout>>;
 struct Cached {
  std::shared_ptr<customShader::Graphics> source;
  customShader::Variant variant;
  uint64_t used=0;
  bool done=false;
  using Values=std::array<std::tuple<VkImageView,VkSampler,VkBuffer,VkDeviceSize,VkImageLayout,VkBufferView>,customShader::maxExtraDescriptors>;
  std::map<Values,TintSet::Cache> descriptors{};
 };
 struct Request {
  Key key;
  std::vector<customShader::ShaderPtr> shaders;
  std::shared_ptr<const customShader::RenderTarget> target;
  customShader::StagePtr compute{};
 };
 struct Result {Key key;customShader::Variant variant;};
 std::shared_ptr<std::atomic<size_t>> capturedBytes=std::make_shared<std::atomic<size_t>>(0);
 std::map<VkShaderModule,customShader::StagePtr> modules;
 std::map<VkDescriptorSetLayout,std::shared_ptr<customShader::SetLayout>> setLayouts;
 std::map<VkPipelineLayout,std::shared_ptr<const customShader::PipelineLayout>> layouts;
 std::map<std::pair<VkFilter,VkSamplerAddressMode>,VkSampler> samplers;
 struct Params {IniGeometryAsset data;uint64_t used;};
 std::map<ms::Bytes,Params> parameters;
 struct ParamImage {
  TextureGpu gpu;
  SkinBuffer staging;
  std::shared_ptr<const void> lease;
  uint64_t usedFrame=0,retryAt=0;
 };
 std::map<unsigned,ParamImage> parameterImages;
 std::set<unsigned> parameterImageRequests;
 std::map<ms::Bytes,ParamImage> parameterSnapshots;
 std::set<const ms::Bytes*> parameterSnapshotRequests;
 bool parameterImagesUnsupported=false;
 std::map<VkRenderPass,std::vector<customShader::Attachments>> attachments;
 std::map<VkPipeline,std::shared_ptr<customShader::Graphics>> originals;
 struct EvidenceStage {customShader::StagePtr module;std::string entry;};
 std::map<VkPipeline,std::array<EvidenceStage,3>> evidenceStages;
 std::map<VkPipeline,SceneShader> sceneShaders;
 std::unordered_set<VkPipeline> dynamicFragmentRate;
 std::set<std::tuple<VkPipeline,unsigned,unsigned>> reportedDraws;
 std::set<std::tuple<VkPipeline,unsigned,std::string>> regexReports;
 std::set<std::tuple<VkPipeline,unsigned,uint32_t,unsigned>> regexDrawReports;
 std::map<Key,Cached> cached;
 std::deque<Request> pending;
 std::future<Result> running;
 VkPhysicalDevice physical{};
 std::array<uint32_t,3> computeGroupLimit{};
 VkDeviceSize storageLimit=0;
 VkPhysicalDeviceFeatures enabledFeatures{};
 std::set<uint32_t> computeFamilies;
 bool independentBlend=false;
 bool indirectFirstInstance=false;
 bool alternateFragmentRate=false;
 const char* descriptorGuard=nullptr;
};
customShader::BuildApi shaderBuildApi(){
 return {tintCreateShaderModule.load(),tintDestroyShaderModule.load(),tintCreateGraphicsPipelines.load(),
         tintDestroyPipeline.load(),upGetPhysicalDeviceFormatProperties.load(),tintCreateDescriptorSetLayout.load(),
         tintDestroyDescriptorSetLayout.load(),tintCreatePipelineLayout.load(),tintDestroyPipelineLayout.load(),
         upGetPhysicalDeviceProperties.load(),nullptr,upCreateComputePipelines.load()};
}
// Pipeline creation on the worker can consume these game handles until the corresponding destroy hook.
std::shared_mutex shaderObjects;
struct TintDevice {
 struct Layout {uint32_t shape=0;std::array<uint32_t,8> sets{};};
 std::map<VkDescriptorSetLayout,uint32_t> layouts;
 std::map<uint32_t,std::shared_ptr<const MixedLayout>> mixedLayouts;
 std::map<VkPipelineLayout,Layout> pipelineLayouts;
 std::map<VkShaderModule,ms::vkcap::MaterialTextureSlots> materialShaders;
 std::map<VkPipeline,VkPipelineLayout> pipelines;
 std::map<VkPipeline,std::map<unsigned,VertexFormat>> vertexFormats;
 std::map<VkPipeline,ms::vkcap::MaterialTextureSlots> textureSlots;
 std::vector<ms::vkcap::ResourceMatch> drawResources;
 std::vector<std::pair<ms::vkcap::ResourceSlot,ms::vkcap::SampledShape>> drawShapes;
 std::vector<std::pair<ms::vkcap::ResourceSlot,migoto::BufferDescription>> drawBufferShapes;
 std::shared_ptr<const ms::vkcap::Profiles> shapeSelection;
 bool shapeMatchingActive=false,bufferMatchingActive=false;
 std::vector<unsigned> textureCandidates;
 bool singleSkinQueue=false;
 bool trackedSkinHostAccess=false;
 std::vector<std::shared_ptr<SkinGatePage>> skinGatePages;
 SkinUses submittedSkinUses;
 CommandPins cachedPins;
 uint64_t cachedPinsRevision=0;
 mutable uint64_t measuredGeometryRevision=0,geometryBytes=0;
 std::map<IniGeometryAsset,SkinBuffer> iniBuffers;
 using TextLayoutKey=std::tuple<IniGeometryAsset,IniGeometryAsset,std::shared_ptr<const ms::Texture>,
                                ms::gimiText::Viewport,ms::gimiText::Mode,unsigned>;
 struct TextLayout {
  TextLayoutKey key;
  IniGeometryAsset geometry;
  uint64_t used;
  std::vector<ms::gimiText::Button> buttons{};
  unsigned pages=1;
 };
 std::vector<TextLayout> textLayouts;
 struct TextPager {
  migoto::Ref text;
  IniGeometryAsset content,params;
  uint64_t activation,seen;
  unsigned page=0,pages=1;
  bool closed=false;
 };
 std::map<uint64_t,TextPager> textPagers;
 bool publicTextActive=false;
 uint64_t nextTextPager=0;
 std::vector<std::shared_ptr<CompositionUniform>> compositionUniforms;
 bool compositionRequested=false;
 std::set<IniGeometryAsset> pendingTexelViews;
 std::map<TemporaryBufferKey,TemporaryBuffer> temporaryBuffers;
 std::set<TemporaryBufferKey> temporaryBufferRequests;
 std::unordered_map<VkBuffer,TemporaryBuffer*> temporaryBuffersByHandle;
 std::vector<IniGeometryAsset> warmIniBuffers,stagedIniBuffers;
 ShaderPipelines shaders;
 attachments::Catalog targets;
 std::map<VkSwapchainKHR,std::map<uint32_t,PresentImage>> presentImages;
 std::vector<VkSemaphore> retiredPresentSignals;
 std::set<std::string> presentWarnings;
 std::array<unsigned,size_t(PresentResult::Count)> presentResults{};
 uint32_t presentMenus=0,presentPartial=0,presentZeroWaits=0,presentMultiWaits=0;
 VkStructureType presentRejectedExtension=VK_STRUCTURE_TYPE_MAX_ENUM;
 std::chrono::steady_clock::time_point nextPresentReport{};
 uint64_t uiInputSeen=0;
 bool transformFeedback=false;
 bool conditionalExtension=false;
 bool trackedBufferWriters=false;
 std::map<ResumeKey,std::shared_ptr<ResumedPass>> resumedPasses;
 std::map<ResumeKey,ResumeRequest> resumeRequests;
 std::map<OutputFramebufferKey,std::shared_ptr<ResumedPass>> outputFramebuffers;
 std::map<OutputFramebufferKey,OutputFramebufferRequest> outputFramebufferRequests;
 std::map<TemporaryImageKey,TemporaryImage> temporaryImages;
 std::unordered_map<VkImageView,std::weak_ptr<const void>> temporaryImageLeases;
 std::set<TemporaryImageKey> temporaryRequests;
 std::map<TemporaryImageGroupKey,TemporaryImageGroup> temporaryGroups;
 std::map<attachments::ImageSpec,VkDeviceSize> temporaryRequirements;
 std::set<VkFormat> filterableTemporaryAttachments;
 std::map<VkImageView,VkImageView> temporaryDepthViews;
 uint64_t temporaryImageBytes=0;
 std::map<VkDescriptorSet,TintSet> sets;
 std::map<VkImageView,TintImg> images;
 std::map<VkImageView,VkFormat> sampledFormats;
 std::map<VkImageView,ms::vkcap::SampledShape> sampledShapes;
 std::vector<std::pair<VkImage,VkImageView>> ownedViews;
 std::map<uint32_t,VkDescriptorSetLayout> ownedLayouts;
 std::map<VkSampler,VkSamplerCreateInfo> samplers;
 std::map<VkSampler,VkSampler> clamped;
 std::vector<VkSampler> ownedSamplers;
 VkDescriptorPool pool{};size_t allocated=0;uint64_t generation=0;
 struct Clone {
  std::array<VkImageView,customShader::maxExtraDescriptors> views{};
  uint64_t serial,used;
  std::array<VkSampler,customShader::maxExtraDescriptors> samplers{};
  bool valid=true;
  std::array<VkBuffer,customShader::maxExtraDescriptors> buffers{};
 };
 std::map<VkDescriptorSet,Clone> clones;
 uint64_t cloneSerial=0;
 TextureUpload upload;std::map<VkCommandPool,uint32_t> families;
 std::set<VkCommandPool> unprotectedPools;
 SkinDevice skin;
 uint64_t catalogVersion=0,skinVersion=0;
 std::map<const ms::LogicSpec*,SkinLogic> logic;
 std::map<std::string,std::weak_ptr<migoto::Engine>> bundleLogic;
 std::shared_ptr<const StagedCatalog> preparingCatalog;
 std::map<uint64_t,SharedGpuSkin> preparedSkins;
 std::set<unsigned> preparedImages;
 std::shared_ptr<const ms::vkcap::Profiles> warmedSkins,warmedTextures;
 std::shared_ptr<const ms::vkcap::SkinChoiceSnapshot> warmedChoices;
 ms::vkcap::Profiles skinPreload;
 ms::vkcap::Profiles oversizedSkins,oversizedTextures;
 uint64_t textureLimit=0;
 int warmedFit=-1;
 bool warmDirty=true;
 struct TextureLogic {
  std::shared_ptr<migoto::Engine> instance;
  migoto::Engine& engine(){return *instance;}
  void release(){if(instance&&instance.use_count()==1)instance->releasePublicReferences();}
  std::shared_ptr<const ms::vkcap::SkinChoiceSnapshot> choices;
  std::map<std::string,int> pushed;
  bool initialized=false;
  uint64_t lastSeen=0;
  unsigned slide=0;
  std::set<std::string> reported;
 };
 std::map<std::pair<uint64_t,bool>,TextureLogic> textureLogic;
 std::shared_ptr<const PublicIni> publicIni;
 std::shared_ptr<migoto::Engine> publicLogic;
 size_t publicDiagnostics=0;
 std::set<std::string> observationWarnings,observationHits;
 std::map<std::string,float> observedPersist;
 std::map<std::string,std::string> observationSources;
 std::set<std::pair<unsigned,unsigned>> deferredRoutes;
 uint64_t nextDeferredProbe=0;
 std::map<std::shared_ptr<const ms::AnimationSpec>,ms::FrameLoop> animationClocks;
 uint64_t renderFrame=0;
 double nextLogicStatus=0;
 std::chrono::steady_clock::time_point logicEpoch=std::chrono::steady_clock::now();
};
struct TintState {
 std::mutex mutex;std::map<VkDevice,TintDevice> devices;
 std::map<VkCommandBuffer,std::pair<VkDevice,TintCmd>> commands;
 std::map<VkQueue,std::pair<VkDevice,uint32_t>> queues;
};
TintState& tintState(){static TintState state;return state;}
std::array<std::shared_ptr<ms::Texture>,2> paimonPixels; // immutable after startup
ms::VulkanSkinPayload paimonSkin; // immutable after startup
std::vector<SharedSkin> sharedSkins;
struct SkinAnimation {
 std::shared_ptr<const ms::AnimationSpec> spec;
 std::vector<std::vector<unsigned>> profiles;
};
std::vector<SkinAnimation> skinAnimations;
uint64_t skinKey(unsigned profile){return T().hotReload?sharedSkins.at(profile).resourceVersion:profile;}
std::atomic<uint64_t> nextResourceVersion{1};
std::atomic<uint64_t> nextShaderVersion{1};
std::map<std::pair<uint32_t,uint32_t>,ms::vkcap::Profiles> pcSkinProfiles;
ms::vkcap::Profiles explicitSkinProfiles;
std::vector<SkinImage> sharedImages;
std::vector<TextureProgram> texturePrograms;
std::shared_ptr<const PublicIni> publicObservers;
uint64_t textureKey(unsigned profile){return T().hotReload?texturePrograms.at(profile).resourceVersion:profile;}
using ms::vkcap::Profiles;
using ms::vkcap::RenderPerf;
std::map<uint32_t,Profiles> textureIBPrograms;
std::unordered_map<uint32_t,Profiles> textureHashPrograms;
std::unordered_map<uint32_t,Profiles> textureWidthPrograms,textureHeightPrograms,textureFormatPrograms,textureBufferPrograms,textureBufferBindPrograms;
std::unordered_map<uint32_t,std::vector<std::pair<unsigned,unsigned>>> computeIniPrograms;
Profiles explicitTexturePrograms;
void indexTextureHashes(){
 textureHashPrograms.clear();textureWidthPrograms.clear();textureHeightPrograms.clear();textureFormatPrograms.clear();textureBufferPrograms.clear();textureBufferBindPrograms.clear();computeIniPrograms.clear();explicitTexturePrograms.clear();
 for(unsigned profile=0;profile<texturePrograms.size();profile++){
  const auto& program=texturePrograms[profile];
  auto anchor=[&](const TextureRoute& route){
   const auto match=std::find_if(route.terms.begin(),route.terms.end(),[](const auto& term){
    return !term.slot.element&&(term.slot.kind==ResourceKind::Texture||term.slot.kind==ResourceKind::Shader);
   });
   if(match==route.terms.end()){explicitTexturePrograms.insert(profile);}
   else{textureHashPrograms[match->hash].insert(profile);}
  };
  for(const auto& rule:program.rules){if(!rule.ib){anchor(rule);}}
  if(!program.original)continue;
  const auto& original=*program.original;
  for(auto width:original.sampledWidths){textureWidthPrograms[width].insert(profile);}
  for(auto height:original.sampledHeights){textureHeightPrograms[height].insert(profile);}
  for(auto format:original.sampledFormats){textureFormatPrograms[format].insert(profile);}
  for(auto bits:original.bufferBindings){textureBufferBindPrograms[bits].insert(profile);}
  for(auto bytes:original.bufferSizes){textureBufferPrograms[bytes].insert(profile);}
  for(unsigned i=0;i<original.shaders.size();++i){
   const auto& [name,route]=original.shaders[i];
   if(original.filterOnlyShaders.count(name)||route.ib||route.first>=0||route.firstVertex>=0||route.count>=0||
      route.vertices>=0||route.instances>=0||route.firstInstance>=0||route.baseVertex)continue;
   const auto stage=std::find_if(route.terms.begin(),route.terms.end(),[](const auto& term){
    return term.slot.kind==ResourceKind::Shader&&term.slot.binding==VK_SHADER_STAGE_COMPUTE_BIT;
   });
   if(stage!=route.terms.end()){computeIniPrograms[stage->hash].emplace_back(profile,i);}
  }
  for(auto hash:original.hashes){
   textureHashPrograms[hash].insert(profile);
   textureIBPrograms[hash].insert(profile);
  }
  for(const auto& rule:original.overrides){
   if(rule.textureHash){
    textureHashPrograms[rule.hash].insert(profile);
    textureHashPrograms[*rule.textureHash].insert(profile);
   }else{anchor(rule.route);}
  }
  for(const auto& [name,route]:original.shaders){anchor(route);}
 }
}
Profiles selectedProfiles(const Profiles& candidates,const Profiles& selected){
 Profiles out;
 std::set_intersection(candidates.begin(),candidates.end(),selected.begin(),selected.end(),std::inserter(out,out.end()));
 return out;
}
VkImageView skinImage(TextureUpload& upload,unsigned id);
std::set<unsigned> selectedSkinImages(TintDevice& device,unsigned profile);
std::optional<size_t> desiredSkinFrame(const ms::AnimationSpec& spec,const SharedSkin& skin,ms::LogicDriver& driver){
 if(!skin.frameState){
  const int frame=driver.frame();
  return frame>=0?std::optional<size_t>(size_t(frame)):std::nullopt;
 }
 for(size_t i=0;i<spec.frames.size();++i){
  const auto& state=spec.frames[i].state;
  if(std::all_of(state.begin(),state.end(),[&](const auto& value){return driver.value(value.first)==float(value.second);})){return i;}
 }
 return {};
}
void selectSkinFrames(TintDevice* device,bool advance=false){
 if(skinAnimations.empty()){
  std::atomic_store(&T().skinFrames,std::shared_ptr<const ms::vkcap::SkinFrameSelection>{});
  if(device){device->animationClocks.clear();}
  return;
 }
 const auto active=std::atomic_load(&T().activeSkins);
 auto frames=std::make_shared<ms::vkcap::SkinFrameSelection>();
 frames->version=T().skinVersion;frames->profiles.resize(sharedSkins.size());
 for(unsigned i=0;i<frames->profiles.size();i++){frames->profiles[i]=i;}
 std::set<std::shared_ptr<const ms::AnimationSpec>> running;
 for(const auto& animation:skinAnimations){
  const auto& spec=*animation.spec;
  size_t current=spec.sequenced?spec.sequence.front():spec.index(spec.initial);
  if(device&&active->count(animation.profiles.front().front())){
   running.insert(animation.spec);
   auto& loop=device->animationClocks.try_emplace(animation.spec,spec).first->second;
   if(advance){
    const auto& prepared=device->skin.profiles;
    auto ready=[&](size_t next){
     bool ready=true;
     for(auto id:animation.profiles.at(next)){
      if(id>=prepared.size()||!prepared[id].ready||sharedSkins[id].frameEffectsMissing){ready=false;}
      for(auto image:selectedSkinImages(*device,id)){if(!skinImage(device->upload,image)){ready=false;}}
     }
     return ready;
    };
    const auto& base=sharedSkins[animation.profiles.front().front()];
    if(base.logic){
     const auto running=device->logic.find(base.logic.get());
     if(running!=device->logic.end()){
      const auto next=desiredSkinFrame(spec,base,running->second.driver);
      if(next&&*next!=loop.current&&ready(*next)){loop.showFrom(*next);}
     }
    }else{loop.tick(uint32_t(device->renderFrame),ready);}
   }
   current=loop.current;
  }
  const auto& selected=animation.profiles.at(current);
  for(const auto& parts:animation.profiles){
   for(size_t i=0;i<parts.size();i++){frames->profiles[parts[i]]=selected[i];}
  }
 }
 if(device)for(auto it=device->animationClocks.begin();it!=device->animationClocks.end();){
  if(!running.count(it->first)){it=device->animationClocks.erase(it);}else{++it;}
 }
 const auto previous=std::atomic_load(&T().skinFrames);
 if(!previous||previous->version!=frames->version||previous->profiles!=frames->profiles){
  std::atomic_store(&T().skinFrames,std::shared_ptr<const ms::vkcap::SkinFrameSelection>(std::move(frames)));
 }
}
struct Catalog : ms::vkcap::Registration {
 std::vector<SharedSkin> skins;
 std::vector<SkinAnimation> animations;
 std::vector<SkinImage> images;
 std::vector<TextureProgram> textures;
 std::map<uint32_t,Profiles> textureIB;
 std::vector<uint32_t> probes;
 std::vector<std::string> notes;
};
struct StagedCatalog : Catalog {
 std::shared_ptr<const PublicIni> observers;
 std::vector<std::string> selected,compatibility;
 Profiles replaceSkins,replaceTextures;
 std::atomic<bool> gpuPrepared{false};
};
std::mutex catalogBuildMutex;
std::vector<uint32_t> configuredProbes;
std::vector<std::string> catalogSignature;
std::shared_ptr<StagedCatalog> stagedCatalog;
struct CachedPackage {std::vector<std::string> signature;Catalog content;};
std::map<std::string,CachedPackage> parsedPackages;
uint64_t skinBytes(const TintDevice& device);
void queueIniBuffers(const ShaderResourceAssets& assets,TintDevice& device,std::vector<IniGeometryAsset>& pending);
void retirePresentCommands(VkDevice device,TintDevice& dev);
void queueIniBuffers(const TextureProgram& program,TintDevice& device,std::vector<IniGeometryAsset>& pending);
std::set<unsigned> selectedSkinImages(TintDevice& device,unsigned profile);
void requestSkinImages(TintDevice& device,const Profiles& profiles);
void syncTextureLogic(TintDevice& device,TintDevice::TextureLogic& logic,const TextureProgram& program,unsigned profile,bool original);
void savePublicLogic(TintDevice& device);
const ms::GpuTextureVariant* uploadVariant(const SkinImage& image,const std::set<VkFormat>& formats,unsigned maxSide,
                                           const TextureUpload::Allocations& allocations={});
VkFormat uploadFormat(ms::TextureStorage storage,bool linear);
uint64_t allocationEstimate(const TextureUpload::Allocations& allocations,unsigned w,unsigned h,unsigned mips,ms::TextureStorage storage,bool linear){
 const auto key=TextureUpload::AllocationKey{w,h,mips,uploadFormat(storage,linear)};
 const auto found=allocations.find(key);
 if(found!=allocations.end())return found->second;
 return (ms::textureBytes(w,h,mips,storage)+4095)&~4095ull;
}
uint64_t fallbackEstimate(const SkinImage& image,const TextureUpload::Allocations& allocations){
 if(!image.aspect&&image.ref.w&&image.ref.h){
  const auto found=allocations.find({image.ref.w,image.ref.h,image.ref.mips,uploadFormat(ms::TextureStorage::Rgba8,image.ref.linear(image.linear))});
  if(found!=allocations.end())return found->second;
 }
 return (image.ref.len+4095)&~4095ull;
}
uint64_t allocationEstimate(const TextureUpload& u,const SkinImage& image){
 if(const auto* variant=uploadVariant(image,u.compressedFormats,u.maxTextureSide,u.allocations)){
  const bool linear=variant->color==ms::TextureColor::Role?image.linear:variant->color==ms::TextureColor::Linear;
  return allocationEstimate(u.allocations,variant->width,variant->height,variant->mips,variant->format,linear);
 }
 return fallbackEstimate(image,u.allocations);
}
void queueWarmImage(TextureUpload& upload,unsigned id){
 upload.protectedWarm.insert(id);
 if(!upload.images[id].view&&!upload.requested.count(id)&&!upload.unavailable.count(id)&&
    (upload.readVersion!=upload.version||std::find(upload.readingIds.begin(),upload.readingIds.end(),id)==upload.readingIds.end())){
  upload.warm.insert(id);
 }
}
std::set<unsigned> selectedRenderImages(unsigned profile){
 const auto& program=texturePrograms.at(profile);
 const auto mode=program.loading?unsigned(T().renderLoadingFit.load(std::memory_order_relaxed)):0u;
 std::set<unsigned> images;
 for(const auto& resource:program.images){images.insert(resource.second.front()[mode]);}
 return images;
}
uint64_t missingWarmBytes(const TextureUpload& upload,const std::set<unsigned>& images){
 uint64_t bytes=0;
 for(auto id:images){
  if(upload.protectedWarm.count(id))continue;
  const auto& asset=sharedImages.at(id);
  bytes+=allocationEstimate(upload,asset);
 }
 return bytes;
}
void refreshWarmSelection(TintDevice& dev){
 const auto skins=std::atomic_load(&T().activeSkins),textures=std::atomic_load(&T().activeRenderMods);
 const auto choices=std::atomic_load(&T().skinChoices);
 const auto fit=T().renderLoadingFit.load(std::memory_order_relaxed);
 if(!dev.warmDirty&&skins==dev.warmedSkins&&textures==dev.warmedTextures&&choices==dev.warmedChoices&&fit==dev.warmedFit)return;
 dev.warmDirty=false;
 dev.warmedSkins=skins;dev.warmedTextures=textures;dev.warmedChoices=choices;dev.warmedFit=fit;
 dev.upload.warm.clear();dev.upload.protectedWarm.clear();dev.upload.presentWarm.clear();dev.skinPreload.clear();
 dev.warmIniBuffers.clear();
 for(auto id:*textures){if(id<texturePrograms.size()){queueIniBuffers(texturePrograms[id],dev,dev.warmIniBuffers);}}
 auto geometry=skinBytes(dev)+dev.temporaryImageBytes;
 const auto hardLimit=std::min(maxResidentSkinTextures,geometry<gpuBudget?gpuBudget-geometry:0);
 dev.textureLimit=hardLimit;
 std::vector<std::pair<uint64_t,std::set<unsigned>>> workingSets;
 Profiles oversizedSkins,oversizedTextures;
 std::set<unsigned> allowed,blocked;
 auto add=[&](std::set<unsigned> images){
  if(images.empty())return true;
  const auto size=missingWarmBytes(dev.upload,images);
  if(size>hardLimit){blocked.insert(images.begin(),images.end());return false;}
  allowed.insert(images.begin(),images.end());
  workingSets.emplace_back(size,std::move(images));return true;
 };
 struct ModelWork {Profiles profiles;std::set<unsigned> images;};
 std::map<std::string,ModelWork> models;
 std::map<std::string,std::set<unsigned>> present;
 for(unsigned profile:*skins){
  if(profile>=dev.skin.profiles.size()||profile>=sharedSkins.size())continue;
  const auto& skin=sharedSkins[profile];
  if(skin.shaderAssets){queueIniBuffers(*skin.shaderAssets,dev,dev.warmIniBuffers);}
  if(!skin.presentImages.empty()){
   auto& images=present[T().skinMods[profile]];
   images.insert(skin.presentImages.begin(),skin.presentImages.end());
  }
  const auto& mesh=*skin.mesh;
  if(!dev.skin.profiles[profile].ready){
   dev.skinPreload.insert(profile);
   geometry+=mesh.rest.size()+mesh.weights.size()+mesh.attributes.size()+mesh.indices.size()+5*65536;
  }
  if(!skin.rigid){geometry+=mesh.rest.size()+65536;}
  auto images=selectedSkinImages(dev,profile);
  if(skin.animated){
   if(!add(std::move(images))){oversizedSkins.insert(profile);}
  }else{
   auto& model=models[T().skinMods[profile]];
   model.profiles.insert(profile);model.images.insert(images.begin(),images.end());
  }
 }
 for(auto& [name,model]:models){
  if(!add(std::move(model.images))){oversizedSkins.insert(model.profiles.begin(),model.profiles.end());}
 }
 for(unsigned profile:*textures){if(!add(selectedRenderImages(profile))){oversizedTextures.insert(profile);}}
 auto report=[&](const auto& current,const auto& prior,const auto& names){
  std::set<std::string> logged;
  for(auto profile:current)if(!prior.count(profile)&&logged.insert(names[profile]).second){
   T().noteTextureEvent("vulkan-texture-budget",names[profile]+"：完整贴图组超过当前预算，保留原版绘制");
  }
 };
 report(oversizedSkins,dev.oversizedSkins,T().skinMods);
 report(oversizedTextures,dev.oversizedTextures,T().renderMods);
 dev.oversizedSkins.swap(oversizedSkins);dev.oversizedTextures.swap(oversizedTextures);
 dev.upload.overBudget.clear();
 // Fit complete working sets under the shared GPU budget. A large pack must not leave several smaller ones cold.
 std::stable_sort(workingSets.begin(),workingSets.end(),[](const auto& a,const auto& b){return a.first<b.first;});
 auto budget=std::min(maxResidentSkinTextures,geometry<gpuBudget?gpuBudget-geometry:0);
 for(const auto& [name,images]:present){
  const auto bytes=missingWarmBytes(dev.upload,images);
  if(bytes>budget)continue;
  for(auto id:images){queueWarmImage(dev.upload,id);}
  dev.upload.presentWarm.insert(images.begin(),images.end());
  budget-=bytes;
 }
 for(auto id:blocked){
  if(!allowed.count(id)&&!dev.upload.presentWarm.count(id)){
   dev.upload.requested.erase(id);dev.upload.overBudget.insert(id);
  }
 }
 for(const auto& group:workingSets){
  const auto bytes=missingWarmBytes(dev.upload,group.second);
  if(bytes>budget)continue;
  for(auto id:group.second){queueWarmImage(dev.upload,id);}
  budget-=bytes;
 }
}

// The packed shape preserves each binding and its shader stage flags when cloning a combined-sampler layout.
uint32_t tintShape(const VkDescriptorSetLayoutCreateInfo& info){
 const auto n=info.bindingCount;if(info.flags||info.pNext||!info.pBindings||!n||n>tintBindings)return 0;
 uint32_t seen=0,vs=0,fs=0,slots=0;
 for(uint32_t i=0;i<n;i++){const auto& b=info.pBindings[i];
  if(b.binding>=tintBindings||(seen&(1u<<b.binding))||b.descriptorCount!=1||b.pImmutableSamplers||b.descriptorType!=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER||
    !b.stageFlags||(b.stageFlags&~(VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT)))return 0;
  seen|=1u<<b.binding;
  slots=std::max(slots,b.binding+1);
  if(b.stageFlags&VK_SHADER_STAGE_VERTEX_BIT)vs|=1u<<b.binding;
  if(b.stageFlags&VK_SHADER_STAGE_FRAGMENT_BIT)fs|=1u<<b.binding;
 }
 const auto legacy=n>=4?1u<<(n-1):0u;
 return slots==n&&vs==legacy&&fs==(seen^legacy)?n:slots|(vs<<4)|(fs<<16);
}
uint32_t tintSlotCount(uint32_t shape){return shape&15u;}
uint32_t tintSlotMask(uint32_t shape){return shape<16?(1u<<shape)-1:((shape>>4)|(shape>>16))&0xfffu;}
uint32_t writtenMask(const TintSet& set){return set.mixed?set.mixed->writtenMask:tintSlotMask(set.shape);}
uint32_t imageMask(const TintSet& set){return set.mixed?set.mixed->imageMask:tintSlotMask(set.shape);}
uint32_t mixedShape(TintDevice& device,const VkDescriptorSetLayoutCreateInfo& info){
 if(info.flags||info.pNext||!info.pBindings||!info.bindingCount||info.bindingCount>tintBindings)return 0;
 MixedLayout layout{};
 for(uint32_t i=0;i<info.bindingCount;i++){
  const auto& b=info.pBindings[i];
  if(b.binding>=tintBindings||b.descriptorCount!=1||b.pImmutableSamplers||!b.stageFlags||
     (b.stageFlags&~(VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT))||(layout.writtenMask&(1u<<b.binding)))return 0;
  switch(b.descriptorType){
   case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:layout.imageMask|=1u<<b.binding;break;
   case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:break;
   default:return 0;
  }
  layout.writtenMask|=1u<<b.binding;layout.bindings[b.binding]={b.descriptorType,b.stageFlags};
 }
 for(const auto& entry:device.mixedLayouts){if(entry.second->bindings==layout.bindings){return entry.first;}}
 if(device.mixedLayouts.size()>=256)return 0;
 const uint32_t shape=0x20000000u+16*uint32_t(device.mixedLayouts.size())+uint32_t(tintBindings);
 device.mixedLayouts.emplace(shape,std::make_shared<const MixedLayout>(std::move(layout)));return shape;
}
VkShaderStageFlags tintSlotStages(uint32_t shape,unsigned slot){
 if(shape<16)return shape>=4&&slot+1==shape?VK_SHADER_STAGE_VERTEX_BIT:VK_SHADER_STAGE_FRAGMENT_BIT;
 return (((shape>>4)&(1u<<slot))?unsigned(VK_SHADER_STAGE_VERTEX_BIT):0u)|(((shape>>16)&(1u<<slot))?unsigned(VK_SHADER_STAGE_FRAGMENT_BIT):0u);
}
uint32_t skinShape(const VkDescriptorSetLayoutCreateInfo& p){
 if(p.pNext||p.flags||!p.pBindings||(p.bindingCount!=1&&p.bindingCount!=4))return 0;
 const bool storage=p.bindingCount==4;uint32_t bits=0;
 for(uint32_t i=0;i<p.bindingCount;i++){const auto& b=p.pBindings[i];if(b.binding>=p.bindingCount||(bits&(1u<<b.binding))||b.descriptorCount!=1||b.pImmutableSamplers||b.stageFlags!=VK_SHADER_STAGE_COMPUTE_BIT||b.descriptorType!=(storage?VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER))return 0;bits|=1u<<b.binding;}
 return storage?skinStorage:skinUniform;
}
template<class F>void tintObserve(F&& f) noexcept{
 try{
  auto& state=tintState();
  auto& perf=T().perf;
  const auto waiting=perf.sample(RenderPerf::LockWait)?RenderPerf::nanos():0;
  std::unique_lock<std::mutex> lock(state.mutex);
  const auto acquired=waiting?RenderPerf::nanos():0;
  f(state);
  lock.unlock();
  if(waiting){
   perf.duration(RenderPerf::LockWait,acquired-waiting);
   perf.duration(RenderPerf::LockHeld,RenderPerf::nanos()-acquired);
  }
 }catch(...){}
}

void releaseUploadStaging(VkDevice d,TextureUpload& u){
 if(u.fence)upDestroyFence.load()(d,u.fence,nullptr);
 if(u.pool)tintDestroyCommandPool.load()(d,u.pool,nullptr);
 if(u.staging)upDestroyBuffer.load()(d,u.staging,nullptr);
 if(u.stagingMemory)upFreeMemory.load()(d,u.stagingMemory,nullptr);
 u.fence={};u.pool={};u.staging={};u.stagingMemory={};
 u.initializingResource.reset();
}
template<class Record>
bool submitUploadCommands(VkDevice device,VkQueue queue,uint32_t family,TextureUpload& upload,Record record){
 const VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,nullptr,VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,family};
 if(upCreateCommandPool.load()(device,&pc,nullptr,&upload.pool)!=VK_SUCCESS){upload.pool={};return false;}
 const VkCommandBufferAllocateInfo ac{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,upload.pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
 VkCommandBuffer command{};
 if(tintAllocateCommandBuffers.load()(device,&ac,&command)!=VK_SUCCESS)return false;
 const VkCommandBufferBeginInfo bc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,nullptr};
 if(upBeginCommandBuffer.load()(command,&bc)!=VK_SUCCESS)return false;
 record(command);
 if(upEndCommandBuffer.load()(command)!=VK_SUCCESS)return false;
 const VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,nullptr,0};
 if(upCreateFence.load()(device,&fc,nullptr,&upload.fence)!=VK_SUCCESS){upload.fence={};return false;}
 const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO,nullptr,0,nullptr,nullptr,1,&command,0,nullptr};
 return upQueueSubmit.load()(queue,1,&submit,upload.fence)==VK_SUCCESS;
}
void destroyGpuImage(VkDevice d,const TextureGpu& image){
 if(image.view){tintDestroyImageView.load()(d,image.view,nullptr);}
 if(image.image){tintDestroyImage.load()(d,image.image,nullptr);}
 if(image.memory){upFreeMemory.load()(d,image.memory,nullptr);}
}
void releaseUpload(VkDevice d,TextureUpload& u){
 releaseUploadStaging(d,u);
 if(u.imageKeys.empty()&&u.resident.empty()){
  for(const auto& image:u.images){destroyGpuImage(d,image);}
 }else{
  for(const auto& entry:u.resident){destroyGpuImage(d,entry.second.gpu);}
 }
 u.resident.clear();u.residentViews.clear();u.imageKeys.clear();u.images.clear();u.imageBytes=0;u.queued=false;
}
bool uploadMemory(VkDevice d,const TextureUpload& u,const VkMemoryRequirements& req,VkMemoryPropertyFlags flags,VkDeviceMemory& memory){
 for(uint32_t i=0;i<u.memory.memoryTypeCount;i++)if((req.memoryTypeBits&(1u<<i))&&(u.memory.memoryTypes[i].propertyFlags&flags)==flags){
  const VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,nullptr,req.size,i};
  if(upAllocateMemory.load()(d,&a,nullptr,&memory)==VK_SUCCESS)return true;
  memory={};}
 return false;
}
void releaseSkinBuffer(VkDevice d,SkinBuffer& b){if(b.texelView)upDestroyBufferView.load()(d,b.texelView,nullptr);
 if(b.buffer)upDestroyBuffer.load()(d,b.buffer,nullptr);if(b.memory)upFreeMemory.load()(d,b.memory,nullptr);
 if(b.allocation){++geometryRevision;}
 b={};}
bool makeSkinBuffer(VkDevice d,const TextureUpload& u,SkinBuffer& b,VkDeviceSize size,VkBufferUsageFlags flags,
                    const void* data=nullptr,VkDeviceSize available=VK_WHOLE_SIZE,VkDeviceSize* required=nullptr,
                    void** mapped=nullptr){
 const ::VkBufferCreateInfo p{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,nullptr,0,size,flags,VK_SHARING_MODE_EXCLUSIVE,0,nullptr};
 if(upCreateBuffer.load()(d,&p,nullptr,&b.buffer)!=VK_SUCCESS){b.buffer={};return false;}
 VkMemoryRequirements req{};upGetBufferMemoryRequirements.load()(d,b.buffer,&req);
 if(required){*required=req.size;}
 if(req.size>available||
  !uploadMemory(d,u,req,data?VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT:VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,b.memory)||
  upBindBufferMemory.load()(d,b.buffer,b.memory,0)!=VK_SUCCESS){releaseSkinBuffer(d,b);return false;}
 if(data){
  void* dest=nullptr;
  if(upMapMemory.load()(d,b.memory,0,size,0,&dest)!=VK_SUCCESS){releaseSkinBuffer(d,b);return false;}
  std::memcpy(dest,data,size_t(size));
  if(mapped){*mapped=dest;}else{upUnmapMemory.load()(d,b.memory);}
 }
 b.size=size;b.allocation=req.size;b.generation=++geometryRevision;return true;
}
void releaseCompositionUniform(VkDevice device,CompositionUniform& flag){
 if(flag.mapped){upUnmapMemory.load()(device,flag.gpu.memory);flag.mapped=nullptr;}
 releaseSkinBuffer(device,flag.gpu);
}
bool prepareSkinInput(VkDevice d,const TextureUpload& upload,const ms::VulkanSkinPayload& p,std::array<SkinBuffer,SkinStreamCount>& dst,bool rigid=false){
 auto make=[&](SkinStream binding,const ms::Bytes& bytes,VkBufferUsageFlags flags){return !bytes.empty()&&makeSkinBuffer(d,upload,dst[binding],bytes.size(),flags,bytes.data());};
 bool ready=p.vertices&&make(Rest,p.rest,rigid?VK_BUFFER_USAGE_VERTEX_BUFFER_BIT:VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)&&
  make(Attributes,p.attributes,VK_BUFFER_USAGE_VERTEX_BUFFER_BIT)&&make(Indices,p.indices,VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
 if(ready&&!rigid)ready=make(Weights,p.weights,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)&&
  makeSkinBuffer(d,upload,dst[Count],sizeof p.vertices,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,&p.vertices);
 if(!ready)for(auto& b:dst)releaseSkinBuffer(d,b);
 return ready;
}
bool prepareSkinBuffers(VkDevice d,TintDevice& dev){
 auto& skin=dev.skin;if(!T().allSkins)return skin.ready=prepareSkinInput(d,dev.upload,paimonSkin,skin.input);
 skin.profiles.resize(sharedSkins.size());
 for(size_t i=0;i<sharedSkins.size();i++)skin.profiles[i].ready=prepareSkinInput(d,dev.upload,*sharedSkins[i].mesh,skin.profiles[i].input,sharedSkins[i].rigid);
 return std::any_of(skin.profiles.begin(),skin.profiles.end(),[](const auto& p){return p.ready;});
}
ms::Bytes packSkinAttributes(const ms::VulkanSkinPayload& mesh,const SkinAttributeLayout& layout){
 ms::Bytes bytes(size_t(mesh.vertices)*layout.stride);
 for(size_t i=0;i<mesh.vertices;i++)for(unsigned b=0;b<layout.stride;b++)
  if(layout.bytes[b])bytes[i*layout.stride+b]=mesh.attributes[i*20+layout.bytes[b]-1];
 return bytes;
}
VkBuffer skinAttributes(VkDevice device,const TextureUpload& upload,SharedGpuSkin& gpu,const ms::VulkanSkinPayload& mesh,const SkinAttributeLayout& layout){
 if(layout.packed())return gpu.input[Attributes].buffer;
 auto found=gpu.attributeBuffers.find(layout);
 if(found!=gpu.attributeBuffers.end())return found->second.buffer;
 if(gpu.attributeBuffers.size()>=8||mesh.attributes.size()!=size_t(mesh.vertices)*20)return {};
 auto bytes=packSkinAttributes(mesh,layout);
 auto& b=gpu.attributeBuffers[layout];
 makeSkinBuffer(device,upload,b,bytes.size(),VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,bytes.data());
 return b.buffer;
}
void releaseSkin(VkDevice d,SkinAllocations& s){
 if(s.pool)tintDestroyDescriptorPool.load()(d,s.pool,nullptr);
 if(s.storage)tintDestroyDescriptorSetLayout.load()(d,s.storage,nullptr);
 if(s.uniform)tintDestroyDescriptorSetLayout.load()(d,s.uniform,nullptr);
 for(auto& b:s.input)releaseSkinBuffer(d,b);
 for(auto& kv:s.output)releaseSkinBuffer(d,kv.second.buffer);
 for(auto& p:s.profiles){for(auto& b:p.input)releaseSkinBuffer(d,b);for(auto& entry:p.attributeBuffers)releaseSkinBuffer(d,entry.second);}
 for(auto& kv:s.sharedOutput)releaseSkinBuffer(d,kv.second.buffer);
 for(auto& entry:s.vertexCounts)releaseSkinBuffer(d,entry.second.buffer);
 for(auto& b:s.retired)releaseSkinBuffer(d,b);
 s.pool={};s.storage={};s.uniform={};s.ready=false;
}
uint64_t skinBytes(const SkinAllocations& allocated){
 uint64_t bytes=0;
 for(const auto& b:allocated.input){bytes+=b.allocation;}
 for(const auto& output:allocated.output){bytes+=output.second.buffer.allocation;}
 for(const auto& output:allocated.sharedOutput){bytes+=output.second.buffer.allocation;}
 for(const auto& entry:allocated.vertexCounts){bytes+=entry.second.buffer.allocation;}
 for(const auto& b:allocated.retired){bytes+=b.allocation;}
 for(const auto& profile:allocated.profiles){
  for(const auto& b:profile.input){bytes+=b.allocation;}
  for(const auto& b:profile.attributeBuffers){bytes+=b.second.allocation;}
 }
 return bytes;
}
uint64_t skinBytes(const TintDevice& device){
 if(device.measuredGeometryRevision!=geometryRevision){
  auto bytes=skinBytes(device.skin);
  for(const auto& entry:device.preparedSkins)for(const auto& buffer:entry.second.input){bytes+=buffer.allocation;}
  for(const auto& [asset,buffer]:device.iniBuffers){bytes+=buffer.allocation;}
  for(const auto& [key,buffer]:device.temporaryBuffers){bytes+=buffer.gpu.allocation;}
  for(const auto& page:device.skinGatePages){bytes+=page->gpu.allocation+page->arguments.allocation;}
  for(const auto& flag:device.compositionUniforms){bytes+=flag->gpu.allocation;}
  device.geometryBytes=bytes;device.measuredGeometryRevision=geometryRevision;
 }
 return device.geometryBytes;
}
bool geometryRoom(TintDevice& device,uint64_t bytes,bool required=true){
 if(!T().hotReload)return true;
 const auto used=skinBytes(device)+device.temporaryImageBytes+device.upload.imageBytes;
 if(bytes<=gpuBudget&&used<=gpuBudget-bytes){
  if(required){device.upload.meshDemand=0;}
  return true;
 }
 if(required){device.upload.meshDemand=std::max(device.upload.meshDemand,bytes);}
 return false;
}
void queueIniBuffers(const ShaderResourceAssets& assets,TintDevice& device,std::vector<IniGeometryAsset>& pending){
 for(const auto& entry:assets.buffers){
  if(!device.iniBuffers.count(entry.second)){pending.push_back(entry.second);}
 }
}
void queueIniBuffers(const TextureProgram& program,TintDevice& device,std::vector<IniGeometryAsset>& pending){
 if(program.original){queueIniBuffers(*program.original,device,pending);}
}
VkBufferUsageFlags iniBufferUsage(const IniGeometry& asset){
 return VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT|(asset.indexWidth?VK_BUFFER_USAGE_INDEX_BUFFER_BIT:0)|
        (asset.texels?VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT:0);
}
void prepareIniBuffer(VkDevice device,TintDevice& dev,std::vector<IniGeometryAsset>& pending){
 while(!pending.empty()&&dev.iniBuffers.count(pending.back())){pending.pop_back();}
 if(pending.empty())return;
 const auto asset=pending.back();
 if(!geometryRoom(dev,asset->bytes.size()+65536,false))return;
 auto& buffer=dev.iniBuffers[asset];
 if(!makeSkinBuffer(device,dev.upload,buffer,asset->bytes.size(),iniBufferUsage(*asset),asset->bytes.data())){
  dev.iniBuffers.erase(asset);
  T().noteTextureEvent("vulkan-ini-buffer-error","独立几何缓冲区无法分配，保留原版绘制");
 }
 pending.pop_back();
}
void prepareTexelView(VkDevice device,TintDevice& dev){
 if(dev.pendingTexelViews.empty())return;
 const auto request=dev.pendingTexelViews.extract(dev.pendingTexelViews.begin());
 const auto& asset=*request.value();
 auto& buffer=dev.iniBuffers.at(request.value());
 const auto properties=upGetPhysicalDeviceProperties.load();
 const auto format=upGetPhysicalDeviceFormatProperties.load();
 const auto create=upCreateBufferView.load();
 if(!dev.shaders.physical||!properties||!format||!create||!upDestroyBufferView.load()){
  buffer.texelError="设备未提供 Vulkan BufferView";return;
 }
 VkPhysicalDeviceProperties props{};properties(dev.shaders.physical,&props);
 VkFormatProperties fmt{};format(dev.shaders.physical,asset.typedFormat,&fmt);
 if(!(fmt.bufferFeatures&VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT)||!asset.stride||
    buffer.size%asset.stride||buffer.size/asset.stride>props.limits.maxTexelBufferElements){
  buffer.texelError="类型化 Buffer 格式或元素数量超出设备支持范围";return;
 }
 const VkBufferViewCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO,nullptr,0,
                                   buffer.buffer,asset.typedFormat,0,buffer.size};
 VkBufferView view{};
 if(create(device,&info,nullptr,&view)!=VK_SUCCESS||!view){buffer.texelError="Vulkan BufferView 创建失败";return;}
 buffer.texelView=view;
}
bool ensureSkinInputs(VkDevice d,TintDevice& device,unsigned profile,bool required=true){
 if(profile>=device.skin.profiles.size()||profile>=sharedSkins.size())return false;
 auto& gpu=device.skin.profiles[profile];
 if(!gpu.ready&&T().hotReload){
  const auto& skin=sharedSkins[profile];
  const auto bytes=skin.mesh->rest.size()+skin.mesh->weights.size()+skin.mesh->attributes.size()+skin.mesh->indices.size()+65536;
  if(geometryRoom(device,bytes,required)){gpu.ready=prepareSkinInput(d,device.upload,*skin.mesh,gpu.input,skin.rigid);}
 }
 return gpu.ready;
}
VkFormat uploadFormat(ms::TextureStorage storage,bool linear){
 using Format=ms::TextureStorage;
 switch(storage){
  case Format::Rgba8:return linear?VK_FORMAT_R8G8B8A8_UNORM:VK_FORMAT_R8G8B8A8_SRGB;
  case Format::BC1:return linear?VK_FORMAT_BC1_RGBA_UNORM_BLOCK:VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
  case Format::BC2:return linear?VK_FORMAT_BC2_UNORM_BLOCK:VK_FORMAT_BC2_SRGB_BLOCK;
  case Format::BC3:return linear?VK_FORMAT_BC3_UNORM_BLOCK:VK_FORMAT_BC3_SRGB_BLOCK;
  case Format::BC4:return VK_FORMAT_BC4_UNORM_BLOCK;
  case Format::BC5:return VK_FORMAT_BC5_UNORM_BLOCK;
  case Format::BC6U:return VK_FORMAT_BC6H_UFLOAT_BLOCK;
  case Format::BC6S:return VK_FORMAT_BC6H_SFLOAT_BLOCK;
  case Format::BC7:return linear?VK_FORMAT_BC7_UNORM_BLOCK:VK_FORMAT_BC7_SRGB_BLOCK;
  case Format::Astc4x4:return linear?VK_FORMAT_ASTC_4x4_UNORM_BLOCK:VK_FORMAT_ASTC_4x4_SRGB_BLOCK;
  case Format::Astc6x6:return linear?VK_FORMAT_ASTC_6x6_UNORM_BLOCK:VK_FORMAT_ASTC_6x6_SRGB_BLOCK;
 }
 return VK_FORMAT_UNDEFINED;
}
const char* uploadFormatName(VkFormat format){
#define GIBOX_TEXTURE_FORMAT(name) case VK_FORMAT_##name:return #name;
 switch(format){
  GIBOX_TEXTURE_FORMAT(R8G8B8A8_UNORM) GIBOX_TEXTURE_FORMAT(R8G8B8A8_SRGB)
  GIBOX_TEXTURE_FORMAT(BC1_RGBA_UNORM_BLOCK) GIBOX_TEXTURE_FORMAT(BC1_RGBA_SRGB_BLOCK)
  GIBOX_TEXTURE_FORMAT(BC2_UNORM_BLOCK) GIBOX_TEXTURE_FORMAT(BC2_SRGB_BLOCK)
  GIBOX_TEXTURE_FORMAT(BC3_UNORM_BLOCK) GIBOX_TEXTURE_FORMAT(BC3_SRGB_BLOCK)
  GIBOX_TEXTURE_FORMAT(BC4_UNORM_BLOCK) GIBOX_TEXTURE_FORMAT(BC5_UNORM_BLOCK)
  GIBOX_TEXTURE_FORMAT(BC6H_UFLOAT_BLOCK) GIBOX_TEXTURE_FORMAT(BC6H_SFLOAT_BLOCK)
  GIBOX_TEXTURE_FORMAT(BC7_UNORM_BLOCK) GIBOX_TEXTURE_FORMAT(BC7_SRGB_BLOCK)
  GIBOX_TEXTURE_FORMAT(ASTC_4x4_UNORM_BLOCK) GIBOX_TEXTURE_FORMAT(ASTC_4x4_SRGB_BLOCK)
  GIBOX_TEXTURE_FORMAT(ASTC_6x6_UNORM_BLOCK) GIBOX_TEXTURE_FORMAT(ASTC_6x6_SRGB_BLOCK)
  default:return "UNDEFINED";
 }
#undef GIBOX_TEXTURE_FORMAT
}
uint64_t textureNow(){
 return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
std::string textureDetails(const SkinImage& asset,const TextureGpu& gpu){
 const auto path=asset.raw.empty()?"model.bin@"+std::to_string(asset.ref.off):asset.raw;
 return std::filesystem::path(asset.file->dir).filename().string()+"/"+path+
        (asset.label.empty()?"":" ("+asset.label+")")+" generation="+asset.file->generation+
        " format="+uploadFormatName(gpu.format)+" mips="+std::to_string(gpu.mips)+
        " upload_bytes="+std::to_string(gpu.payload)+" allocation_bytes="+std::to_string(gpu.bytes)+
        " submit_us="+std::to_string(gpu.submittedAt);
}
unsigned variantPreference(const ms::GpuTextureVariant& variant){
 if(variant.format==ms::TextureStorage::Rgba8)return 2;
 return variant.format>=ms::TextureStorage::Astc4x4?1:0;
}
bool supportedVariant(const SkinImage& image,const ms::GpuTextureVariant& variant,const std::set<VkFormat>& formats,unsigned maxSide){
 if(variant.width>maxSide||variant.height>maxSide||variant.fit!=(image.aspect?image.fit:-1))return false;
 if(image.raw.empty()&&(variant.width>image.ref.w||variant.height>image.ref.h))return false;
 const bool linear=variant.color==ms::TextureColor::Role?image.linear:variant.color==ms::TextureColor::Linear;
 return variant.format==ms::TextureStorage::Rgba8||formats.count(uploadFormat(variant.format,linear));
}
const ms::GpuTextureVariant* uploadVariant(const SkinImage& image,const std::set<VkFormat>& formats,unsigned maxSide,
                                           const TextureUpload::Allocations& allocations){
 const ms::GpuTextureVariant* preferred=nullptr;
 uint64_t bytes=std::min(maxResidentSkinTextures,fallbackEstimate(image,allocations));
 auto consider=[&](const ms::GpuTextureVariant& variant){
  if(!supportedVariant(image,variant,formats,maxSide))return;
  const bool linear=variant.color==ms::TextureColor::Role?image.linear:variant.color==ms::TextureColor::Linear;
  const auto size=allocationEstimate(allocations,variant.width,variant.height,variant.mips,variant.format,linear);
  if(size>bytes||(size==bytes&&preferred&&variantPreference(variant)>=variantPreference(*preferred)))return;
  preferred=&variant;bytes=size;
 };
 if(image.blocks){consider(*image.blocks);}
 for(const auto& variant:image.ref.gpu){consider(variant);}
 return preferred;
}
struct SampledUpload {
 const ms::Bytes& pixels;
 unsigned w,h,mips;
 VkFormat format;
 VkImageType type=VK_IMAGE_TYPE_2D;
 unsigned texelBytes=4,blockBytes=0;
 uint64_t levelBytes(unsigned width,unsigned height)const{
  return blockBytes?uint64_t((width+3)/4)*((height+3)/4)*blockBytes:uint64_t(width)*height*texelBytes;
 }
};
bool stageSampledImages(VkDevice d,VkQueue queue,uint32_t family,TextureUpload& u,
                        const std::vector<SampledUpload>& lookup,uint64_t budget){
 if(lookup.empty())return false;
 u.images.resize(lookup.size());VkDeviceSize size=0;std::vector<std::vector<VkBufferImageCopy>> regions(lookup.size());
 for(size_t i=0;i<u.images.size();i++){
  const auto& p=lookup[i];auto& x=u.images[i];
  const auto format=p.format;
  x.format=format;x.mips=p.mips;x.payload=p.pixels.size();
  if(p.blockBytes&&!u.compressedFormats.count(format))return false;
  const VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,nullptr,0,p.type,format,{p.w,p.h,1},p.mips,1,
   VK_SAMPLE_COUNT_1_BIT,VK_IMAGE_TILING_OPTIMAL,VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT,VK_SHARING_MODE_EXCLUSIVE,0,nullptr,VK_IMAGE_LAYOUT_UNDEFINED};
  const auto created=upCreateImage.load()(d,&ci,nullptr,&x.image);
  if(created!=VK_SUCCESS){
   x.image={};
   if(created==VK_ERROR_FORMAT_NOT_SUPPORTED&&p.blockBytes){u.rejectedFormat=format;}
   return false;
  }
  VkMemoryRequirements req{};upGetImageMemoryRequirements.load()(d,x.image,&req);
  if(p.type==VK_IMAGE_TYPE_2D){u.allocations[{p.w,p.h,p.mips,format}]=req.size;}
  if(req.size>budget-u.imageBytes)return false;
  u.imageBytes+=req.size;x.bytes=req.size;
  if(!uploadMemory(d,u,req,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,x.memory)||upBindImageMemory.load()(d,x.image,x.memory,0)!=VK_SUCCESS)return false;
  const auto viewType=p.type==VK_IMAGE_TYPE_1D?VK_IMAGE_VIEW_TYPE_1D:VK_IMAGE_VIEW_TYPE_2D;
  const VkImageViewCreateInfo v{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,nullptr,0,x.image,viewType,ci.format,{}, {VK_IMAGE_ASPECT_COLOR_BIT,0,p.mips,0,1}};
  if(tintCreateImageView.load()(d,&v,nullptr,&x.view)!=VK_SUCCESS){x.view={};return false;}
  unsigned w=p.w,h=p.h;
  if(p.blockBytes||p.texelBytes==16){size=(size+15)&~VkDeviceSize(15);}
  for(unsigned level=0;level<p.mips;level++){
   VkBufferImageCopy copy{};copy.bufferOffset=size;copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,level,0,1};copy.imageExtent={w,h,1};
   regions[i].push_back(copy);size+=p.levelBytes(w,h);w=std::max(w/2,1u);h=std::max(h/2,1u);
  }
 }
 const ::VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,nullptr,0,size,VK_BUFFER_USAGE_TRANSFER_SRC_BIT,VK_SHARING_MODE_EXCLUSIVE,0,nullptr};
 if(upCreateBuffer.load()(d,&b,nullptr,&u.staging)!=VK_SUCCESS){u.staging={};return false;}
 VkMemoryRequirements req{};upGetBufferMemoryRequirements.load()(d,u.staging,&req);
 if(!uploadMemory(d,u,req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,u.stagingMemory)||upBindBufferMemory.load()(d,u.staging,u.stagingMemory,0)!=VK_SUCCESS)return false;
 void* mapped=nullptr;if(upMapMemory.load()(d,u.stagingMemory,0,size,0,&mapped)!=VK_SUCCESS)return false;
 for(size_t i=0;i<regions.size();i++)std::memcpy(static_cast<char*>(mapped)+regions[i].front().bufferOffset,lookup[i].pixels.data(),lookup[i].pixels.size());
 upUnmapMemory.load()(d,u.stagingMemory);
 std::vector<VkImageMemoryBarrier> barriers(regions.size());
 for(size_t i=0;i<barriers.size();i++)barriers[i]={VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,0,VK_ACCESS_TRANSFER_WRITE_BIT,VK_IMAGE_LAYOUT_UNDEFINED,
  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,u.images[i].image,{VK_IMAGE_ASPECT_COLOR_BIT,0,lookup[i].mips,0,1}};
 if(!submitUploadCommands(d,queue,family,u,[&](VkCommandBuffer cmd){
  auto barrier=upCmdPipelineBarrier.load();
  barrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,uint32_t(barriers.size()),barriers.data());
  for(size_t i=0;i<barriers.size();i++){
   upCmdCopyBufferToImage.load()(cmd,u.staging,u.images[i].image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,uint32_t(regions[i].size()),regions[i].data());
   auto& x=barriers[i];x.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;x.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
   x.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;x.newLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  }
  barrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,nullptr,0,nullptr,uint32_t(barriers.size()),barriers.data());
 }))return false;
 const auto submitted=textureNow();
 for(auto& image:u.images){image.submittedAt=submitted;}
 u.usedFamily=family;u.queued=true;return true;
}
bool stageSkinImages(VkDevice device,VkQueue queue,uint32_t family,TextureUpload& upload,
                     const UploadPixels& lookup,uint64_t budget){
 std::vector<SampledUpload> sources;
 sources.reserve(lookup.size());
 for(const auto& [pixels,linear]:lookup){
  if(!pixels)return false;
  const auto& p=*pixels;
  if(!p.w||!p.h||!p.mips||p.mips>ms::textureMipCount(p.w,p.h)||p.pixels.size()!=ms::textureBytes(p.w,p.h,p.mips,p.storage))return false;
  const auto block=p.storage==ms::TextureStorage::Rgba8?0u:unsigned(ms::textureLevelBytes(1,1,p.storage));
  sources.push_back({p.pixels,p.w,p.h,p.mips,uploadFormat(p.storage,p.linear(linear)),VK_IMAGE_TYPE_2D,4,block});
 }
 return stageSampledImages(device,queue,family,upload,sources,budget);
}

UploadPixels readSkinImages(const std::vector<SkinImage>& images,const std::set<VkFormat>& compressedFormats={},unsigned maxTextureSide=4096,
                           const TextureUpload::Allocations& allocations={}){
 UploadPixels out(images.size());
 std::map<const SkinImageFile*,std::vector<size_t>> grouped;
 std::map<const SkinImageFile*,std::vector<size_t>> packed;
 std::map<const SkinImageFile*,bool> generations;
 auto current=[](const SkinImageFile& owner){
  try{
   const auto text=owner.manifest.empty()?ms::manifestText(owner.dir):ms::text(owner.dir+"/"+owner.manifest);
   return ms::jstr(ms::JsonParser(text).parse(),"generation",64)==owner.generation;
  }catch(const std::exception&){return false;}
 };
 for(size_t i=0;i<images.size();i++){
  const auto& image=images[i];
  if(image.decodedPublic){
   const auto& owner=*image.file;
   auto [generation,first]=generations.try_emplace(&owner,false);
   if(first){generation->second=current(owner);}
   if(generation->second&&std::max(image.ref.w,image.ref.h)<=maxTextureSide){
    out[i]={image.decodedPublic,image.linear};
   }
   continue;
  }
  if(const auto* preferred=uploadVariant(image,compressedFormats,maxTextureSide,allocations)){
   const auto& owner=*image.file;
   auto [generation,first]=generations.try_emplace(&owner,false);
   if(first){generation->second=current(owner);}
   if(!generation->second)continue;
   auto load=[&](const ms::GpuTextureVariant& variant){
    try{
     const auto size=ms::textureBytes(variant.width,variant.height,variant.mips,variant.format);
     auto bytes=ms::read(owner.dir+"/"+variant.file,size);
     if(bytes.size()!=size)return false;
     out[i]={std::make_shared<ms::Texture>(ms::Texture{variant.width,variant.height,std::move(bytes),variant.mips,variant.color,variant.format}),image.linear};
     return true;
    }catch(const std::exception&){return false;}
   };
   if(!load(*preferred)){
    const auto limit=std::min(maxResidentSkinTextures,fallbackEstimate(image,allocations));
    for(const auto& alternate:image.ref.gpu){
     if(&alternate==preferred||!supportedVariant(image,alternate,compressedFormats,maxTextureSide))continue;
     const bool linear=alternate.color==ms::TextureColor::Role?image.linear:alternate.color==ms::TextureColor::Linear;
     if(allocationEstimate(allocations,alternate.width,alternate.height,alternate.mips,alternate.format,linear)<=limit&&load(alternate))break;
    }
   }
   if(out[i].first){packed[&owner].push_back(i);continue;}
  }
  if(image.raw.empty()){grouped[image.file.get()].push_back(i);continue;}
  try{
   const auto& owner=*image.file;
   auto check=[&]{ms::require(ms::jstr(ms::JsonParser(ms::text(owner.dir+"/"+owner.manifest)).parse(),"generation",64)==owner.generation,
                              "贴图包已变化");};
   check();
   const unsigned w=image.ref.w,h=image.ref.h;const auto length=4ull*w*h;
   auto bytes=ms::read(owner.dir+"/"+image.raw,length);
   ms::require(bytes.size()==length,"RGBA 贴图长度不符");
   check();
   if(!image.mipFile.empty()){
    const auto extra=image.ref.len-length;
    auto mips=ms::read(owner.dir+"/"+image.mipFile,extra);
    ms::require(mips.size()==extra,"RGBA mipmap 数据长度不符");
    bytes.insert(bytes.end(),mips.begin(),mips.end());check();
    out[i]={std::make_shared<ms::Texture>(ms::Texture{w,h,std::move(bytes),image.ref.mips,image.ref.color}),image.linear};
    continue;
   }
   ms::Texture pixels=image.circle?ms::circleAvatar(w,h,std::move(bytes)):ms::Texture{w,h,std::move(bytes),1,image.ref.color};
   if(image.aspect&&image.fit!=2){
    const unsigned edge=std::max(w,h);
    const unsigned ow=image.aspect>=1?edge:std::max(1l,std::lround(edge*image.aspect));
    const unsigned oh=image.aspect>=1?std::max(1l,std::lround(edge/image.aspect)):edge;
    const float scale=image.fit==1?std::max(float(ow)/w,float(oh)/h):std::min(float(ow)/w,float(oh)/h);
    ms::Texture fitted{ow,oh,ms::Bytes(4ull*ow*oh)};
    for(unsigned y=0;y<oh;y++)for(unsigned x=0;x<ow;x++){
     const float sx=(float(x)+.5f-ow*.5f)/scale+w*.5f,sy=(float(y)+.5f-oh*.5f)/scale+h*.5f;
     if(sx<0||sx>=w||sy<0||sy>=h)continue;
     std::memcpy(fitted.pixels.data()+4ull*(size_t(y)*ow+x),pixels.pixels.data()+4ull*(size_t(sy)*w+size_t(sx)),4);
    }
    pixels=std::move(fitted);
   }
   ms::buildTextureMips(pixels,image.linear);
   out[i]={std::make_shared<ms::Texture>(std::move(pixels)),image.linear};
  }catch(const std::exception&){}
 }
 for(const auto& group:grouped){
  const auto& file=*group.first;
  std::map<std::string,ms::MaterialFile> materials;std::set<std::string> names;
  for(size_t i:group.second){
   const auto& image=images[i];
   const auto key=std::to_string(i);auto& material=materials[key];material.original=false;material.mainRef=image.ref;
   names.insert(key);
  }
  try{
   ms::readTextures(file.dir,file.generation,file.size,materials,names);
   ms::require(ms::jstr(ms::JsonParser(ms::manifestText(file.dir)).parse(),"generation",64)==file.generation,"读取 Vulkan 贴图时转换结果发生变化");
   for(size_t i:group.second){out[i]={std::move(materials.at(std::to_string(i)).main),images[i].linear};}
  }catch(const std::exception&){}
 }
 for(const auto& [owner,indices]:packed){
  if(!current(*owner))for(auto i:indices){out[i]={};}
 }
 return out;
}
void freeClone(VkDevice device,TintDevice& dev,std::map<VkDescriptorSet,TintDevice::Clone>::iterator it){
 const auto set=it->first;
 if(tintFreeDescriptorSets.load()(device,dev.pool,1,&set)==VK_SUCCESS){
  dev.clones.erase(it);--dev.allocated;
 }
}
std::set<VkImageView> pinnedImages(const TintDevice& dev,const CommandPins& pins,bool keepWarm=false){
 const auto& u=dev.upload;
 std::set<VkImageView> pinned;
 for(auto set:pins.sets){
  if(auto clone=dev.clones.find(set);clone!=dev.clones.end()){
   for(auto view:clone->second.views){if(view){pinned.insert(view);}}
  }
 }
 if(dev.preparingCatalog&&dev.preparingCatalog->gpuPrepared.load(std::memory_order_acquire)){
  for(auto id:dev.preparedImages){if(id<u.images.size()&&u.images[id].view){pinned.insert(u.images[id].view);}}
 }
 if(keepWarm){
  for(const auto* workingSet:{&u.protectedWarm,&u.presentWarm}){
   for(auto id:*workingSet){if(id<u.images.size()&&u.images[id].view){pinned.insert(u.images[id].view);}}
  }
 }
 return pinned;
}
void evictImages(VkDevice device,TintDevice& dev,const CommandPins& pins,uint64_t demand,uint64_t limit,
                 bool idle=false,bool keepWarm=false){
 auto& u=dev.upload;
 if(u.fence)return; // The current batch may still be writing an image.
 if(!idle&&u.imageBytes<=limit&&demand<=limit-u.imageBytes)return;
 const auto pinned=pinnedImages(dev,pins,keepWarm);
 std::set<VkImageView> warm;
 for(auto id:u.protectedWarm){
  if(id<u.images.size()&&u.images[id].view){warm.insert(u.images[id].view);}
 }
 std::set<VkImageView> present;
 for(auto id:u.presentWarm){
  if(id<u.images.size()&&u.images[id].view){present.insert(u.images[id].view);}
 }
 const auto priority=[&](VkImageView view){return present.count(view)?2:warm.count(view)?1:0;};
 for(;;){
  const bool pressure=u.imageBytes>limit||demand>limit-u.imageBytes;
  if(!pressure&&!idle)return;
  auto victim=u.resident.end();
  for(auto it=u.resident.begin();it!=u.resident.end();++it){
   if(pinned.count(it->second.gpu.view))continue;
   const auto protectedImage=priority(it->second.gpu.view);
   if(!pressure&&(protectedImage||u.clock-it->second.used<300))continue;
   if(victim==u.resident.end()||std::make_pair(protectedImage,it->second.used)<
      std::make_pair(priority(victim->second.gpu.view),victim->second.used)){victim=it;}
  }
  if(victim==u.resident.end())return;
  const auto& image=victim->second.gpu;
  for(auto it=dev.clones.begin();it!=dev.clones.end();){
   const auto current=it++;
   if(std::find(current->second.views.begin(),current->second.views.end(),image.view)!=current->second.views.end()){
    freeClone(device,dev,current);
   }
  }
  for(auto& alias:u.images){if(alias.view==image.view){alias={};}}
  u.residentViews.erase(image.view);destroyGpuImage(device,image);
  u.imageBytes-=image.bytes;u.resident.erase(victim);
  T().gpuEvictions.fetch_add(1,std::memory_order_relaxed);
 }
}
void releaseTemporaryImage(VkDevice device,TintDevice& dev,const TextureGpu& image){
 if(!image.view)return;
 const auto depth=dev.temporaryDepthViews.extract(image.view);
 for(auto& [set,clone]:dev.clones){
  if(std::find(clone.views.begin(),clone.views.end(),image.view)!=clone.views.end()||
     (!depth.empty()&&std::find(clone.views.begin(),clone.views.end(),depth.mapped())!=clone.views.end())){
   clone.valid=false;
  }
 }
 if(!depth.empty()){tintDestroyImageView.load()(device,depth.mapped(),nullptr);}
 dev.targets.views.erase(image.view);
 dev.targets.images.erase(image.image);
 dev.temporaryImageBytes-=image.bytes;
 destroyGpuImage(device,image);
}
void invalidateBufferClones(TintDevice& dev,VkBuffer buffer){
 for(auto& [set,clone]:dev.clones){
  if(std::find(clone.buffers.begin(),clone.buffers.end(),buffer)!=clone.buffers.end()){clone.valid=false;}
 }
}
void collectTemporaryBuffers(VkDevice device,TintDevice& dev,const CommandPins& pins,bool pressure,
                             const TemporaryBuffer* requested=nullptr){
 for(auto it=dev.temporaryBuffers.begin();it!=dev.temporaryBuffers.end();){
  auto& buffer=it->second;
  if(&buffer==requested||buffer.reference.bufferLease.use_count()>1||pins.buffers.count(buffer.gpu.buffer)||
     dev.temporaryBufferRequests.count(it->first)||(!pressure&&dev.upload.clock-buffer.lastUse<120)){
   ++it;continue;
  }
  if(buffer.gpu.buffer){
   dev.temporaryBuffersByHandle.erase(buffer.gpu.buffer);
   invalidateBufferClones(dev,buffer.gpu.buffer);
   releaseSkinBuffer(device,buffer.gpu);
  }
  it=dev.temporaryBuffers.erase(it);
 }
}
void recordBufferFill(VkCommandBuffer command,VkBuffer buffer,VkDeviceSize offset,VkDeviceSize size,uint32_t pattern){
 constexpr auto all=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,transfer=VK_PIPELINE_STAGE_TRANSFER_BIT;
 constexpr auto memory=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
 const auto barrier=upCmdPipelineBarrier.load();
 VkBufferMemoryBarrier fill{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,nullptr,memory,VK_ACCESS_TRANSFER_WRITE_BIT,
                            VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,buffer,offset,size};
 barrier(command,all,transfer,0,0,nullptr,1,&fill,0,nullptr);
 gpuCmdFillBuffer.load()(command,buffer,offset,size,pattern);
 fill.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;fill.dstAccessMask=memory;
 barrier(command,transfer,all,0,0,nullptr,1,&fill,0,nullptr);
}
void releaseParameterImage(VkDevice device,TintDevice& dev,ShaderPipelines::ParamImage& image){
 if(image.gpu.view){
  for(auto& [set,clone]:dev.clones){
   if(std::find(clone.views.begin(),clone.views.end(),image.gpu.view)!=clone.views.end()){clone.valid=false;}
  }
  dev.temporaryImageBytes-=image.gpu.bytes+image.staging.allocation;
  destroyGpuImage(device,image.gpu);
 }
 releaseSkinBuffer(device,image.staging);
}
void serviceParameterImage(VkDevice device,VkQueue queue,uint32_t family,TintDevice& dev){
 auto& shader=dev.shaders;
 auto& upload=dev.upload;
 if(upload.fence||(shader.parameterImageRequests.empty()&&shader.parameterSnapshotRequests.empty()))return;
 const ms::Bytes* snapshot=nullptr;
 unsigned width=0;
 if(!shader.parameterImageRequests.empty()){
  width=shader.parameterImageRequests.extract(shader.parameterImageRequests.begin()).value();
 }else{
  snapshot=shader.parameterSnapshotRequests.extract(shader.parameterSnapshotRequests.begin()).value();
  width=unsigned(snapshot->size()/16);
 }
 auto& image=snapshot?shader.parameterSnapshots.at(*snapshot):shader.parameterImages.at(width);
 if(dev.renderFrame-image.usedFrame>120)return;
 image.retryAt=upload.clock+8;
 constexpr auto format=VK_FORMAT_R32G32B32A32_SFLOAT;
 VkImageFormatProperties properties{};
 const auto supported=upGetPhysicalDeviceImageFormatProperties.load();
 if(!supported||!shader.physical||
    supported(shader.physical,format,VK_IMAGE_TYPE_1D,VK_IMAGE_TILING_OPTIMAL,
              VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT,0,&properties)!=VK_SUCCESS){
  shader.parameterImagesUnsupported=true;shader.parameterImageRequests.clear();shader.parameterSnapshotRequests.clear();return;
 }
 if(width>properties.maxExtent.width)return;
 const auto used=skinBytes(dev)+dev.temporaryImageBytes+upload.imageBytes;
 if(used>=gpuBudget)return;
 const auto budget=gpuBudget-used;
 const ms::Bytes zero(snapshot?0:size_t(width)*16);
 const auto lease=std::make_shared<const char>(0);
 if(!snapshot&&!makeSkinBuffer(device,upload,image.staging,zero.size(),
                    VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT,nullptr,budget))return;
 TextureUpload batch;batch.memory=upload.memory;
 const std::vector<SampledUpload> sources{{snapshot?*snapshot:zero,width,1,1,format,VK_IMAGE_TYPE_1D,16}};
 if(!stageSampledImages(device,queue,family,batch,sources,budget-image.staging.allocation)){
  releaseUpload(device,batch);releaseSkinBuffer(device,image.staging);return;
 }
 image.gpu=batch.images.front();image.lease=lease;
 dev.temporaryImageBytes+=image.gpu.bytes+image.staging.allocation;
 upload.pool=batch.pool;upload.staging=batch.staging;upload.stagingMemory=batch.stagingMemory;upload.fence=batch.fence;
 upload.initializingResource=lease;
}
void collectParameterImages(VkDevice device,TintDevice& dev){
 auto& shader=dev.shaders;
 for(auto it=shader.parameterImages.begin();it!=shader.parameterImages.end();){
  auto& image=it->second;
  if(image.lease.use_count()>1||shader.parameterImageRequests.count(it->first)||dev.renderFrame-image.usedFrame<120){
   ++it;continue;
  }
  releaseParameterImage(device,dev,image);it=shader.parameterImages.erase(it);
 }
 for(auto it=shader.parameterSnapshots.begin();it!=shader.parameterSnapshots.end();){
  auto& image=it->second;
  if(image.lease.use_count()>1||shader.parameterSnapshotRequests.count(&it->first)||dev.renderFrame-image.usedFrame<120){
   ++it;continue;
  }
  releaseParameterImage(device,dev,image);it=shader.parameterSnapshots.erase(it);
 }
}
void serviceTemporaryBuffers(VkDevice device,VkQueue queue,uint32_t family,TintDevice& dev,const CommandPins& pins){
 if(dev.temporaryBufferRequests.empty())return;
 auto next=dev.temporaryBufferRequests.begin();
 if(dev.upload.fence){
  next=std::find_if(next,dev.temporaryBufferRequests.end(),[](const auto& key){return !key.initialize;});
  if(next==dev.temporaryBufferRequests.end())return;
 }
 auto request=dev.temporaryBufferRequests.extract(next);
 auto& entry=dev.temporaryBuffers.at(request.value());
 const auto& [scope,name,size,usage,stride,initialize,misc]=request.value();
 if(dev.upload.clock-entry.lastUse>120)return;
 entry.retryAt=dev.upload.clock+8;
 const auto available=[&]{
  const auto used=skinBytes(dev)+dev.temporaryImageBytes+dev.upload.imageBytes;
  return used<gpuBudget?gpuBudget-used:0;
 };
 const auto bytes=std::max(size,entry.required);
 if(available()<bytes){
  collectTemporaryBuffers(device,dev,pins,true,&entry);
  const auto reserved=skinBytes(dev)+dev.temporaryImageBytes;
  if(available()<bytes&&reserved<gpuBudget){evictImages(device,dev,pins,bytes,gpuBudget-reserved);}
 }
 if(available()<bytes)return;
 auto lease=std::make_shared<const char>(0);
 if(!makeSkinBuffer(device,dev.upload,entry.gpu,size,usage,nullptr,available(),&entry.required))return;
 if(initialize){
  if(!submitUploadCommands(device,queue,family,dev.upload,[&](VkCommandBuffer command){
   recordBufferFill(command,entry.gpu.buffer,0,entry.gpu.size,0);
  })){
   releaseUploadStaging(device,dev.upload);releaseSkinBuffer(device,entry.gpu);return;
  }
  dev.upload.initializingResource=lease;
 }
 entry.usage=usage;
 entry.reference.kind=migoto::Ref::Buffer;
 entry.reference.hashKnown=false;
 entry.reference.buffer={gpuHandle(entry.gpu.buffer),entry.gpu.generation,0,size,stride,misc};
 entry.reference.bufferLease=std::move(lease);
 dev.temporaryBuffersByHandle.emplace(entry.gpu.buffer,&entry);
 T().noteTextureEvent("vulkan-ini-temporary-buffer",name+" bytes="+std::to_string(size));
}
void collectTemporaryImages(VkDevice device,TintDevice& dev,bool pressure,const TemporaryImage* pending=nullptr){
 for(auto it=dev.temporaryImages.begin();it!=dev.temporaryImages.end();){
  const auto& image=it->second;
  if(&image==pending||image.reference.attachmentLease.use_count()>1||dev.temporaryRequests.count(it->first)||
     dev.upload.clock<image.retainUntil||
     (!pressure&&dev.upload.clock-image.lastUse<120)){
   ++it;continue;
  }
  dev.temporaryImageLeases.erase(image.gpu.view);
  releaseTemporaryImage(device,dev,image.gpu);
  it=dev.temporaryImages.erase(it);
 }
}
void destroyResumedPass(VkDevice device,const ResumedPass& pass){
 if(pass.framebuffer){gpuDestroyFramebuffer.load()(device,pass.framebuffer,nullptr);}
 if(pass.handle&&!pass.independent){gpuDestroyRenderPass.load()(device,pass.handle,nullptr);}
 for(auto variant:{pass.first,pass.final}){
  if(variant){gpuDestroyRenderPass.load()(device,variant,nullptr);}
 }
}
void destroyOutputFramebuffer(VkDevice device,TintDevice& dev,const ResumedPass& pass){
 dev.targets.framebuffers.erase(pass.framebuffer);
 dev.targets.passes.erase(pass.handle);
 destroyResumedPass(device,pass);
}
void collectResumedPasses(VkDevice device,TintDevice& dev){
 for(auto it=dev.resumedPasses.begin();it!=dev.resumedPasses.end();){
  if(it->second.use_count()>1||dev.resumeRequests.count(it->first)||dev.upload.clock-it->second->used<120){++it;continue;}
  destroyResumedPass(device,*it->second);it=dev.resumedPasses.erase(it);
 }
 for(auto it=dev.outputFramebuffers.begin();it!=dev.outputFramebuffers.end();){
  if(it->second.use_count()>1||dev.outputFramebufferRequests.count(it->first)||dev.upload.clock-it->second->used<120){++it;continue;}
  destroyOutputFramebuffer(device,dev,*it->second);it=dev.outputFramebuffers.erase(it);
 }
}
template<class Match>
void forgetOutputFramebuffers(VkDevice device,TintDevice& dev,Match matches){
 for(auto it=dev.outputFramebuffers.begin();it!=dev.outputFramebuffers.end();){
  if(!matches(it->first)){++it;continue;}
  // Recorded commands also begin the game's framebuffer. The game has to retire those uses before destroying it
  // or any of its views, including when GIBox recorded additional compatible framebuffers in the same commands.
  destroyOutputFramebuffer(device,dev,*it->second);
  dev.outputFramebufferRequests.erase(it->first);
  it=dev.outputFramebuffers.erase(it);
 }
}
void serviceResumedPasses(VkDevice device,TintDevice& dev){
 const auto create=gpuCreateRenderPass.load();
 if(!dev.resumeRequests.empty()){
  auto request=dev.resumeRequests.extract(dev.resumeRequests.begin());
  auto& pass=*dev.resumedPasses.at(request.key());
  const auto& recipe=request.mapped();
  auto make=[&](const attachments::ResumePass& source,VkRenderPass& handle){
   VkRenderPass created{};
   if(!create||source.create(device,create,created)!=VK_SUCCESS)return false;
   handle=created;
   return true;
  };
  if(!make(recipe.resume,pass.handle)||(recipe.preservation&&
     (!make(recipe.preservation->first,pass.first)||!make(recipe.preservation->second,pass.final)))){
   destroyResumedPass(device,pass);
   pass.handle=pass.first=pass.final={};
   pass.unavailable=true;
  }
 }
 if(dev.outputFramebufferRequests.empty())return;
 auto request=dev.outputFramebufferRequests.extract(dev.outputFramebufferRequests.begin());
 const auto& [key,frame,generation,views,slots,fullscreen]=request.key();
 auto& pass=*dev.outputFramebuffers.at(request.key());
 const auto parent=dev.targets.framebuffers.find(frame);
 const auto original=dev.targets.passes.find(key.first);
 const auto createFrame=gpuCreateFramebuffer.load();
 if(!create||!createFrame||parent==dev.targets.framebuffers.end()||parent->second.generation!=generation||
    original==dev.targets.passes.end()||original->second.generation!=key.second){pass.unavailable=true;return;}
 std::vector<VkImageView> attachments;
 attachments.reserve(views.size());
 for(const auto& [view,version]:views){
  if(!dev.targets.describe(view,version)){pass.unavailable=true;return;}
  attachments.push_back(view);
 }
 const auto& job=request.mapped();
 std::shared_ptr<OwnedRenderTarget> independent;
 if(job.independent){
  const auto query=upGetPhysicalDeviceProperties.load();
  const auto destroy=gpuDestroyRenderPass.load();
  if(!dev.shaders.physical||!query||!destroy){pass.unavailable=true;return;}
  VkPhysicalDeviceProperties properties{};query(dev.shaders.physical,&properties);
  if(job.renderPass.colorCount>properties.limits.maxColorAttachments||
     (views.empty()&&!(properties.limits.framebufferNoAttachmentsSampleCounts&job.independent->samples))){
   pass.unavailable=true;return;
  }
  independent=std::make_shared<OwnedRenderTarget>();
  independent->layout=*job.independent;independent->device=device;independent->destroy=destroy;
 }
 const auto sub=job.renderPass.subpass();
 const auto passInfo=job.renderPass.info(sub);
 if(create(device,&passInfo,nullptr,&pass.handle)!=VK_SUCCESS){pass.handle={};pass.unavailable=true;return;}
 if(independent){independent->pass=pass.handle;pass.independent=std::move(independent);}
 const auto& size=parent->second.size;
 const VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,nullptr,0,pass.handle,uint32_t(attachments.size()),
                                     attachments.data(),size.width,size.height,parent->second.layers};
 if(createFrame(device,&info,nullptr,&pass.framebuffer)!=VK_SUCCESS){
  pass.framebuffer={};destroyResumedPass(device,pass);pass.independent.reset();pass.handle={};pass.unavailable=true;
  return;
 }
 dev.targets.pass(pass.handle,passInfo);
 dev.targets.framebuffer(pass.framebuffer,info);
}
VkFormat iniTypedFormat(std::string_view format);
bool graphicsRecordingQueue(const TintDevice& device,const TintCmd& command){
 const auto pool=device.families.find(command.pool);
 return device.upload.queued&&pool!=device.families.end()&&pool->second==device.upload.usedFamily;
}
CompositionToken reserveCompositionUniform(TintDevice& device,TintCmd& command){
 if(command.level!=VK_COMMAND_BUFFER_LEVEL_PRIMARY||!command.targets.inlineCommands||
    !device.unprotectedPools.count(command.pool)||!graphicsRecordingQueue(device,command)||
    (command.composition&&command.composition->sealed))return {};
 const auto ready=std::find_if(device.compositionUniforms.begin(),device.compositionUniforms.end(),
                              [](const auto& flag){return flag.use_count()==1;});
 if(ready==device.compositionUniforms.end()){device.compositionRequested=true;return {};}
 if(!command.composition){command.composition=std::make_unique<CompositionRecording>();}
 auto& flag=**ready;
 command.composition->uniforms.push_back(*ready);
 flag.write(0.f);
 flag.composed=false;
 flag.used=device.upload.clock;
 flag.serial=++compositionSerial;
 return {flag.gpu.buffer,flag.serial};
}
CompositionUniform* findCompositionUniform(const TintCmd& command,CompositionToken token){
 if(!token||!command.composition||command.composition->sealed)return nullptr;
 for(const auto& flag:command.composition->uniforms){
  if(flag->gpu.buffer==token.buffer&&flag->serial==token.serial){return flag.get();}
 }
 return nullptr;
}
void finishComposition(TintCmd& command,CompositionToken token){
 if(auto* flag=findCompositionUniform(command,token)){flag->composed=true;}
}
void serviceCompositionUniform(VkDevice device,TintDevice& dev){
 if(!dev.compositionRequested)return;
 dev.compositionRequested=false;
 if(std::any_of(dev.compositionUniforms.begin(),dev.compositionUniforms.end(),[](const auto& flag){return flag.use_count()==1;}))return;
 const auto used=skinBytes(dev)+dev.temporaryImageBytes+dev.upload.imageBytes;
 if(used>=gpuBudget)return;
 const std::array<float,8> zero{};
 auto& flag=*dev.compositionUniforms.emplace_back(std::make_shared<CompositionUniform>());
 if(!makeSkinBuffer(device,dev.upload,flag.gpu,CompositionUniform::size,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                    zero.data(),gpuBudget-used,nullptr,&flag.mapped)){
  dev.compositionUniforms.pop_back();return;
 }
 flag.used=dev.upload.clock;
}
void collectCompositionUniforms(VkDevice device,TintDevice& dev){
 for(auto at=dev.compositionUniforms.begin();at!=dev.compositionUniforms.end();){
  auto& flag=*at;
  if(flag.use_count()!=1||dev.upload.clock-flag->used<120){++at;continue;}
  invalidateBufferClones(dev,flag->gpu.buffer);
  releaseCompositionUniform(device,*flag);
  at=dev.compositionUniforms.erase(at);
 }
}
std::optional<attachments::ImageSpec> temporaryImageSpec(TintDevice& dev,const TintCmd& command,
                                                          migoto::AttachmentRef source,std::string_view format,
                                                          bool storage=false,bool resolve=false){
 if(!dev.unprotectedPools.count(command.pool)||!command.targets.inlineCommands||!graphicsRecordingQueue(dev,command)){
  return {};
 }
 auto spec=dev.targets.temporarySpec(reinterpret_cast<VkImageView>(uintptr_t(source.view)),source.generation);
 if(!spec)return {};
 if(!format.empty()){
  constexpr std::string_view prefix="dxgi_format_";
  if(format.substr(0,prefix.size())==prefix){format.remove_prefix(prefix.size());}
  const auto replacement=iniTypedFormat(format);
  if(replacement==VK_FORMAT_UNDEFINED||spec->range.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT){
   return {};
  }
  spec->format=replacement;
 }
 if(resolve){
  if(spec->range.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT||spec->samples==VK_SAMPLE_COUNT_1_BIT||
     !gpuCmdResolveImage.load()||dev.targets.views.at(reinterpret_cast<VkImageView>(uintptr_t(source.view))).format!=spec->format)return {};
  spec->samples=VK_SAMPLE_COUNT_1_BIT;
 }
 if(storage&&spec->range.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT&&spec->samples==VK_SAMPLE_COUNT_1_BIT){
  const auto ci=spec->create();
  VkImageFormatProperties props{};
  const auto query=upGetPhysicalDeviceImageFormatProperties.load();
  const auto usage=ci.usage|VK_IMAGE_USAGE_STORAGE_BIT;
  if(query&&dev.shaders.physical&&query(dev.shaders.physical,ci.format,ci.imageType,ci.tiling,usage,ci.flags,&props)==VK_SUCCESS){
   spec->usage=usage;
  }
 }
 return spec;
}
migoto::AttachmentAllocation requestTemporaryImage(TintDevice& dev,const TintCmd& command,uint64_t scope,
                                                  const std::string& name,migoto::AttachmentRef source,
                                                  std::string_view format,bool storage=false,bool resolve=false){
 const auto spec=temporaryImageSpec(dev,command,source,format,storage,resolve);
 if(!spec&&resolve)return {{},"resolve_msaa 需要同格式的多采样颜色附件和可用的 Vulkan resolve 命令"};
 if(!spec)return {{},"copy_desc 缺少可用的附件描述或绘制上下文"};
 const TemporaryImageKey key{scope,name,*spec};
 auto it=dev.temporaryImages.find(key);
 if(it==dev.temporaryImages.end()){
  if(dev.temporaryRequests.size()>=32)return {{},"等待排队创建 Vulkan 临时附件"};
  it=dev.temporaryImages.try_emplace(key).first;
 }
 auto& entry=it->second;
 entry.lastUse=dev.upload.clock;
 if(entry.gpu.view)return {entry.reference};
 if(entry.error)return {{},entry.error};
 if(entry.retryAt<=dev.upload.clock&&dev.temporaryRequests.size()<32){dev.temporaryRequests.insert(key);}
 return {{},entry.waiting};
}
bool describesTemporaryImage(VkPhysicalDevice physical,const VkImageCreateInfo& ci){
 const auto query=upGetPhysicalDeviceImageFormatProperties.load();
 VkImageFormatProperties properties{};
 return query&&physical&&query(physical,ci.format,ci.imageType,ci.tiling,ci.usage,ci.flags,&properties)==VK_SUCCESS&&
        ci.extent.width<=properties.maxExtent.width&&ci.extent.height<=properties.maxExtent.height&&
        ci.mipLevels<=properties.maxMipLevels&&ci.arrayLayers<=properties.maxArrayLayers&&(properties.sampleCounts&ci.samples);
}
void publishTemporaryImage(VkDevice device,TintDevice& dev,const TemporaryImageKey& key,TextureGpu image,
                           const std::shared_ptr<const void>& lease,bool group){
 const auto& spec=std::get<2>(key);
 const auto ci=spec.create();
 const VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,nullptr,0,image.image,spec.type,
                                 spec.format,{},spec.range};
 dev.targets.image(image.image,ci);
 dev.targets.view(image.view,view);
 const auto& captured=dev.targets.views.at(image.view);
 auto& target=dev.temporaryImages[key];
 target.gpu=image;
 target.reference=migoto::Ref::attached({gpuHandle(image.view),captured.generation});
 target.reference.attachmentLease=lease;
 dev.temporaryImageLeases[image.view]=lease;
 target.lastUse=dev.upload.clock;
 if(group){target.retainUntil=dev.upload.clock+120;}
 if(spec.samples==VK_SAMPLE_COUNT_1_BIT){
  VkFormatProperties format{};
  if(const auto query=upGetPhysicalDeviceFormatProperties.load()){query(dev.shaders.physical,spec.format,&format);}
  constexpr auto required=VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
  if((format.optimalTilingFeatures&required)==required){dev.filterableTemporaryAttachments.insert(spec.format);}
  if((ci.usage&VK_IMAGE_USAGE_SAMPLED_BIT)&&spec.range.aspectMask==(VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT)){
   auto depth=view;depth.subresourceRange.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;
   VkImageView sampled{};
   if(tintCreateImageView.load()(device,&depth,nullptr,&sampled)==VK_SUCCESS){dev.temporaryDepthViews.emplace(image.view,sampled);}
  }
 }
 dev.temporaryImageBytes+=image.bytes;
 T().temporaryAllocations.fetch_add(1,std::memory_order_relaxed);
 const auto peak=T().temporaryPeakBytes.load(std::memory_order_relaxed);
 if(dev.temporaryImageBytes>peak){T().temporaryPeakBytes.store(dev.temporaryImageBytes,std::memory_order_relaxed);}
 T().noteTextureEvent("vulkan-ini-temporary-attachment",std::get<1>(key)+" "+std::to_string(ci.extent.width)+"x"+
                      std::to_string(ci.extent.height)+" format="+std::to_string(ci.format)+" bytes="+std::to_string(image.bytes));
}
bool fitsTemporaryBudget(uint64_t budget,uint64_t base,uint64_t textures,uint64_t demand){
 return base<=budget&&textures<=budget-base&&demand<=budget-base-textures;
}
bool reserveTemporaryImages(VkDevice device,TintDevice& dev,const CommandPins& pins,uint64_t demand,uint64_t budget,
                            bool group,const TemporaryImage* pending){
 const auto geometry=skinBytes(dev);
 if(fitsTemporaryBudget(budget,geometry+dev.temporaryImageBytes,dev.upload.imageBytes,demand))return true;
 if(group){
  // Decide whether releasing any idle resources could make room before disturbing the active texture working set.
  const auto pinned=pinnedImages(dev,pins,true);
  uint64_t textures=0,temporary=0;
  for(const auto& [key,image]:dev.upload.resident){if(pinned.count(image.gpu.view)){textures+=image.gpu.bytes;}}
  for(const auto& [key,image]:dev.temporaryImages){
   if(image.reference.attachmentLease.use_count()>1||dev.upload.clock<image.retainUntil||dev.temporaryRequests.count(key)){
    temporary+=image.gpu.bytes;
   }
  }
  const auto shared=dev.temporaryImageBytes;
  uint64_t reclaimable=0;
  for(const auto& [key,image]:dev.temporaryImages){reclaimable+=image.gpu.bytes;}
  if(!fitsTemporaryBudget(budget,geometry+shared-reclaimable+temporary,textures,demand))return false;
 }
 collectTemporaryImages(device,dev,true,pending);
 const auto base=skinBytes(dev)+dev.temporaryImageBytes;
 if(base<=budget&&demand<=budget-base){evictImages(device,dev,pins,demand,budget-base,false,group);}
 return fitsTemporaryBudget(budget,base,dev.upload.imageBytes,demand);
}
enum class TemporaryResult { Ready, Budget, Unavailable, Unsupported };
TemporaryResult prepareTemporaryImages(VkDevice device,VkQueue queue,uint32_t family,TintDevice& dev,const CommandPins& pins,
                                       const TemporaryImageGroupKey& keys,bool group,uint64_t budget,
                                       const TemporaryImage* pending=nullptr){
 struct Job {
  const TemporaryImageKey* key;
  TextureGpu image{};
  VkMemoryRequirements requirement{};
 };
 struct Jobs {
  VkDevice device;
  std::vector<Job> items{};
  ~Jobs(){for(const auto& job:items){destroyGpuImage(device,job.image);}}
 } jobs{device};
 std::vector<std::shared_ptr<const void>> existing;
 for(const auto& key:keys){
  const auto at=dev.temporaryImages.find(key);
  if(at!=dev.temporaryImages.end()&&at->second.gpu.view){
   existing.push_back(at->second.reference.attachmentLease);
   continue;
  }
  jobs.items.push_back({&key});
 }
 if(jobs.items.empty())return TemporaryResult::Ready;
 const auto create=[&](Job& job){
  const auto ci=std::get<2>(*job.key).create();
  if(!describesTemporaryImage(dev.shaders.physical,ci))return TemporaryResult::Unsupported;
  if(upCreateImage.load()(device,&ci,nullptr,&job.image.image)!=VK_SUCCESS)return TemporaryResult::Unavailable;
  upGetImageMemoryRequirements.load()(device,job.image.image,&job.requirement);
  if(dev.temporaryRequirements.size()<128){
   dev.temporaryRequirements.insert_or_assign(std::get<2>(*job.key),job.requirement.size);
  }
  return TemporaryResult::Ready;
 };
 uint64_t demand=0;
 for(auto& job:jobs.items){
  const auto known=dev.temporaryRequirements.find(std::get<2>(*job.key));
  if(known!=dev.temporaryRequirements.end()){demand+=known->second;continue;}
  if(const auto status=create(job);status!=TemporaryResult::Ready)return status;
  demand+=job.requirement.size;
 }
 if(!reserveTemporaryImages(device,dev,pins,demand,budget,group,pending))return TemporaryResult::Budget;
 demand=0;
 for(auto& job:jobs.items){
  if(!job.image.image){if(const auto status=create(job);status!=TemporaryResult::Ready)return status;}
  demand+=job.requirement.size;
 }
 if(!fitsTemporaryBudget(budget,skinBytes(dev)+dev.temporaryImageBytes,dev.upload.imageBytes,demand))return TemporaryResult::Budget;
 auto leases=std::make_shared<std::vector<std::shared_ptr<const void>>>();
 leases->reserve(jobs.items.size());
 std::vector<VkImageMemoryBarrier> transitions;
 transitions.reserve(jobs.items.size());
 for(auto& job:jobs.items){
  const auto& spec=std::get<2>(*job.key);
  auto& image=job.image;
  const auto& req=job.requirement;
  if(!uploadMemory(device,dev.upload,req,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,image.memory)||
     upBindImageMemory.load()(device,image.image,image.memory,0)!=VK_SUCCESS)return TemporaryResult::Unavailable;
  const VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,nullptr,0,image.image,spec.type,
                                   spec.format,{},spec.range};
  if(tintCreateImageView.load()(device,&view,nullptr,&image.view)!=VK_SUCCESS){
   image.view={};return TemporaryResult::Unavailable;
  }
  image.bytes=req.size;image.format=spec.format;image.mips=spec.mips;
  leases->push_back(std::make_shared<const char>(0));
  transitions.push_back({VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,0,VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT,
   VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_GENERAL,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,image.image,spec.range});
 }
 if(!submitUploadCommands(device,queue,family,dev.upload,[&](VkCommandBuffer command){
  upCmdPipelineBarrier.load()(command,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                              0,0,nullptr,0,nullptr,uint32_t(transitions.size()),transitions.data());
 })){
  releaseUploadStaging(device,dev.upload);return TemporaryResult::Unavailable;
 }
 dev.upload.initializingResource=leases;
 for(size_t i=0;i<jobs.items.size();++i){
  auto& job=jobs.items[i];publishTemporaryImage(device,dev,*job.key,std::exchange(job.image,{}),(*leases)[i],group);
 }
 return TemporaryResult::Ready;
}
void serviceTemporaryImages(VkDevice device,VkQueue queue,uint32_t family,TintDevice& dev,const CommandPins& pins,
                            uint64_t budget=gpuBudget){
 if(dev.upload.fence)return;
 for(auto& [keys,group]:dev.temporaryGroups){
  if(!group.queued)continue;
  group.queued=false;
  if(dev.upload.clock-group.lastUse>120)continue;
  const auto status=prepareTemporaryImages(device,queue,family,dev,pins,keys,true,budget);
  if(status==TemporaryResult::Unsupported){group.error="透明附件组包含设备不支持的格式";}
  if(status==TemporaryResult::Budget){
   T().temporaryBudgetFallbacks.fetch_add(1,std::memory_order_relaxed);
   group.retryAt=dev.upload.clock+120;
  }
  if(status==TemporaryResult::Unavailable){group.retryAt=dev.upload.clock+120;}
  return;
 }
 if(dev.temporaryRequests.empty())return;
 auto job=dev.temporaryRequests.extract(dev.temporaryRequests.begin());
 auto& target=dev.temporaryImages.at(job.value());
 if(dev.upload.clock-target.lastUse>120)return;
 target.retryAt=dev.upload.clock+8;
 switch(prepareTemporaryImages(device,queue,family,dev,pins,{job.value()},false,budget,&target)){
  case TemporaryResult::Unsupported:target.error="设备不支持按源描述创建 Vulkan 临时附件";break;
  case TemporaryResult::Budget:target.waiting="Vulkan 显存预算不足，临时附件等待回收";break;
  case TemporaryResult::Unavailable:target.waiting="设备暂时无法分配 Vulkan 临时附件";break;
  case TemporaryResult::Ready:break;
 }
}
void serviceSkinImages(VkDevice device,VkQueue queue,uint32_t family,TintDevice& dev,const CommandPins& pins,uint64_t limit){
 auto& u=dev.upload;
 if(u.fence)return;
 if(u.reading.valid()){
  if(u.reading.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
  try{u.decoded=u.reading.get();}catch(const std::exception&){u.decoded.clear();}
  if(u.readVersion!=u.version){u.decoded.clear();u.readingIds.clear();}
 }
 if(!u.readingIds.empty()){
  if(u.clock<u.nextAttempt)return;
  UploadPixels pixels;std::vector<unsigned> ready;
  uint64_t bytes=0;
  for(size_t i=0;i<u.readingIds.size();i++){
   const auto id=u.readingIds[i];
   if(u.overBudget.count(id)&&!dev.preparedImages.count(id))continue;
   if(i<u.decoded.size()&&u.decoded[i].first){
    ready.push_back(id);pixels.push_back(u.decoded[i]);
    const auto& decoded=*u.decoded[i].first;
    bytes+=allocationEstimate(u.allocations,decoded.w,decoded.h,decoded.mips,decoded.storage,decoded.linear(u.decoded[i].second));
   }else{u.unavailable.insert(id);}
  }
  if(!pixels.empty()){
   evictImages(device,dev,pins,bytes,limit);
   const auto available=u.imageBytes<limit?limit-u.imageBytes:0;
   if(!available){u.nextAttempt=u.clock+8;return;}
   TextureUpload batch;batch.memory=u.memory;batch.compressedFormats=u.compressedFormats;
   const bool uploaded=stageSkinImages(device,queue,family,batch,pixels,available);
   if(u.allocations.size()>2048){u.allocations.clear();}
   for(const auto& [format,size]:batch.allocations){
    if(u.allocations.try_emplace(format,size).second){dev.warmDirty=true;}
   }
   if(!uploaded){
    if(batch.rejectedFormat!=VK_FORMAT_UNDEFINED){
     u.compressedFormats.erase(batch.rejectedFormat);
     u.requested.insert(ready.begin(),ready.end());
     u.readingIds.clear();u.decoded.clear();
    }
    releaseUpload(device,batch);u.nextAttempt=u.clock+8;return;
   }
   for(size_t i=0;i<ready.size();i++){
    const auto id=ready[i];
    auto& image=u.resident.emplace(u.imageKeys[id],ResidentImage{batch.images[i],u.clock}).first->second;
    u.residentViews.emplace(image.gpu.view,&image);
    u.images[id]=image.gpu;
    T().noteTextureEvent("vulkan-texture-upload",textureDetails(u.assets[id],image.gpu));
   }
   u.imageBytes+=batch.imageBytes;
   u.pool=batch.pool;u.staging=batch.staging;u.stagingMemory=batch.stagingMemory;u.fence=batch.fence;
  }
  u.decoded.clear();u.readingIds.clear();return;
 }
 std::vector<SkinImage> inputs;
 std::set<ImageKey> inBatch;
 uint64_t bytes=0;
 std::set<unsigned> present;
 for(auto id:u.presentWarm){
  if(u.requested.count(id)||u.warm.count(id)){present.insert(id);}
 }
 auto& waiting=present.empty()?(u.requested.empty()?u.warm:u.requested):present;
 for(auto at=waiting.begin();at!=waiting.end();){
  const auto id=*at;
  if(auto cached=u.resident.find(u.imageKeys[id]);cached!=u.resident.end()){
   cached->second.used=u.clock;u.images[id]=cached->second.gpu;
  }else if(inBatch.insert(u.imageKeys[id]).second){
   const auto& asset=u.assets.at(id);
   const auto* blocks=uploadVariant(asset,u.compressedFormats,u.maxTextureSide,u.allocations);
   const auto size=blocks?ms::textureBytes(blocks->width,blocks->height,blocks->mips,blocks->format):asset.ref.len;
   if(bytes&&bytes+size>skinTextureBatch)break;
   bytes+=size;inputs.push_back(u.assets[id]);u.readingIds.push_back(id);
  }else{++at;continue;}
  if(!present.empty()){u.warm.erase(id);u.requested.erase(id);}
  at=waiting.erase(at);
 }
 if(inputs.empty())return;
 u.readVersion=u.version;
 try{u.reading=std::async(std::launch::async,readSkinImages,std::move(inputs),u.compressedFormats,u.maxTextureSide,u.allocations);}
 catch(const std::exception&){u.requested.insert(u.readingIds.begin(),u.readingIds.end());u.readingIds.clear();}
}
void synchronizeSkinProfiles(TintDevice& dev){
 auto& skin=dev.skin;
 std::map<uint64_t,unsigned> indices;
 std::set<const ms::LogicSpec*> logic;
 std::vector<SharedGpuSkin> profiles(sharedSkins.size());
 for(unsigned i=0;i<sharedSkins.size();i++){
  const auto& source=sharedSkins[i];
  profiles[i].resourceVersion=source.resourceVersion;
  if(auto prepared=dev.preparedSkins.find(source.resourceVersion);prepared!=dev.preparedSkins.end()){
   profiles[i]=std::move(prepared->second);dev.preparedSkins.erase(prepared);
  }
  indices.emplace(source.resourceVersion,i);
  if(source.logic){logic.insert(source.logic.get());}
 }
 std::map<unsigned,unsigned> remap;
 for(unsigned i=0;i<skin.profiles.size();i++){
  auto& prior=skin.profiles[i];
  if(auto keep=indices.find(prior.resourceVersion);keep!=indices.end()){
   profiles[keep->second]=std::move(prior);remap.emplace(i,keep->second);continue;
  }
  for(const auto& buffer:prior.input){if(buffer.buffer){skin.retired.push_back(buffer);}}
  for(const auto& attribute:prior.attributeBuffers){if(attribute.second.buffer){skin.retired.push_back(attribute.second);}}
  if(prior.count){skin.retiredUniforms.push_back(prior.count);}
 }
 skin.profiles.swap(profiles);
 for(auto it=skin.sourceProfiles.begin();it!=skin.sourceProfiles.end();){
  Profiles kept;
  for(auto profile:it->second){
   if(auto found=remap.find(profile);found!=remap.end()){kept.insert(found->second);}
  }
  if(kept.empty()){skin.earlySources.erase(it->first);skin.sourceVersions.erase(it->first);it=skin.sourceProfiles.erase(it);}
  else{it->second=std::move(kept);++it;}
 }
 for(auto it=skin.sharedOutput.begin();it!=skin.sharedOutput.end();){
  if(indices.count(it->first.second)){++it;continue;}
  if(it->second.buffer.buffer){skin.retired.push_back(it->second.buffer);}
  it=skin.sharedOutput.erase(it);
 }
 for(auto it=skin.sharedRemaps.begin();it!=skin.sharedRemaps.end();){
  if(indices.count(std::get<2>(it->first))){++it;continue;}
  if(it->second){skin.retiredSets.push_back(it->second);}
  it=skin.sharedRemaps.erase(it);
 }
 for(auto it=dev.logic.begin();it!=dev.logic.end();){
  if(logic.count(it->first)){++it;}
  else{
   it->second.save();it->second.release();it=dev.logic.erase(it);
  }
 }
 skin.layoutSamples.clear();dev.skinVersion=T().skinVersion;
}
void synchronizeCatalog(TintDevice& dev){
 if(!T().hotReload||dev.catalogVersion==T().registryVersion)return;
 auto& u=dev.upload;
 if(dev.skinVersion!=T().skinVersion){synchronizeSkinProfiles(dev);}
 dev.catalogVersion=T().registryVersion;++u.version;
 u.requested.clear();u.warm.clear();u.unavailable.clear();u.nextAttempt=0;u.meshDemand=0;
 if(!u.reading.valid()){u.readingIds.clear();u.decoded.clear();}
 u.images.assign(sharedImages.size(),{});u.imageKeys.clear();u.imageKeys.reserve(sharedImages.size());u.assets=sharedImages;
 std::set<ImageKey> tracked;
 for(size_t i=0;i<sharedImages.size();i++){
  u.imageKeys.push_back(imageKey(sharedImages[i]));
  if(!sharedImages[i].raw.empty()){tracked.insert(u.imageKeys.back());}
  if(auto cached=u.resident.find(u.imageKeys.back());cached!=u.resident.end()){u.images[i]=cached->second.gpu;}
 }
 for(auto it=u.textureTiming.begin();it!=u.textureTiming.end();){
  if(!tracked.count(it->first)){it=u.textureTiming.erase(it);}else{++it;}
 }
 dev.warmDirty=true;
 refreshWarmSelection(dev);
}
void serviceStagedCatalog(VkDevice device,TintDevice& dev){
 auto next=std::atomic_load(&stagedCatalog);
 auto& upload=dev.upload;
 if(next!=dev.preparingCatalog){
  for(auto& entry:dev.preparedSkins)for(auto& buffer:entry.second.input){releaseSkinBuffer(device,buffer);}
  dev.preparedSkins.clear();dev.preparedImages.clear();dev.stagedIniBuffers.clear();dev.preparingCatalog=next;
  if(upload.assets.size()>sharedImages.size()){
   const auto limit=unsigned(sharedImages.size());
   for(auto* ids:{&upload.warm,&upload.requested,&upload.protectedWarm,&upload.unavailable}){
    ids->erase(ids->lower_bound(limit),ids->end());
   }
   upload.assets.resize(limit);upload.imageKeys.resize(limit);upload.images.resize(limit);
   ++upload.version;
   if(!upload.reading.valid()){upload.readingIds.clear();upload.decoded.clear();}
  }
  if(next){
   const auto app=std::atomic_load(&T().skinChoices);
   std::set<unsigned> sources;
   const auto geometry=skinBytes(dev)+dev.temporaryImageBytes;
   uint64_t remaining=std::min(maxResidentSkinTextures,geometry<gpuBudget?gpuBudget-geometry:0);
   auto admit=[&](std::set<unsigned>& group){
    group.erase(~0u);
    uint64_t size=0;
    for(auto id:group){if(!sources.count(id)){size+=allocationEstimate(upload,next->images[id]);}}
    if(size<=remaining){
     remaining-=size;sources.insert(group.begin(),group.end());
    }
   };
   std::map<std::string,std::set<unsigned>> models;
   for(unsigned profile:next->replaceSkins){
    const auto& skin=next->skins[profile];
    auto values=skin.variants.defaults;
    if(app){
     const auto found=app->values.find(next->skinMods[profile]);
     if(found!=app->values.end()){values=ms::pick(skin.variants,found->second);}
    }
    if(!ms::drawn(skin.replaceWhen,values))continue;
    std::set<unsigned> images;
    for(const auto& group:skin.iniDraws)for(const auto& row:group){
     if(ms::drawn(row.when,values)){images.insert(row.images.begin(),row.images.end());}
    }
    images.insert(skin.images.begin(),skin.images.end());
    if(skin.animated){admit(images);}
    else{
     auto& model=models[next->skinMods[profile]];
     model.insert(images.begin(),images.end());
    }
   }
   for(auto& model:models){admit(model.second);}
   for(unsigned profile:next->replaceTextures){
    const auto& program=next->textures[profile];
    queueIniBuffers(program,dev,dev.stagedIniBuffers);
    const auto fit=program.loading?unsigned(T().renderLoadingFit.load(std::memory_order_relaxed)):0u;
    std::set<unsigned> images;
    for(const auto& resource:program.images){images.insert(resource.second.front()[fit]);}
    admit(images);
   }
   for(unsigned source:sources){
    const auto& image=next->images[source];
    auto key=imageKey(image);
    auto match=std::find(upload.imageKeys.begin(),upload.imageKeys.end(),key);
    if(match!=upload.imageKeys.end()){dev.preparedImages.insert(unsigned(match-upload.imageKeys.begin()));continue;}
    const auto cached=upload.resident.find(key);
    dev.preparedImages.insert(unsigned(upload.images.size()));
    upload.assets.push_back(image);upload.imageKeys.push_back(std::move(key));
    upload.images.push_back(cached==upload.resident.end()?TextureGpu{}:cached->second.gpu);
   }
  }
 }
 if(!next||next->gpuPrepared.load(std::memory_order_acquire))return;
 for(unsigned id:dev.preparedImages){queueWarmImage(upload,id);}
 if(!dev.stagedIniBuffers.empty()){prepareIniBuffer(device,dev,dev.stagedIniBuffers);return;}
 for(unsigned profile:next->replaceSkins){
  const auto& skin=next->skins[profile];
  if(dev.preparedSkins.count(skin.resourceVersion))continue;
  const auto& mesh=*skin.mesh;
  const auto bytes=mesh.rest.size()+mesh.weights.size()+mesh.attributes.size()+mesh.indices.size()+65536;
  if(!geometryRoom(dev,bytes,false))return;
  SharedGpuSkin prepared;prepared.resourceVersion=skin.resourceVersion;
  prepared.ready=prepareSkinInput(device,upload,mesh,prepared.input,skin.rigid);
  if(prepared.ready){dev.preparedSkins.emplace(skin.resourceVersion,std::move(prepared));}
  return; // Keep buffer allocation work bounded per submit.
 }
 if(!upload.fence&&std::all_of(dev.preparedImages.begin(),dev.preparedImages.end(),[&](auto id){return bool(upload.images[id].view);})){
  next->gpuPrepared.store(true,std::memory_order_release);
 }
}
void collectGpuResources(VkDevice device,TintDevice& dev,const CommandPins& pins){
 auto& skin=dev.skin;
 auto& text=dev.textLayouts;
 text.erase(std::remove_if(text.begin(),text.end(),[&](const auto& layout){return dev.renderFrame-layout.used>=300;}),text.end());
 for(auto it=dev.shaders.parameters.begin();it!=dev.shaders.parameters.end();){
  if(dev.upload.clock-it->second.used>120){it=dev.shaders.parameters.erase(it);}
  else{++it;}
 }
 for(auto it=dev.shaders.cached.begin();it!=dev.shaders.cached.end();){
  const auto& shader=it->second;
  if(!shader.done||pins.pipelines.count(shader.variant.handle)||
     ((!shader.source||shader.source->alive.load(std::memory_order_acquire))&&dev.upload.clock-shader.used<900)){++it;continue;}
  customShader::release(device,shaderBuildApi(),shader.variant);
  it=dev.shaders.cached.erase(it);
 }
 for(auto it=dev.iniBuffers.begin();it!=dev.iniBuffers.end();){
  if(it->first.use_count()>1||pins.buffers.count(it->second.buffer)){++it;continue;}
  invalidateBufferClones(dev,it->second.buffer);
  releaseSkinBuffer(device,it->second);
  it=dev.iniBuffers.erase(it);
 }
 for(auto it=skin.sharedOutput.begin();it!=skin.sharedOutput.end();){
  const auto age=dev.upload.clock-it->second.used;
  if(pins.buffers.count(it->second.buffer.buffer)||age<(dev.upload.meshDemand?8u:300u)){++it;continue;}
  for(auto binding=skin.sharedRemaps.begin();binding!=skin.sharedRemaps.end();){
   if(std::get<0>(binding->first)!=it->first.first||std::get<2>(binding->first)!=it->first.second){++binding;continue;}
   if(binding->second){skin.retiredSets.push_back(binding->second);}
   binding=skin.sharedRemaps.erase(binding);
  }
  releaseSkinBuffer(device,it->second.buffer);it=skin.sharedOutput.erase(it);
 }
 if(skin.allocated>=maxSkinSets){
  for(auto it=skin.sharedRemaps.begin();it!=skin.sharedRemaps.end();++it){
   if(it->second&&!pins.sets.count(it->second)){
    skin.retiredSets.push_back(it->second);skin.sharedRemaps.erase(it);break;
   }
  }
 }
 // A split skin may require two distinct counts. Make room off the
 // dispatch path, only after a miss and never at the expense of a recorded CB.
 if(skin.countPressure||dev.upload.meshDemand){
  auto& counts=skin.vertexCounts;
  for(unsigned n=0;n<2&&!counts.empty();++n){
   auto oldest=counts.end();
   for(auto it=counts.begin();it!=counts.end();++it){
    const auto& row=it->second;
    if(dev.upload.clock-row.used<8||pins.sets.count(row.set)||pins.buffers.count(row.buffer.buffer))continue;
    if(oldest==counts.end()||row.used<oldest->second.used)oldest=it;
   }
   if(oldest==counts.end()||tintFreeDescriptorSets.load()(device,skin.pool,1,&oldest->second.set)!=VK_SUCCESS)break;
   releaseSkinBuffer(device,oldest->second.buffer);
   counts.erase(oldest);
  }
  skin.countPressure=false;
 }
 for(auto it=skin.retiredSets.begin();it!=skin.retiredSets.end();){
  if(pins.sets.count(*it)){++it;continue;}
  if(tintFreeDescriptorSets.load()(device,skin.pool,1,&*it)==VK_SUCCESS){--skin.allocated;it=skin.retiredSets.erase(it);}
  else{++it;}
 }
 for(auto it=skin.retiredUniforms.begin();it!=skin.retiredUniforms.end();){
  if(pins.sets.count(*it)||tintFreeDescriptorSets.load()(device,skin.pool,1,&*it)!=VK_SUCCESS){++it;continue;}
  it=skin.retiredUniforms.erase(it);
 }
 for(auto it=skin.retired.begin();it!=skin.retired.end();){
  if(pins.buffers.count(it->buffer)){++it;continue;}
  releaseSkinBuffer(device,*it);it=skin.retired.erase(it);
 }
 for(auto it=dev.clones.begin();it!=dev.clones.end();){
  const auto current=it++;
  if(!pins.sets.count(current->first)&&(!current->second.valid||dev.allocated>=tintSetLimit||dev.upload.clock-current->second.used>=120)){
   freeClone(device,dev,current);
  }
 }
 if(!dev.ownedSamplers.empty()&&dev.upload.clock%60==0){
  std::set<VkSampler> used;
  for(const auto& entry:dev.clamped){used.insert(entry.second);}
  for(const auto& entry:dev.clones){used.insert(entry.second.samplers.begin(),entry.second.samplers.end());}
  dev.ownedSamplers.erase(std::remove_if(dev.ownedSamplers.begin(),dev.ownedSamplers.end(),[&](auto sampler){
   if(used.count(sampler))return false;
   tintDestroySampler.load()(device,sampler,nullptr);return true;
  }),dev.ownedSamplers.end());
 }
 if(T().hotReload&&std::atomic_load(&T().activeSkins)->empty()&&pins.catalogs.empty()){
  if(skinBytes(skin)||skin.pool){
   releaseSkin(device,skin);static_cast<SkinAllocations&>(skin)=SkinAllocations{};
   skin.profiles.resize(sharedSkins.size());
   for(size_t i=0;i<sharedSkins.size();i++){skin.profiles[i].resourceVersion=sharedSkins[i].resourceVersion;}
  }
  dev.upload.meshDemand=0;
 }
}
void serviceCustomShaders(VkDevice device,TintDevice& dev){
 auto& programs=dev.shaders;
 if(programs.running.valid()){
  if(programs.running.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
  auto result=programs.running.get();
  const auto at=programs.cached.find(result.key);
  if(at!=programs.cached.end()&&(!at->second.source||at->second.source->alive.load(std::memory_order_acquire))){
   at->second.variant=std::move(result.variant);at->second.done=true;
  }else{
   customShader::release(device,shaderBuildApi(),result.variant);
   if(at!=programs.cached.end()){programs.cached.erase(at);}
  }
 }
 while(!programs.pending.empty()){
  auto request=std::move(programs.pending.front());programs.pending.pop_front();
  auto at=programs.cached.find(request.key);
  if(at==programs.cached.end())continue;
  auto source=at->second.source;
  if(source&&!source->alive.load(std::memory_order_acquire)){programs.cached.erase(at);continue;}
  auto api=shaderBuildApi();
  api.descriptorGuard=programs.descriptorGuard;api.features=programs.enabledFeatures;
  try{
   programs.running=std::async(std::launch::async,[device,physical=programs.physical,independent=programs.independentBlend,
                                               source=std::move(source),request=std::move(request),api]{
    if(request.compute){return ShaderPipelines::Result{request.key,customShader::createCompute(device,physical,*request.compute,api)};}
    if(!source){return ShaderPipelines::Result{request.key,customShader::createPresentGraphics(device,physical,request.shaders,api,*request.target)};}
    std::shared_lock<std::shared_mutex> safe(shaderObjects);
    auto variant=source->alive.load(std::memory_order_acquire)?
     customShader::create(device,physical,independent,*source,request.shaders,api,request.target.get()):
     customShader::Variant{{},"原始管线已释放"};
    return ShaderPipelines::Result{request.key,std::move(variant)};
   });
  }catch(const std::exception& ex){
   at->second.done=true;at->second.variant.reason=ex.what();
  }
  return;
 }
}
VkPipeline queueGraphicsPipeline(TintDevice& device,VkPipeline original,const std::shared_ptr<customShader::Graphics>& source,
                                 std::vector<customShader::ShaderPtr> stack,std::string& reason,
                                 ShaderPipelines::Cached*& selected,std::shared_ptr<const customShader::RenderTarget> target){
 auto& shaders=device.shaders;
 ShaderPipelines::Key key{original,{},target?std::optional(target->layout):std::nullopt};
 auto& versions=std::get<1>(key);
 versions.reserve(stack.size());
 for(const auto& shader:stack){
  versions.push_back(shader->version);
  if(original&&shader->vertex&&shader->vertex->positiveViewport&&!trackShaderViewports.load(std::memory_order_relaxed)){
   trackShaderViewports.store(true,std::memory_order_relaxed);
  }
 }
 if(auto cached=shaders.cached.find(key);cached!=shaders.cached.end()){
  if(cached->second.source!=source){reason="原始 Vulkan 管线正在更新";return {};}
  cached->second.used=device.upload.clock;
  if(cached->second.done){selected=&cached->second;reason=selected->variant.reason;return selected->variant.handle;}
  reason="兼容 Vulkan 管线正在后台准备";return {};
 }
 if(shaders.cached.size()>=ShaderPipelines::maxVariants){
  reason="兼容 Vulkan 管线缓存暂满";return {};
 }
 ShaderPipelines::Request request{key,std::move(stack),std::move(target)};
 shaders.cached.emplace(std::move(key),ShaderPipelines::Cached{source,{},device.upload.clock,false});
 shaders.pending.push_back(std::move(request));
 reason="兼容 Vulkan 管线正在后台准备";
 return {};
}
VkPipeline queueShaderPipeline(TintDevice& device,VkPipeline original,std::vector<customShader::ShaderPtr> stack,
                               std::string& reason,ShaderPipelines::Cached*& selected,
                               std::shared_ptr<const customShader::RenderTarget> target={}){
 const auto recipe=device.shaders.originals.find(original);
 if(recipe==device.shaders.originals.end()||!recipe->second->alive.load(std::memory_order_acquire)){
  reason="原始 Vulkan 管线布局或 RenderPass 无法安全重建";return {};
 }
 return queueGraphicsPipeline(device,original,recipe->second,std::move(stack),reason,selected,std::move(target));
}
template<class Resolve>
ShaderPipelines::Cached* queueComputePipeline(TintDevice& device,Resolve resolve,
                                              const std::vector<std::string>& stack,bool& boundedTextLayout,
                                              std::string& reason){
 customShader::StagePtr compute;
 uint64_t version=0;
 for(const auto& name:stack){
  const auto shader=resolve(name);
  if(!shader){reason="dispatch 找不到 CustomShader "+name;return nullptr;}
  if(shader->disabledStages&VK_SHADER_STAGE_COMPUTE_BIT){compute.reset();}
  if(shader->compute){compute=shader->compute;version=shader->version;boundedTextLayout=shader->boundedTextLayout;}
 }
 if(!compute){reason="dispatch 缺少启用的 CustomShader CS";return nullptr;}
 auto& shaders=device.shaders;
 ShaderPipelines::Key key{{},{version},std::nullopt};
 if(const auto at=shaders.cached.find(key);at!=shaders.cached.end()){
  auto& cached=at->second;cached.used=device.upload.clock;
  if(cached.done){reason=cached.variant.reason;return cached.variant.handle?&cached:nullptr;}
 }else{
  if(shaders.cached.size()>=ShaderPipelines::maxVariants){reason="Vulkan 管线缓存暂满";return nullptr;}
  shaders.pending.push_back({key,{},{},std::move(compute)});
  shaders.cached.emplace(std::move(key),ShaderPipelines::Cached{{},{},device.upload.clock,false});
 }
 reason="Compute 管线正在后台准备";
 return nullptr;
}
bool changesGraphicsPipeline(const customShader::Shader& shader){
 const auto& state=shader.state;
 return shader.vertex||shader.fragment||state.blendTouched||state.depthTouched||state.rasterTouched||state.topology;
}
template<class Resolve>
bool hasProceduralVertexStage(const std::vector<std::string>& stack,Resolve resolve){
 for(auto at=stack.rbegin();at!=stack.rend();++at){
  const auto shader=resolve(*at);
  if(!shader)return false;
  if(shader->vertex)return shader->vertex->bindings.input.empty();
  if(shader->disabledStages&VK_SHADER_STAGE_VERTEX_BIT)return false;
 }
 return false;
}
VkPipeline customPipeline(TintDevice& device,VkPipeline original,const TextureProgram::Original& program,
                          const std::vector<std::string>& stack,std::string& reason,ShaderPipelines::Cached*& selected,
                          const std::shared_ptr<const customShader::RenderTarget>& target={}){
 std::vector<customShader::ShaderPtr> shaders;shaders.reserve(stack.size());
 bool needsPipeline=false;
 VkShaderStageFlags disabled=0;
 for(const auto& section:stack){
  const auto& shader=program.customShaders.at(section);
  disabled|=shader->disabledStages;
  if(shader->vertex){disabled&=~VK_SHADER_STAGE_VERTEX_BIT;}
  if(shader->fragment){disabled&=~VK_SHADER_STAGE_FRAGMENT_BIT;}
  needsPipeline|=changesGraphicsPipeline(*shader);
  shaders.push_back(shader);
 }
 if(disabled&(VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT)){
  reason="图形 CustomShader 显式禁用了 VS 或 PS，当前绘制无法安全执行";return {};
 }
 return needsPipeline||target?queueShaderPipeline(device,original,std::move(shaders),reason,selected,target):original;
}
VkImageView skinImage(TextureUpload& u,unsigned id){
 if(id>=u.images.size()||u.overBudget.count(id))return {};
 if(auto view=u.images[id].view){
  if(auto at=u.residentViews.find(view);at!=u.residentViews.end()){at->second->used=u.clock;}
  return view;
 }
 u.warm.erase(id);
 if(id<sharedImages.size()&&!u.unavailable.count(id)&&
    (u.readVersion!=u.version||std::find(u.readingIds.begin(),u.readingIds.end(),id)==u.readingIds.end())){u.requested.insert(id);}
 return {};
}

// An optional command is intercepted only when its loader trampoline exists.
// Extension advertisement alone does not enable descriptor buffers or shader objects.
const char* unsupportedDescriptorState(const VkDeviceCreateInfo& create,uint32_t api){
 bool maintenance=false;
 for(uint32_t i=0;i<create.enabledExtensionCount;++i){
  const std::string_view ext=create.ppEnabledExtensionNames[i];
  if(ext=="VK_KHR_push_descriptor")return "VK_KHR_push_descriptor 的内联描述符无法用普通集合恢复";
#ifndef VK_EXT_descriptor_buffer
  if(ext=="VK_EXT_descriptor_buffer")return "编译头文件缺少 VK_EXT_descriptor_buffer";
#endif
#ifndef VK_EXT_shader_object
  if(ext=="VK_EXT_shader_object")return "编译头文件缺少 VK_EXT_shader_object";
#endif
  maintenance|=ext=="VK_KHR_maintenance6";
 }
 for(auto next=static_cast<const VkBaseInStructure*>(create.pNext);next;next=next->pNext){
#ifdef VK_VERSION_1_4
  if(next->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES&&
     reinterpret_cast<const VkPhysicalDeviceVulkan14Features*>(next)->pushDescriptor)
   return "Vulkan 1.4 pushDescriptor 内联描述符无法恢复";
#endif
#ifdef VK_EXT_descriptor_buffer
  if(next->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT&&
     reinterpret_cast<const VkPhysicalDeviceDescriptorBufferFeaturesEXT*>(next)->descriptorBuffer)
   return "VK_EXT_descriptor_buffer 的设备地址描述符无法恢复";
#endif
#ifdef VK_EXT_shader_object
  if(next->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_OBJECT_FEATURES_EXT&&
     reinterpret_cast<const VkPhysicalDeviceShaderObjectFeaturesEXT*>(next)->shaderObject)
   return "VK_EXT_shader_object 的独立阶段状态无法恢复";
#endif
 }
#ifdef VK_KHR_maintenance6
 if(maintenance&&!tintCmdBindDescriptorSets2KHR.load())return "加载器缺少 vkCmdBindDescriptorSets2KHR 跳板";
#else
 if(maintenance)return "编译头文件缺少 VK_KHR_maintenance6";
#endif
 if(api>=VK_API_VERSION_1_4){
#if defined(VK_VERSION_1_4) && defined(VK_KHR_maintenance6)
  if(!tintCmdBindDescriptorSets2.load())return "加载器缺少 vkCmdBindDescriptorSets2 跳板";
#else
  return "编译头文件无法校验 Vulkan 1.4 描述符特性";
#endif
 }
 return nullptr;
}
::VkResult uploadOnCreateDevice(VkPhysicalDevice p,const VkDeviceCreateInfo* c,const VkAllocationCallbacks* a,VkDevice* d){
 T().deviceCreates.fetch_add(1,std::memory_order_relaxed);
 const auto r=upCreateDevice.load()(p,c,a,d);
 if(r==VK_SUCCESS&&c&&d)tintObserve([&](auto& s){auto& device=s.devices[*d];auto& u=device.upload;
  device.shaders.physical=p;
  device.singleSkinQueue=c->queueCreateInfoCount==1&&c->pQueueCreateInfos&&
   c->pQueueCreateInfos[0].queueCount==1&&!c->pQueueCreateInfos[0].flags;
  device.trackedSkinHostAccess=gpuGetFenceStatus.load()&&gpuWaitForFences.load()&&gpuQueueWaitIdle.load()&&
   gpuDeviceWaitIdle.load()&&gpuGetEventStatus.load()&&gpuGetQueryPoolResults.load()&&gpuCmdWaitEvents.load()&&
   gpuFlushMappedMemoryRanges.load()&&gpuInvalidateMappedMemoryRanges.load();
  device.trackedBufferWriters=gpuCmdCopyQueryPoolResults.load()&&gpuCmdCopyImageToBuffer.load();
  device.shaders.independentBlend=c->pEnabledFeatures&&c->pEnabledFeatures->independentBlend;
  device.shaders.indirectFirstInstance=c->pEnabledFeatures&&c->pEnabledFeatures->drawIndirectFirstInstance;
  for(unsigned i=0;i<c->enabledExtensionCount;i++){
   const std::string_view ext=c->ppEnabledExtensionNames[i];
   if(ext.find("external_memory")!=std::string_view::npos||ext.find("external_fence")!=std::string_view::npos||
      ext.find("external_semaphore")!=std::string_view::npos||ext=="VK_ANDROID_external_memory_android_hardware_buffer"||
      ext=="VK_ANDROID_native_buffer"||ext=="VK_KHR_present_wait"||ext=="VK_KHR_present_wait2"||
      ext=="VK_EXT_swapchain_maintenance1"||ext=="VK_KHR_swapchain_maintenance1"||
      (ext=="VK_KHR_synchronization2"&&!gpuCmdWaitEvents2KHR.load())||
      (ext=="VK_KHR_timeline_semaphore"&&(!gpuWaitSemaphoresKHR.load()||!gpuGetSemaphoreCounterValueKHR.load()))){
    device.trackedSkinHostAccess=false;
   }
   if(ext=="VK_EXT_transform_feedback"){device.transformFeedback=true;}
   if(ext=="VK_EXT_conditional_rendering"){device.conditionalExtension=true;}
   if(ext=="VK_NV_fragment_shading_rate_enums"){device.shaders.alternateFragmentRate=true;}
   if(ext=="VK_AMD_buffer_marker"||ext=="VK_KHR_device_address_commands"||ext=="VK_NV_device_generated_commands"||
      ext=="VK_EXT_device_generated_commands"||ext=="VK_EXT_buffer_device_address"||
      ext=="VK_EXT_external_memory_host"||
      (ext=="VK_KHR_map_memory2"&&(!gpuMapMemory2KHR.load()||!gpuUnmapMemory2KHR.load()))||
      (ext=="VK_KHR_copy_commands2"&&(!gpuCmdCopyBuffer2KHR.load()||!gpuCmdCopyImageToBuffer2KHR.load()))){
    device.trackedBufferWriters=false;
   }
  }
  VkFormatProperties fmt{};upGetPhysicalDeviceFormatProperties.load()(p,VK_FORMAT_R8G8B8A8_SRGB,&fmt);
  constexpr auto required=VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
  if((fmt.optimalTilingFeatures&required)!=required)return;
  VkPhysicalDeviceProperties properties{};upGetPhysicalDeviceProperties.load()(p,&properties);
  device.skin.storageAlignment=properties.limits.minStorageBufferOffsetAlignment;
  device.shaders.storageLimit=properties.limits.maxStorageBufferRange;
  if(c->pEnabledFeatures)device.shaders.enabledFeatures=*c->pEnabledFeatures;
  std::copy_n(properties.limits.maxComputeWorkGroupCount,3,device.shaders.computeGroupLimit.begin());
  if(properties.apiVersion>=VK_API_VERSION_1_3&&(!gpuCmdCopyBuffer2.load()||!gpuCmdCopyImageToBuffer2.load())){
   device.trackedBufferWriters=false;
  }
  if((properties.apiVersion>=VK_API_VERSION_1_2&&(!gpuWaitSemaphores.load()||!gpuGetSemaphoreCounterValue.load()))||
     (properties.apiVersion>=VK_API_VERSION_1_3&&!gpuCmdWaitEvents2.load()))device.trackedSkinHostAccess=false;
  if(properties.apiVersion>=VK_API_VERSION_1_4&&(!gpuMapMemory2.load()||!gpuUnmapMemory2.load()))device.trackedBufferWriters=false;
  device.shaders.descriptorGuard=unsupportedDescriptorState(*c,properties.apiVersion);
  if(device.shaders.descriptorGuard){
   T().noteTextureEvent("vulkan-descriptor-guard",device.shaders.descriptorGuard);
  }
  u.maxTextureSide=properties.limits.maxImageDimension2D;
  bool bc=c->pEnabledFeatures&&c->pEnabledFeatures->textureCompressionBC;
  bool astc=c->pEnabledFeatures&&c->pEnabledFeatures->textureCompressionASTC_LDR;
  for(auto next=static_cast<const VkBaseInStructure*>(c->pNext);next;next=next->pNext){
   if(next->sType==VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO&&
      reinterpret_cast<const VkDeviceGroupDeviceCreateInfo*>(next)->physicalDeviceCount>1){device.singleSkinQueue=false;}
   if((next->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES&&
       reinterpret_cast<const VkPhysicalDeviceBufferDeviceAddressFeatures*>(next)->bufferDeviceAddress)||
      (next->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES&&
       reinterpret_cast<const VkPhysicalDeviceVulkan12Features*>(next)->bufferDeviceAddress))device.trackedBufferWriters=false;
   if(next->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2){
    const auto& features=reinterpret_cast<const VkPhysicalDeviceFeatures2*>(next)->features;
    bc=features.textureCompressionBC;
    astc=features.textureCompressionASTC_LDR;
    device.shaders.enabledFeatures=features;
    device.shaders.independentBlend=features.independentBlend;
    device.shaders.indirectFirstInstance=features.drawIndirectFirstInstance;
   }
  }
  auto formats=[&](ms::TextureStorage first,ms::TextureStorage last){
   constexpr auto sampled=required|VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
   for(unsigned f=unsigned(first);f<=unsigned(last);f++){
    for(bool linear:{false,true}){
     const auto format=uploadFormat(ms::TextureStorage(f),linear);
     upGetPhysicalDeviceFormatProperties.load()(p,format,&fmt);
     if((fmt.optimalTilingFeatures&sampled)==sampled){u.compressedFormats.insert(format);}
    }
   }
  };
  if(bc){formats(ms::TextureStorage::BC1,ms::TextureStorage::BC7);}
  if(astc){formats(ms::TextureStorage::Astc4x4,ms::TextureStorage::Astc6x6);}
  upGetPhysicalDeviceMemoryProperties.load()(p,&u.memory);
  uint32_t n=0;upGetPhysicalDeviceQueueFamilyProperties.load()(p,&n,nullptr);if(!n||n>128)return;
  std::vector<VkQueueFamilyProperties> props(n);upGetPhysicalDeviceQueueFamilyProperties.load()(p,&n,props.data());
  for(uint32_t i=0;i<c->queueCreateInfoCount;i++){
   const auto& q=c->pQueueCreateInfos[i];const uint32_t f=q.queueFamilyIndex;
   if(q.flags||q.queueCount!=1||f>=n||!(props[f].queueFlags&VK_QUEUE_GRAPHICS_BIT)||(T().skinnedModel&&!(props[f].queueFlags&VK_QUEUE_COMPUTE_BIT)))continue;
   unsigned same=0;for(uint32_t j=0;j<c->queueCreateInfoCount;j++)same+=c->pQueueCreateInfos[j].queueFamilyIndex==f;
   if(same==1)u.families.insert(f);
   if(same==1&&(props[f].queueFlags&VK_QUEUE_COMPUTE_BIT)){device.shaders.computeFamilies.insert(f);}
  }
 });
 return r;
}
::VkResult resourceOnAllocateMemory(VkDevice device,const VkMemoryAllocateInfo* info,
                                    const VkAllocationCallbacks* allocator,VkDeviceMemory* memory){
 const auto result=upAllocateMemory.load()(device,info,allocator,memory);
 if(result!=VK_SUCCESS||!info||!memory||!info->pNext)return result;
 const auto* next=static_cast<const VkBaseInStructure*>(info->pNext);
 if(next->sType!=VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO||next->pNext)return result;
 const auto& dedicated=*reinterpret_cast<const VkMemoryDedicatedAllocateInfo*>(next);
 if(!dedicated.buffer)return result;
 tintObserve([&](auto& state){
  const auto found=state.devices.find(device);
  if(found==state.devices.end()||!found->second.trackedBufferWriters)return;
  const auto& types=found->second.upload.memory;
  if(info->memoryTypeIndex<types.memoryTypeCount&&
     !(types.memoryTypes[info->memoryTypeIndex].propertyFlags&VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)){
   T().allocatedDedicatedBuffer(gpuHandle(*memory),gpuHandle(dedicated.buffer));
  }
 });
 return result;
}
void uploadQueue(VkDevice d,uint32_t family,uint32_t index,VkQueue* q){
 if(!index&&q&&*q)tintObserve([&](auto& s){auto it=s.devices.find(d);if(it!=s.devices.end()&&it->second.upload.families.count(family))s.queues[*q]={d,family};});
}
void uploadOnGetDeviceQueue(VkDevice d,uint32_t family,uint32_t index,VkQueue* q){upGetDeviceQueue.load()(d,family,index,q);uploadQueue(d,family,index,q);}
void uploadOnGetDeviceQueue2(VkDevice d,const VkDeviceQueueInfo2* i,VkQueue* q){upGetDeviceQueue2.load()(d,i,q);if(i&&!i->flags)uploadQueue(d,i->queueFamilyIndex,i->queueIndex,q);}
::VkResult uploadOnCreateCommandPool(VkDevice d,const VkCommandPoolCreateInfo* c,const VkAllocationCallbacks* a,VkCommandPool* pool){
 const auto r=upCreateCommandPool.load()(d,c,a,pool);
 if(r==VK_SUCCESS&&c&&pool)tintObserve([&](auto& s){
  auto& dev=s.devices[d];dev.families[*pool]=c->queueFamilyIndex;
  if(!(c->flags&VK_COMMAND_POOL_CREATE_PROTECTED_BIT)){dev.unprotectedPools.insert(*pool);}
  else{dev.unprotectedPools.erase(*pool);}
 });
 return r;
}
void serviceUploads(VkQueue queue){
 RenderPerf::Scope timing(T().perf,RenderPerf::Submit);
 std::shared_lock<std::shared_mutex> catalog(T().registryMutex);
 T().queueSubmits.fetch_add(1,std::memory_order_relaxed);
 // The application already serializes this queue. On its sole graphics queue, the copy/barrier submission
 // orders all later draws for this family. Retire staging only after our fence signals, without blocking.
 tintObserve([&](auto& s){auto q=s.queues.find(queue);if(q==s.queues.end())return;
  auto [d,family]=q->second;auto it=s.devices.find(d);if(it==s.devices.end())return;auto& u=it->second.upload;
  const bool sharedBackend=T().allSkins||T().renderTextures;
  if(sharedBackend&&!T().routesReady.load(std::memory_order_acquire))return;
  if(!u.attempted){
   u.attempted=true;
   if(T().hotReload||!T().skinnedModel||prepareSkinBuffers(d,it->second)||!texturePrograms.empty()){
    if(sharedBackend){
     u.images.resize(sharedImages.size());u.usedFamily=family;u.queued=true;
     synchronizeCatalog(it->second);
    }
    else{stageSkinImages(d,queue,family,u,{{paimonPixels[0],false},{paimonPixels[1],false}},maxResidentSkinTextures);}
   }
   if(u.queued){T().textureUpload.store(1,std::memory_order_relaxed);}
   else{releaseUpload(d,u);if(T().skinnedModel)releaseSkin(d,it->second.skin);T().textureUpload.store(-1,std::memory_order_relaxed);}
  }
  if(!u.queued||u.usedFamily!=family)return;
  if(it->second.shaders.running.valid()||!it->second.shaders.pending.empty()){serviceCustomShaders(d,it->second);}
  if(u.fence&&upGetFenceStatus.load()(d,u.fence)==VK_SUCCESS){releaseUploadStaging(d,u);}
  if(sharedBackend){
   synchronizeCatalog(it->second);
   ++u.clock;
   refreshWarmSelection(it->second);
   const auto [seen,textured]=T().takeIndexUploads();
   const auto& skin=it->second.skin;
   const bool pressure=u.meshDemand||it->second.allocated>=tintSetLimit||skin.allocated>=maxSkinSets;
   const bool maintenance=u.clock%60==0||pressure;
   const auto staged=std::atomic_load(&stagedCatalog);
   const bool staging=staged!=it->second.preparingCatalog||(staged&&!staged->gpuPrepared.load(std::memory_order_acquire));
   if(!maintenance&&!staging&&it->second.measuredGeometryRevision==geometryRevision&&
      seen.empty()&&textured.empty()&&it->second.skinPreload.empty()&&it->second.warmIniBuffers.empty()&&
      it->second.pendingTexelViews.empty()&&
      it->second.shaders.parameterImageRequests.empty()&&
      it->second.shaders.parameterSnapshotRequests.empty()&&
      !it->second.compositionRequested&&
      std::none_of(it->second.temporaryGroups.begin(),it->second.temporaryGroups.end(),
                   [](const auto& entry){return entry.second.queued;})&&
      it->second.temporaryRequests.empty()&&it->second.temporaryBufferRequests.empty()&&it->second.resumeRequests.empty()&&
      it->second.outputFramebufferRequests.empty()&&
      u.requested.empty()&&u.warm.empty()&&
      !u.reading.valid()&&u.readingIds.empty())return;
   auto& dev=it->second;
   if(maintenance){retirePresentCommands(d,dev);}
   if(dev.cachedPinsRevision!=commandPinsRevision){
    CommandPins pins;
    const auto retain=[&](const TintCmd& command){
     pins.sets.insert(command.gpuSets.begin(),command.gpuSets.end());
     pins.buffers.insert(command.gpuBuffers.begin(),command.gpuBuffers.end());
     pins.catalogs.insert(command.skinCatalogs.begin(),command.skinCatalogs.end());
     pins.pipelines.insert(command.gpuPipelines.begin(),command.gpuPipelines.end());
    };
    for(const auto& entry:s.commands){
     if(entry.second.first==d){retain(entry.second.second);}
    }
    for(const auto& swap:dev.presentImages)for(const auto& entry:swap.second){
     if(entry.second.pending){retain(entry.second.state);}
    }
    dev.cachedPins=std::move(pins);dev.cachedPinsRevision=commandPinsRevision;
   }
   const auto& pins=dev.cachedPins;
   if(maintenance||staging){collectGpuResources(d,it->second,pins);}
   if(maintenance){
    collectTemporaryImages(d,dev,false);collectTemporaryBuffers(d,dev,pins,false);collectResumedPasses(d,dev);
    for(auto it=dev.temporaryGroups.begin();it!=dev.temporaryGroups.end();){
     if(!it->second.queued&&u.clock-it->second.lastUse>=300){it=dev.temporaryGroups.erase(it);}
     else{++it;}
    }
    collectParameterImages(d,dev);
    collectCompositionUniforms(d,dev);
   }
   serviceResumedPasses(d,dev);
   serviceParameterImage(d,queue,family,dev);
   const bool warmingPresent=std::any_of(u.presentWarm.begin(),u.presentWarm.end(),[&](auto id){
    return !u.images[id].view&&!u.unavailable.count(id);
   });
   if(warmingPresent){
    const auto used=skinBytes(dev)+dev.temporaryImageBytes;
    const auto free=used<gpuBudget?gpuBudget-used:0;
    serviceSkinImages(d,queue,family,dev,pins,std::min(maxResidentSkinTextures,free>u.meshDemand?free-u.meshDemand:0));
   }
   serviceTemporaryBuffers(d,queue,family,dev,pins);
   serviceCompositionUniform(d,dev);
   serviceTemporaryImages(d,queue,family,dev,pins);
   if(staging){serviceStagedCatalog(d,it->second);}
   if(!staging){prepareIniBuffer(d,dev,dev.warmIniBuffers);}
   prepareTexelView(d,dev);
   const auto interested=selectedProfiles(seen,*std::atomic_load(&T().activeSkins));
   if(!interested.empty()){
    for(unsigned profile:interested){
     if(sharedSkins[profile].animated){it->second.skinPreload.insert(profile);}
     else{ensureSkinInputs(d,it->second,profile);}
    }
    requestSkinImages(it->second,interested);
   }
   if(!it->second.skinPreload.empty()){
    const auto next=it->second.skinPreload.begin();
    ensureSkinInputs(d,it->second,*next,false);
    it->second.skinPreload.erase(next);
   }
   const auto mesh=skinBytes(it->second);
   const auto used=mesh+dev.temporaryImageBytes;
   const auto free=used<gpuBudget?gpuBudget-used:0;
   if(std::min(maxResidentSkinTextures,free)!=it->second.textureLimit){
    it->second.warmDirty=true;refreshWarmSelection(it->second);
   }
   const auto limit=std::min(maxResidentSkinTextures,free>u.meshDemand?free-u.meshDemand:0);
   evictImages(d,it->second,pins,0,limit,u.clock%60==0);
   for(unsigned profile:selectedProfiles(textured,*std::atomic_load(&T().activeRenderMods))){
    if(!it->second.oversizedTextures.count(profile)){for(auto id:selectedRenderImages(profile)){skinImage(u,id);}}
   }
   if(!warmingPresent){serviceSkinImages(d,queue,family,it->second,pins,limit);}
   T().gpuTextureBytes.store(u.imageBytes+dev.temporaryImageBytes,std::memory_order_relaxed);
   T().gpuGeometryBytes.store(mesh,std::memory_order_relaxed);
   T().gpuDescriptorSets.store(it->second.allocated+it->second.skin.allocated,std::memory_order_relaxed);
  }
 });
}
bool matchingSkinOrigin(const SkinNeed& need,const SkinSource& source){
 const auto sameInput=[](const ms::vkcap::SkinInputIdentity& expected,const ms::vkcap::SkinInputIdentity& actual){
  if(!expected.generation||expected.generation!=actual.generation||expected.bytes!=actual.bytes||expected.offset!=actual.offset)return false;
  return expected.hash&&actual.hash?expected.hash==actual.hash:expected.revision==actual.revision;
 };
 return source.outputIdentity.generation==need.range.generation&&source.outputIdentity.bytes==need.range.size&&
  source.outputIdentity.offset==need.range.offset&&source.rest==need.rest&&source.weights==need.blend&&
  source.vertices==need.vertices&&source.bones==need.bones&&
  sameInput(need.restIdentity,source.restIdentity)&&sameInput(need.blendIdentity,source.blendIdentity);
}
struct SkinSubmitCommand {VkCommandBuffer command;bool supported=true,waitsForHost=false;};
uint64_t submittedSkinRevision(const TintState& state,const TintDevice& dev,VkQueue queue,const SkinNeed& need,
                               const std::vector<SkinSubmitCommand>& batch,size_t before,bool allowMapped,ms::vkcap::SkinOrder& failure){
 using Order=ms::vkcap::SkinOrder;
 const bool hostMapped=T().skinHostMapped(need.range);
 if(hostMapped&&!allowMapped){failure=Order::HostAccess;return 0;}
 for(size_t j=before;j>0;--j){
  const auto& earlier=batch[j-1];
  const auto recorded=state.commands.find(earlier.command);
  if(!earlier.supported||recorded==state.commands.end()){failure=Order::SubmitContext;return 0;}
  if(hostMapped&&(earlier.waitsForHost||recorded->second.second.waitsForHost)){failure=Order::HostAccess;return 0;}
  const auto writer=T().skinRecordedWrite(gpuHandle(earlier.command),need.range);
  if(!writer)continue;
  const auto& cmd=recorded->second.second;
  const auto source=cmd.skinSources.find(need.key.first);
  const auto result=cmd.sharedProduced.find(need.key);
  if(source==cmd.skinSources.end()||!writer->revision||!(*writer==source->second.outputIdentity)){
   failure=Order::Overwritten;return 0;
  }
  if(result==cmd.sharedProduced.end()){failure=Order::MissingWriter;return 0;}
  if(!matchingSkinOrigin(need,source->second)||result->second.revision!=source->second.revision||result->second.vertex!=need.vertex){
   failure=Order::Identity;return 0;
  }
  if(!result->second.coverage.covers(need.required)){failure=Order::Coverage;return 0;}
  return result->second.revision;
 }
 const auto committed=dev.skin.submittedOutputs.find(need.key);
 const auto source=dev.skin.seenOutputs.find(need.key.first);
 if(committed==dev.skin.submittedOutputs.end()||source==dev.skin.seenOutputs.end()){failure=Order::MissingWriter;return 0;}
 const auto& proof=committed->second;
 // A host write overlapping an in-flight GPU write requires completion and an ordered handoff.
 // Successful host completion calls invalidate this proof. The consumer also excludes GPU waits on the host.
 if(proof.queue!=queue){failure=Order::SubmitContext;return 0;}
 if(hostMapped&&(!proof.hostEpoch||proof.hostEpoch!=T().skinHostEpoch.load(std::memory_order_acquire))){
  failure=Order::HostAccess;return 0;
 }
 if(proof.execution!=T().skinCommittedWrite(need.range,source->second.outputIdentity.revision,allowMapped)){
  failure=Order::Overwritten;return 0;
 }
 if(proof.output.vertex!=need.vertex||proof.output.revision!=source->second.revision||!matchingSkinOrigin(need,source->second)){
  failure=Order::Identity;return 0;
 }
 if(!proof.output.coverage.covers(need.required)){failure=Order::Coverage;return 0;}
 return proof.output.revision;
}
void applySkinGate(const SkinGatePage& page,SkinGate& gate,bool replacement){
 auto* bytes=static_cast<uint8_t*>(page.mapped);
 if(gate.layers&&gate.replacement!=replacement){
  for(const auto& vote:*gate.layers)if(vote&&vote->armed){
   if(replacement){++vote->enabled;}else if(vote->enabled){--vote->enabled;}
   const uint32_t count=vote->enabled?1:0;
   std::memcpy(bytes+vote->first*sizeof(VkDrawIndexedIndirectCommand)+offsetof(VkDrawIndirectCommand,instanceCount),&count,4);
  }
 }
 gate.replacement=replacement;
 for(size_t i=0;i<gate.instances.size();++i){
  const uint32_t instances=(i!=0)==replacement?gate.instances[i]:0;
  std::memcpy(bytes+(gate.first+i)*sizeof(VkDrawIndexedIndirectCommand)+offsetof(VkDrawIndexedIndirectCommand,instanceCount),
              &instances,sizeof(instances));
 }
}
void restoreSkinGate(VkCommandBuffer command){
 if(!activeSkinGateRecordings.load(std::memory_order_relaxed))return;
 tintObserve([&](auto& state){
  const auto found=state.commands.find(command);
  if(found==state.commands.end())return;
  const auto& recording=found->second.second.skinGates;
  if(!recording||recording->submitted)return;
  for(auto& gate:recording->gates)applySkinGate(*recording->page,gate,false);
 });
}
void resolveSkinSubmission(VkQueue queue,const std::vector<SkinSubmitCommand>& batch){
 std::shared_lock<std::shared_mutex> catalog(T().registryMutex);
 tintObserve([&](auto& state){
  const auto target=state.queues.find(queue);
  for(size_t i=0;i<batch.size();++i){
   const auto found=state.commands.find(batch[i].command);
   if(found==state.commands.end())continue;
   auto& recording=found->second.second.skinGates;
   if(!recording||recording->submitted)continue;
   auto& dev=state.devices.at(found->second.first);
   const bool supported=batch[i].supported&&dev.singleSkinQueue&&target!=state.queues.end()&&
    target->second.first==found->second.first&&target->second.second==dev.upload.usedFamily&&
    recording->catalog==T().skinVersion;
   const bool mapped=dev.trackedSkinHostAccess&&!batch[i].waitsForHost&&!found->second.second.waitsForHost;
   for(auto& gate:recording->gates){
    gate.failure=ms::vkcap::SkinOrder::SubmitContext;
    const bool valid=supported&&T().skinActive(gate.profile)&&std::all_of(gate.needs.begin(),gate.needs.end(),[&](const auto& need){
     const auto revision=submittedSkinRevision(state,dev,queue,need,batch,i,mapped,gate.failure);
     if(!revision&&gate.failure==ms::vkcap::SkinOrder::MissingWriter&&need.key.first!=gate.current){
      gate.failure=ms::vkcap::SkinOrder::Previous;
     }
     if(need.key.first==gate.current){gate.revision=revision;}
     return revision!=0;
    });
    applySkinGate(*recording->page,gate,valid);
   }
  }
 });
}
void resolveSkinSubmit2(VkQueue queue,uint32_t n,const VkSubmitInfo2* p){
 if(!activeSkinGateRecordings.load(std::memory_order_relaxed))return;
 std::vector<SkinSubmitCommand> batch;
 for(uint32_t i=0;p&&i<n;i++)for(uint32_t j=0;j<p[i].commandBufferInfoCount;j++){
  const auto& info=p[i].pCommandBufferInfos[j];
  batch.push_back({info.commandBuffer,!p[i].flags&&info.deviceMask<=1,p[i].waitSemaphoreInfoCount!=0});
 }
 resolveSkinSubmission(queue,batch);
}
bool supportedSkinSubmit(const VkSubmitInfo& submit){
 for(auto* next=static_cast<const VkBaseInStructure*>(submit.pNext);next;next=next->pNext){
  if(next->sType==VK_STRUCTURE_TYPE_PROTECTED_SUBMIT_INFO&&
     reinterpret_cast<const VkProtectedSubmitInfo*>(next)->protectedSubmit)return false;
  if(next->sType==VK_STRUCTURE_TYPE_DEVICE_GROUP_SUBMIT_INFO){
   const auto& group=*reinterpret_cast<const VkDeviceGroupSubmitInfo*>(next);
   for(uint32_t i=0;i<group.commandBufferCount;++i){if(group.pCommandBufferDeviceMasks[i]!=1)return false;}
  }
 }
 return true;
}
bool skinTimelineWait(const VkSubmitInfo& submit){
 if(!submit.waitSemaphoreCount)return false;
 for(auto* next=static_cast<const VkBaseInStructure*>(submit.pNext);next;next=next->pNext){
  if(next->sType==VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO)return true;
 }
 return false;
}
void noteSkinHostWait(VkCommandBuffer command){
 tintObserve([&](auto& state){
  auto found=state.commands.find(command);
  if(found!=state.commands.end()){found->second.second.waitsForHost=true;}
 });
}
template<auto& Call,class... Args>void skinWaitEvents(VkCommandBuffer command,Args... args){
 noteSkinHostWait(command);
 Call.load()(command,args...);
}
template<auto& Call,class... Args>::VkResult skinHostAccess(Args... args){
 const auto result=Call.load()(args...);
 if(result==VK_SUCCESS||std::is_same_v<decltype(Call),decltype((gpuGetQueryPoolResults))>){
  T().skinHostEpoch.fetch_add(1,std::memory_order_release);
 }
 return result;
}
uint64_t skinSubmitHostEpoch(uint32_t n,const VkSubmitInfo2* p){
 for(uint32_t i=0;p&&i<n;++i){
  if(p[i].waitSemaphoreInfoCount){return 1+T().skinHostEpoch.fetch_add(1,std::memory_order_acq_rel);}
 }
 return T().skinHostEpoch.load(std::memory_order_acquire);
}
::VkResult uploadOnQueueSubmit(VkQueue queue,uint32_t n,const VkSubmitInfo* p,VkFence fence){
 serviceUploads(queue);
 for(uint32_t i=0;p&&i<n;++i){
  if(skinTimelineWait(p[i])){T().skinHostEpoch.fetch_add(1,std::memory_order_release);break;}
 }
 if(activeSkinGateRecordings.load(std::memory_order_relaxed)){
  std::vector<SkinSubmitCommand> batch;
  for(uint32_t i=0;p&&i<n;i++){
   const bool supported=supportedSkinSubmit(p[i]);
   const bool hostWait=skinTimelineWait(p[i]);
   for(uint32_t j=0;j<p[i].commandBufferCount;j++)batch.push_back({p[i].pCommandBuffers[j],supported,hostWait});
  }
  resolveSkinSubmission(queue,batch);
 }
 const auto epoch=T().skinHostEpoch.load(std::memory_order_acquire);
 const auto result=upQueueSubmit.load()(queue,n,p,fence);
 for(uint32_t i=0;p&&i<n;i++){
  const bool supported=supportedSkinSubmit(p[i]);
  for(uint32_t j=0;j<p[i].commandBufferCount;j++){
   if(result==VK_SUCCESS){submittedCommand(queue,p[i].pCommandBuffers[j],supported,epoch);}
   else{restoreSkinGate(p[i].pCommandBuffers[j]);}
  }
 }
 return result;
}
void submitPublicResources(VkQueue queue,VkCommandBuffer command,uint64_t serial);
std::atomic<uint64_t> publicSubmitSerial{0};
void submittedCommand(VkQueue queue,VkCommandBuffer command,bool supported,uint64_t hostEpoch){
 if(T().gpuBuffersEnabled()){T().submitted(gpuHandle(command));}
 if(livePublicRecordings.load(std::memory_order_relaxed)){
  submitPublicResources(queue,command,publicSubmitSerial.fetch_add(1,std::memory_order_relaxed)+1);
 }
 if(T().skinnedModel)tintObserve([&](auto& s){auto q=s.queues.find(queue);if(q==s.queues.end())return;
  auto& dev=s.devices.at(q->second.first);if(!dev.upload.queued||dev.upload.usedFamily!=q->second.second)return;
  auto it=s.commands.find(command);if(it==s.commands.end()||it->second.first!=q->second.first)return;
  if(it->second.second.waitsForHost){T().skinHostEpoch.fetch_add(1,std::memory_order_release);}
  for(auto b:it->second.second.skinProduced){auto o=dev.skin.output.find(b);if(o!=dev.skin.output.end())o->second.queued=true;}
  for(const auto& [buffer,source]:it->second.second.skinSources){
   if(dev.skin.seenOutputs.size()<4096||dev.skin.seenOutputs.count(buffer)){
    dev.skin.seenOutputs.insert_or_assign(buffer,source);
   }
  }
  for(const auto& [key,output]:it->second.second.sharedProduced){
   if(auto entry=dev.skin.sharedOutput.find(key);entry!=dev.skin.sharedOutput.end()&&entry->second.revision==output.revision){
    entry->second.queued=true;
   }
   const auto source=it->second.second.skinSources.find(key.first);
   if(source==it->second.second.skinSources.end()||source->second.revision!=output.revision)continue;
   const auto& identity=source->second.outputIdentity;
   const ms::vkcap::ResourceBinding range{ms::vkcap::ResourceKind::Vertex,gpuHandle(key.first),identity.offset,identity.bytes,identity.generation};
   const auto execution=T().skinCommittedWrite(range,identity.revision,dev.trackedSkinHostAccess);
   if(supported&&execution&&(dev.skin.submittedOutputs.size()<8192||dev.skin.submittedOutputs.count(key))){
    dev.skin.submittedOutputs.insert_or_assign(key,SkinSubmission{output,queue,execution,hostEpoch});
   }
  }
  if(auto& recording=it->second.second.skinGates;recording&&!recording->submitted){
   recording->submitted=true;
   for(const auto& gate:recording->gates){
    if(gate.replacement){
     T().skinCrossDraws.fetch_add(1,std::memory_order_relaxed);
     T().sharedDraws.fetch_add(1,std::memory_order_relaxed);
     if(gate.use.mesh&&gate.revision){mergeSkinUse(dev.submittedSkinUses,{gate.revision,gate.meshVersion},gate.use);}
     if(gate.textures&2)T().lightMapDraws.fetch_add(1,std::memory_order_relaxed);
     if(gate.textures&4)T().normalMapDraws.fetch_add(1,std::memory_order_relaxed);
     std::shared_lock<std::shared_mutex> lock(T().registryMutex,std::try_to_lock);
     if(lock.owns_lock()&&recording->catalog==T().skinVersion&&gate.profile<T().profileDraws.size()){
      T().profileDraws[gate.profile].fetch_add(1,std::memory_order_relaxed);
      T().noteSkinTime(gate.profile,ms::vkcap::SkinPhase::Pose);
      T().noteSkinTime(gate.profile,ms::vkcap::SkinPhase::FirstDraw);
     }
    }else{T().noteSkinOrder(gate.failure);}
   }
  }
  if(!it->second.second.skinUses.empty()){mergeSkinUses(dev.submittedSkinUses,it->second.second.skinUses);}
 });
}

void captureAttachmentImage(VkDevice device,VkImage image,const VkImageCreateInfo& info){
 tintObserve([&](auto& s){s.devices[device].targets.image(image,info);});
}
::VkResult tintOnCreateImageView(VkDevice d,const VkImageViewCreateInfo* p,const VkAllocationCallbacks* a,VkImageView* out){
 const auto result=tintCreateImageView.load()(d,p,a,out);
 const bool texture2D=p&&p->viewType==VK_IMAGE_VIEW_TYPE_2D&&p->subresourceRange.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT;
 if(result==VK_SUCCESS&&T().gpuEnabled()&&p&&out){
  T().imageView(gpuHandle(*out),gpuHandle(p->image),p->subresourceRange.baseMipLevel,p->subresourceRange.baseArrayLayer,texture2D);
 }
 if(result==VK_SUCCESS&&p&&out)tintObserve([&](auto& s){auto& dev=s.devices[d];dev.images.erase(*out);
  dev.targets.view(*out,*p);
  if(T().renderTextures){
   if(texture2D){dev.sampledFormats.insert_or_assign(*out,p->format);}
   if(const auto shape=T().sampledShape(gpuHandle(*out))){dev.sampledShapes.insert_or_assign(*out,*shape);}
  }
  const bool fmt=T().allSkins?(p->format==VK_FORMAT_R8G8B8A8_SRGB||(p->format>=VK_FORMAT_ASTC_4x4_SRGB_BLOCK&&p->format<=VK_FORMAT_ASTC_12x12_SRGB_BLOCK&&(int(p->format)-int(VK_FORMAT_ASTC_4x4_SRGB_BLOCK))%2==0)):p->format==VK_FORMAT_ASTC_6x6_SRGB_BLOCK;
  if(!p->pNext&&!p->flags&&fmt&&p->viewType==VK_IMAGE_VIEW_TYPE_2D&&p->subresourceRange.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT&&p->subresourceRange.layerCount==1)
   dev.images.emplace(*out,TintImg{*p,++dev.generation,{}});
 });
 return result;
}
void tintOnDestroyImageView(VkDevice d,VkImageView v,const VkAllocationCallbacks* a){
 if(T().gpuEnabled())T().viewDestroyed(gpuHandle(v));
 tintObserve([&](auto& s){auto& dev=s.devices[d];dev.images.erase(v);dev.sampledFormats.erase(v);dev.sampledShapes.erase(v);
  forgetOutputFramebuffers(d,dev,[&](const auto& key){
   const auto& views=std::get<3>(key);
   return std::any_of(views.begin(),views.end(),[&](const auto& attachment){return attachment.first==v;});
  });
  dev.targets.views.erase(v);
  for(auto& entry:dev.clones){
   const auto& views=entry.second.views;
   if(std::find(views.begin(),views.end(),v)!=views.end()){entry.second.valid=false;}
  }
 });tintDestroyImageView.load()(d,v,a);
}
void tintOnDestroyImage(VkDevice d,VkImage image,const VkAllocationCallbacks* a){
 if(T().gpuEnabled())T().imageDestroyed(gpuHandle(image));
 tintObserve([&](auto& s){auto& dev=s.devices[d];
  forgetOutputFramebuffers(d,dev,[&](const auto& key){
   const auto& views=std::get<3>(key);
   return std::any_of(views.begin(),views.end(),[&](const auto& attachment){
    const auto view=dev.targets.views.find(attachment.first);return view!=dev.targets.views.end()&&view->second.image==image;
   });
  });
  dev.targets.images.erase(image);
  for(auto i=dev.images.begin();i!=dev.images.end();)if(i->second.info.image==image)i=dev.images.erase(i);else ++i;
  for(auto i=dev.ownedViews.begin();i!=dev.ownedViews.end();)if(i->first==image){tintDestroyImageView.load()(d,i->second,nullptr);i=dev.ownedViews.erase(i);}else ++i;
 });tintDestroyImage.load()(d,image,a);
}
::VkResult tintOnCreateDescriptorSetLayout(VkDevice d,const VkDescriptorSetLayoutCreateInfo* p,const VkAllocationCallbacks* a,VkDescriptorSetLayout* out){
 auto r=tintCreateDescriptorSetLayout.load()(d,p,a,out);
 if(r==VK_SUCCESS&&T().gpuEnabled()&&p&&out){
  std::vector<std::pair<unsigned,unsigned>> offsets;
  std::map<unsigned,unsigned> counts,storage;
  // A push or device-address layout has no ordinary descriptor set identity.
  // Do not publish dynamic offsets or writable ranges from such a layout.
  bool complete=!(p->flags&VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR),opaqueStorage=false;
#ifdef VK_EXT_descriptor_buffer
  complete=complete&&!(p->flags&VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT);
#endif
  for(uint32_t i=0;p->pBindings&&i<p->bindingCount;i++){
   const auto& b=p->pBindings[i];
   counts[b.binding]=b.descriptorCount;
   if(b.descriptorType==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER||b.descriptorType==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC){
    storage[b.binding]=b.descriptorCount;
    opaqueStorage|=b.descriptorCount>256||bool(p->flags&VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT);
   }
   opaqueStorage|=b.descriptorType==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER||b.descriptorType==VK_DESCRIPTOR_TYPE_MUTABLE_EXT;
   if(b.descriptorType!=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC&&b.descriptorType!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC)continue;
   if(b.descriptorCount>256-offsets.size()){complete=false;break;}
   for(uint32_t j=0;j<b.descriptorCount;j++)offsets.emplace_back(b.binding,j);
  }
  if(complete)T().descriptorLayout(gpuHandle(*out),std::move(offsets),std::move(counts),std::move(storage),opaqueStorage);
  else T().descriptorLayoutDestroyed(gpuHandle(*out));
 }
 if(r==VK_SUCCESS&&p&&out)tintObserve([&](auto& s){auto& dev=s.devices[d];auto& l=dev.layouts;auto shape=tintShape(*p);
  if(T().renderTextures||T().allSkins){
   auto& captured=dev.shaders.setLayouts;
   if(const auto old=captured.find(*out);old!=captured.end()){
    old->second->alive.store(false,std::memory_order_release);captured.erase(old);
   }
   if(!p->flags&&!p->pNext&&p->bindingCount<=128&&captured.size()<4096&&(!p->bindingCount||p->pBindings)){
    auto info=std::make_shared<customShader::SetLayout>();info->handle=*out;
    if(p->bindingCount){info->bindings.assign(p->pBindings,p->pBindings+p->bindingCount);}
    std::sort(info->bindings.begin(),info->bindings.end(),[](const auto& a,const auto& b){return a.binding<b.binding;});
    captured.emplace(*out,std::move(info));
   }
  }
  if(!shape&&T().renderTextures){shape=mixedShape(dev,*p);}
  if(!shape&&T().skinnedModel)shape=skinShape(*p);if(shape)l[*out]=shape;else l.erase(*out);});
 return r;
}
void tintOnDestroyDescriptorSetLayout(VkDevice d,VkDescriptorSetLayout layout,const VkAllocationCallbacks* a){
 if(T().gpuEnabled())T().descriptorLayoutDestroyed(gpuHandle(layout));
 std::unique_lock<std::shared_mutex> lifetime(shaderObjects);
 tintObserve([&](auto& s){
  auto& dev=s.devices[d];dev.layouts.erase(layout);
  auto& sets=dev.shaders.setLayouts;
  if(const auto at=sets.find(layout);at!=sets.end()){
   at->second->alive.store(false,std::memory_order_release);sets.erase(at);
  }
 });
 tintDestroyDescriptorSetLayout.load()(d,layout,a);
}
::VkResult tintOnCreatePipelineLayout(VkDevice d,const VkPipelineLayoutCreateInfo* p,const VkAllocationCallbacks* a,VkPipelineLayout* out){
 auto r=tintCreatePipelineLayout.load()(d,p,a,out);
 if(r==VK_SUCCESS&&p&&out)tintObserve([&](auto& s){auto& dev=s.devices[d];dev.pipelineLayouts.erase(*out);dev.skin.layouts.erase(*out);
  auto& captured=dev.shaders.layouts;captured.erase(*out);
  if((T().renderTextures||T().allSkins)&&!p->flags&&!p->pNext&&p->setLayoutCount<8&&p->pushConstantRangeCount<=8&&
     (!p->setLayoutCount||p->pSetLayouts)&&(!p->pushConstantRangeCount||p->pPushConstantRanges)&&captured.size()<4096){
   auto info=std::make_shared<customShader::PipelineLayout>();
   for(unsigned i=0;i<p->setLayoutCount;i++){
    const auto at=dev.shaders.setLayouts.find(p->pSetLayouts[i]);
    if(at==dev.shaders.setLayouts.end())break;
    info->sets.push_back(at->second);
   }
   if(info->sets.size()==p->setLayoutCount){
    if(p->pushConstantRangeCount){info->push.assign(p->pPushConstantRanges,p->pPushConstantRanges+p->pushConstantRangeCount);}
    captured.emplace(*out,std::move(info));
   }
  }
  if(!p->flags&&!p->pNext&&p->setLayoutCount&&p->pSetLayouts){
   auto i=dev.layouts.find(p->pSetLayouts[0]);
   if(i!=dev.layouts.end()&&i->second==skinStorage&&p->setLayoutCount==2&&!p->pushConstantRangeCount){
    auto j=dev.layouts.find(p->pSetLayouts[1]);if(j!=dev.layouts.end()&&j->second==skinUniform)dev.skin.layouts.insert(*out);
   }
   TintDevice::Layout layout;
   for(uint32_t set=0;set<std::min(p->setLayoutCount,8u);set++){
    auto found=dev.layouts.find(p->pSetLayouts[set]);
    if(found!=dev.layouts.end()&&found->second<skinStorage){layout.sets[set]=found->second;}
   }
   layout.shape=layout.sets[0];
   if(layout.shape||(T().renderTextures&&std::any_of(layout.sets.begin(),layout.sets.end(),[](auto shape){return shape!=0;}))){
    dev.pipelineLayouts[*out]=layout;
   }
  }});
 return r;
}
::VkResult tintOnCreateSampler(VkDevice d,const VkSamplerCreateInfo* p,const VkAllocationCallbacks* a,VkSampler* out){
 const auto result=tintCreateSampler.load()(d,p,a,out);
 if(result==VK_SUCCESS&&T().renderTextures&&p&&out&&!p->pNext&&!p->flags){
  tintObserve([&](auto& s){s.devices[d].samplers[*out]=*p;});
 }
 return result;
}
void tintOnDestroySampler(VkDevice d,VkSampler sampler,const VkAllocationCallbacks* a){
 if(T().renderTextures){tintObserve([&](auto& s){auto at=s.devices.find(d);if(at!=s.devices.end()){
  at->second.samplers.erase(sampler);at->second.clamped.erase(sampler);
 }});}
 tintDestroySampler.load()(d,sampler,a);
}
void tintOnDestroyPipelineLayout(VkDevice d,VkPipelineLayout layout,const VkAllocationCallbacks* a){
 std::unique_lock<std::shared_mutex> lifetime(shaderObjects);
 tintObserve([&](auto& s){auto& dev=s.devices[d];dev.pipelineLayouts.erase(layout);
  dev.shaders.layouts.erase(layout);
  for(auto i=dev.shaders.originals.begin();i!=dev.shaders.originals.end();){
   if(i->second->state.layout!=layout){++i;continue;}
   i->second->alive.store(false,std::memory_order_release);i=dev.shaders.originals.erase(i);
  }
  for(auto i=dev.pipelines.begin();i!=dev.pipelines.end();)if(i->second==layout)i=dev.pipelines.erase(i);else ++i;
  dev.skin.layouts.erase(layout);for(auto i=dev.skin.compute.begin();i!=dev.skin.compute.end();)if(i->second==layout)i=dev.skin.compute.erase(i);else ++i;
 });tintDestroyPipelineLayout.load()(d,layout,a);
}
std::array<uint8_t,32> skinSemantics(const uint32_t* code,size_t n){
 // SPIR-V input Location decorations and names in Unity's compiled shader, independent of the pipeline handle / hash.
 std::array<uint8_t,32> result{};if(!code||n<5||n>(1u<<18)||code[0]!=0x07230203)return result;
 struct Input {unsigned loc=~0u;bool input=false;uint8_t type=0;};std::map<uint32_t,Input> vars;
 static const char* labels[]={"in_POSITION0","in_NORMAL0","in_TANGENT0","in_COLOR0","in_TEXCOORD0","in_TEXCOORD1"};
 for(size_t i=5;i<n;){const size_t len=code[i]>>16;if(!len||len>n-i)return {};
  const auto op=code[i]&65535u;
  if(op==5&&len>=3){const char* name=reinterpret_cast<const char*>(&code[i+2]);for(unsigned j=0;j<6;j++){size_t lenName=std::strlen(labels[j])+1;if((len-2)*4>=lenName&&std::memcmp(name,labels[j],lenName)==0){vars[code[i+1]].type=uint8_t(j+1);break;}}}
  if(op==59&&len>=4&&code[i+3]==1)vars[code[i+2]].input=true;
  if(op==71&&len==4&&code[i+2]==30)vars[code[i+1]].loc=code[i+3];
  i+=len;}
 bool pos=false;for(const auto& kv:vars){const auto& x=kv.second;if(!x.input||x.loc==~0u)continue;if(x.loc>=result.size()||!x.type||result[x.loc])return {};result[x.loc]=x.type;pos=pos||x.type==1;}
 return pos?result:std::array<uint8_t,32>{};
}
::VkResult tintOnCreateShaderModule(VkDevice d,const VkShaderModuleCreateInfo* p,const VkAllocationCallbacks* a,VkShaderModule* out){
 auto r=tintCreateShaderModule.load()(d,p,a,out);
 if(r==VK_SUCCESS&&T().gpuEnabled()&&p&&out)T().shaderCreated(gpuHandle(*out),p->pCode,p->codeSize);
 if(r==VK_SUCCESS&&p&&out)tintObserve([&](auto& s){auto& dev=s.devices[d];auto& modules=dev.materialShaders;modules.erase(*out);
  auto& capture=dev.shaders;
  capture.modules.erase(*out);
  if((T().renderTextures||T().allSkins||T().inspectShaders)&&p->pCode&&!p->pNext&&!p->flags&&p->codeSize>=20&&p->codeSize%4==0&&
     p->codeSize<=customShader::maxModuleBytes&&
     capture.capturedBytes->load(std::memory_order_relaxed)+p->codeSize<=ShaderPipelines::maxCapturedBytes){
   auto stage=std::make_shared<customShader::Stage>();
   stage->code.assign(p->pCode,p->pCode+p->codeSize/4);
   stage->capturedBytes=capture.capturedBytes;capture.capturedBytes->fetch_add(p->codeSize,std::memory_order_relaxed);
   capture.modules.emplace(*out,std::move(stage));
  }
  if(p->codeSize%4==0){
   const auto words=p->codeSize/4;
   if(T().allSkins||T().renderTextures){
    const auto bindings=ms::vkcap::materialTextureSlots(p->pCode,words);
    if(std::any_of(bindings.begin(),bindings.end(),[](const auto& slot){return slot.has_value();}))modules[*out]=bindings;
   }else if(ms::vkcap::mainTextureBinding(p->pCode,words)){modules[*out][0]=ms::vkcap::ResourceSlot{ms::vkcap::ResourceKind::Texture};}
  }
  if(T().skinnedModel){auto& skin=dev.skin;skin.kernels.erase(*out);skin.vertexCodes.erase(*out);skin.vertexSemantics.erase(*out);
   if(T().allSkins&&p->codeSize%4==0){auto semantics=skinSemantics(p->pCode,p->codeSize/4);if(std::any_of(semantics.begin(),semantics.end(),[](auto s){return s==1;}))skin.vertexSemantics[*out]=semantics;}
   // Exact programs from the captured frame: compute and the five draw pipeline vertex variants.
   if(p->pCode&&(p->codeSize==22676||p->codeSize==7480||p->codeSize==36764||p->codeSize==36664||p->codeSize==33376)){
    auto crc=ms::crc32(reinterpret_cast<const uint8_t*>(p->pCode),p->codeSize);
    if(crc==0x0374e652u)skin.kernels.insert(*out);
    else if(crc==0xf4fcd9c0u||crc==0x931beaf8u||crc==0xad6ddb74u||crc==0xcda35682u||crc==0x91473acfu)skin.vertexCodes[*out]=crc;
   }}
 });
 return r;
}
void tintOnDestroyShaderModule(VkDevice d,VkShaderModule shader,const VkAllocationCallbacks* a){
 if(T().gpuEnabled())T().shaderDestroyed(gpuHandle(shader));
 tintObserve([&](auto& s){auto& dev=s.devices[d];dev.shaders.modules.erase(shader);dev.materialShaders.erase(shader);dev.skin.kernels.erase(shader);dev.skin.vertexCodes.erase(shader);dev.skin.vertexSemantics.erase(shader);});tintDestroyShaderModule.load()(d,shader,a);
}
template<class Info>void captureRenderPass(VkDevice device,const Info& info,VkRenderPass result){
 if(!result||!info.pSubpasses||info.subpassCount>64)return;
 auto format=[&](uint32_t attachment){
  return info.pAttachments&&attachment<info.attachmentCount?info.pAttachments[attachment].format:VK_FORMAT_UNDEFINED;
 };
 std::vector<customShader::Attachments> subpasses(info.subpassCount);
 for(unsigned i=0;i<info.subpassCount;i++){
  const auto& sub=info.pSubpasses[i];auto& out=subpasses[i];
  out.legacyWithoutRateAttachment=std::is_same_v<Info,VkRenderPassCreateInfo>&&!info.pNext;
  if(sub.pColorAttachments&&sub.colorAttachmentCount<=8)for(unsigned j=0;j<sub.colorAttachmentCount;j++){
   out.color.push_back(format(sub.pColorAttachments[j].attachment));
  }
  if(sub.pDepthStencilAttachment){
   const auto depth=format(sub.pDepthStencilAttachment->attachment);
   switch(depth){
    case VK_FORMAT_D16_UNORM_S8_UINT:case VK_FORMAT_D24_UNORM_S8_UINT:case VK_FORMAT_D32_SFLOAT_S8_UINT:
     out.stencil=out.depth=depth;break;
    case VK_FORMAT_S8_UINT:out.stencil=depth;break;
    default:out.depth=depth;break;
   }
  }
 }
 tintObserve([&](auto& s){
  auto& dev=s.devices[device];
  dev.shaders.attachments.insert_or_assign(result,std::move(subpasses));
  dev.targets.pass(result,info);
 });
}
::VkResult resourceOnCreateRenderPass(VkDevice d,const VkRenderPassCreateInfo* p,const VkAllocationCallbacks* a,VkRenderPass* out){
 const auto result=gpuCreateRenderPass.load()(d,p,a,out);
 if(result==VK_SUCCESS&&p&&out){captureRenderPass(d,*p,*out);}
 return result;
}
::VkResult resourceOnCreateRenderPass2(VkDevice d,const VkRenderPassCreateInfo2* p,const VkAllocationCallbacks* a,VkRenderPass* out){
 const auto result=gpuCreateRenderPass2.load()(d,p,a,out);
 if(result==VK_SUCCESS&&p&&out){captureRenderPass(d,*p,*out);}
 return result;
}
::VkResult resourceOnCreateRenderPass2KHR(VkDevice d,const VkRenderPassCreateInfo2* p,const VkAllocationCallbacks* a,VkRenderPass* out){
 const auto result=gpuCreateRenderPass2KHR.load()(d,p,a,out);
 if(result==VK_SUCCESS&&p&&out){captureRenderPass(d,*p,*out);}
 return result;
}
void resourceOnDestroyRenderPass(VkDevice d,VkRenderPass pass,const VkAllocationCallbacks* a){
 std::unique_lock<std::shared_mutex> lifetime(shaderObjects);
 tintObserve([&](auto& s){
  auto& device=s.devices[d];auto& shaders=device.shaders;
  forgetOutputFramebuffers(d,device,[&](const auto& key){return std::get<0>(key).first==pass;});
  device.targets.passes.erase(pass);
  shaders.attachments.erase(pass);
  for(auto i=shaders.originals.begin();i!=shaders.originals.end();){
   if(i->second->state.renderPass!=pass){++i;continue;}
   i->second->alive.store(false,std::memory_order_release);i=shaders.originals.erase(i);
  }
 });
 gpuDestroyRenderPass.load()(d,pass,a);
}
::VkResult resourceOnCreateFramebuffer(VkDevice d,const VkFramebufferCreateInfo* p,const VkAllocationCallbacks* a,VkFramebuffer* out){
 const auto result=gpuCreateFramebuffer.load()(d,p,a,out);
 if(result==VK_SUCCESS&&p&&out){tintObserve([&](auto& s){s.devices[d].targets.framebuffer(*out,*p);});}
 return result;
}
void resourceOnDestroyFramebuffer(VkDevice d,VkFramebuffer framebuffer,const VkAllocationCallbacks* a){
 tintObserve([&](auto& s){auto& dev=s.devices[d];
  forgetOutputFramebuffers(d,dev,[&](const auto& key){return std::get<1>(key)==framebuffer;});
  dev.targets.framebuffers.erase(framebuffer);
 });
 gpuDestroyFramebuffer.load()(d,framebuffer,a);
}
::VkResult resourceOnCreateSwapchainKHR(VkDevice d,const VkSwapchainCreateInfoKHR* info,const VkAllocationCallbacks* a,VkSwapchainKHR* output){
 const auto result=gpuCreateSwapchainKHR.load()(d,info,a,output);
 if(result==VK_SUCCESS&&info&&output){tintObserve([&](auto& s){s.devices[d].targets.swapchain(*output,*info);});}
 return result;
}
::VkResult resourceOnGetSwapchainImagesKHR(VkDevice d,VkSwapchainKHR swapchain,uint32_t* count,VkImage* images){
 const auto result=gpuGetSwapchainImagesKHR.load()(d,swapchain,count,images);
 if((result==VK_SUCCESS||result==VK_INCOMPLETE)&&count&&images){
  tintObserve([&](auto& s){s.devices[d].targets.swapchainImages(swapchain,images,*count);});
 }
 return result;
}
void releasePresentImage(VkDevice device,TintDevice& dev,PresentImage& image){
 if(image.pending&&upGetFenceStatus.load()(device,image.fence)==VK_NOT_READY){
  upWaitForFences.load()(device,1,&image.fence,VK_TRUE,UINT64_MAX);
 }
 const auto pool=image.state.pool;
 if(pool){
  dev.unprotectedPools.erase(pool);
  dev.families.erase(pool);
  tintDestroyCommandPool.load()(device,pool,nullptr);
 }
 if(image.fence){upDestroyFence.load()(device,image.fence,nullptr);}
 if(image.rendered){
  if(image.submitted){dev.retiredPresentSignals.push_back(image.rendered);}
  else{gpuDestroySemaphore.load()(device,image.rendered,nullptr);}
 }
 if(const auto& pass=image.state.isolatedPass){
  forgetOutputFramebuffers(device,dev,[&](const auto& key){return std::get<1>(key)==pass->framebuffer;});
  dev.targets.framebuffers.erase(pass->framebuffer);
  dev.targets.passes.erase(pass->handle);
  destroyResumedPass(device,*pass);
 }
 if(image.view){
  dev.targets.views.erase(image.view);
  tintDestroyImageView.load()(device,image.view,nullptr);
 }
 image.state.forgetPins();
 image={};
}
void resourceOnDestroySwapchainKHR(VkDevice d,VkSwapchainKHR swapchain,const VkAllocationCallbacks* a){
 tintObserve([&](auto& s){
  auto& dev=s.devices[d];auto& catalog=dev.targets;
  if(const auto pending=dev.presentImages.find(swapchain);pending!=dev.presentImages.end()){
   ms::uiInput().clearCapture();
   for(auto& entry:pending->second){releasePresentImage(d,dev,entry.second);}
   dev.presentImages.erase(pending);
  }
  if(const auto at=catalog.swapchains.find(swapchain);at!=catalog.swapchains.end()){
   const auto& images=at->second.images;
   forgetOutputFramebuffers(d,dev,[&](const auto& key){
    const auto& views=std::get<3>(key);
    return std::any_of(views.begin(),views.end(),[&](const auto& attachment){
     const auto view=catalog.views.find(attachment.first);
     return view!=catalog.views.end()&&std::find(images.begin(),images.end(),view->second.image)!=images.end();
    });
   });
   catalog.forgetSwapchain(swapchain);
  }
 });
 gpuDestroySwapchainKHR.load()(d,swapchain,a);
}
SceneImage sceneImage(const attachments::Catalog& catalog,VkImageView handle,uint64_t generation,
                      VkImageAspectFlags aspects){
 if(!catalog.describe(handle,generation))return {};
 const auto& view=catalog.views.at(handle);
 if((view.range.aspectMask&aspects)!=aspects)return {};
 return {view.image,view.imageGeneration,view.range.baseMipLevel,view.range.baseArrayLayer};
}
SceneImage sceneImage(const attachments::Catalog& catalog,const attachments::Target& target){
 return sceneImage(catalog,target.view,target.viewGeneration,target.range.aspectMask);
}
bool sceneExtent(const VkRect2D& area,VkExtent2D extent){
 return !area.offset.x&&!area.offset.y&&area.extent.width==extent.width&&area.extent.height==extent.height;
}
void invalidateSceneImageWrite(VkCommandBuffer command,VkImage image){
 if(!pendingCompositionRecordings.load(std::memory_order_relaxed))return;
 tintObserve([&](auto& state){
  const auto found=state.commands.find(command);
  if(found==state.commands.end())return;
  auto& scene=found->second.second.deferred;
  if(!scene||!scene->transparency)return;
  if(image==scene->depth.image||image==scene->copiedDepth.image||image==scene->depthOutput.image||
     std::any_of(scene->colors.begin(),scene->colors.end(),[&](const auto& color){return color.image==image;})){
   scene.reset();
  }
 });
}
void invalidateSceneCommands(VkCommandBuffer command,bool anyScope=false){
 if(!pendingCompositionRecordings.load(std::memory_order_relaxed))return;
 tintObserve([&](auto& state){
  const auto found=state.commands.find(command);
  if(found==state.commands.end())return;
  auto& scene=found->second.second.deferred;
  if(scene&&scene->transparency&&(anyScope||scene->pass!=DeferredRecording::Pass::Between)){scene.reset();}
 });
}
void resourceOnCmdClearAttachments(VkCommandBuffer c,uint32_t n,const VkClearAttachment* clear,
                                   uint32_t count,const VkClearRect* rects){
 if(n&&count){invalidateSceneCommands(c);}
 gpuCmdClearAttachments.load()(c,n,clear,count,rects);
}
void resourceOnCmdClearDepthStencilImage(VkCommandBuffer c,VkImage image,VkImageLayout layout,
                                         const VkClearDepthStencilValue* clear,uint32_t n,const VkImageSubresourceRange* ranges){
 if(n){invalidateSceneImageWrite(c,image);}
 gpuCmdClearDepthStencilImage.load()(c,image,layout,clear,n,ranges);
}
void resourceBatchedDraw(VkCommandBuffer command,const ms::vkcap::RenderDraw& draw);
using ms::vkcap::NativeIndirectDraw;
#define DEFERRED_INDIRECT_DRAW(name,indexed) \
void resourceOn##name(VkCommandBuffer c,VkBuffer buffer,VkDeviceSize offset,uint32_t count,uint32_t stride){ \
 ms::vkcap::RenderDraw draw{indexed}; \
 draw.indirect={NativeIndirectDraw::Indirect,gpuHandle(buffer),offset,0,0,count,stride}; \
 resourceBatchedDraw(c,draw); \
}
DEFERRED_INDIRECT_DRAW(CmdDrawIndirect,false)
DEFERRED_INDIRECT_DRAW(CmdDrawIndexedIndirect,true)
#undef DEFERRED_INDIRECT_DRAW
void resourceOnCmdDispatchIndirect(VkCommandBuffer command,VkBuffer buffer,VkDeviceSize offset);
#define DEFERRED_INDIRECT_COUNT(name,indexed,entry) \
void resourceOn##name(VkCommandBuffer c,VkBuffer buffer,VkDeviceSize offset,VkBuffer countBuffer, \
                       VkDeviceSize countOffset,uint32_t maxCount,uint32_t stride){ \
 ms::vkcap::RenderDraw draw{indexed}; \
 draw.indirect={NativeIndirectDraw::entry,gpuHandle(buffer),offset,gpuHandle(countBuffer),countOffset,maxCount,stride}; \
 resourceBatchedDraw(c,draw); \
}
DEFERRED_INDIRECT_COUNT(CmdDrawIndirectCount,false,Count)
DEFERRED_INDIRECT_COUNT(CmdDrawIndexedIndirectCount,true,Count)
DEFERRED_INDIRECT_COUNT(CmdDrawIndirectCountKHR,false,CountKHR)
DEFERRED_INDIRECT_COUNT(CmdDrawIndexedIndirectCountKHR,true,CountKHR)
#undef DEFERRED_INDIRECT_COUNT
void resourceOnCmdDrawMultiEXT(VkCommandBuffer command,uint32_t count,const VkMultiDrawInfoEXT* ranges,
                              uint32_t instances,uint32_t firstInstance,uint32_t stride){
 ms::vkcap::RenderDraw draw{false,0,instances,0,firstInstance};
 draw.multi={ranges,nullptr,count,stride,true};
 resourceBatchedDraw(command,draw);
}
void resourceOnCmdDrawMultiIndexedEXT(VkCommandBuffer command,uint32_t count,const VkMultiDrawIndexedInfoEXT* ranges,
                                     uint32_t instances,uint32_t firstInstance,uint32_t stride,const int32_t* offsets){
 ms::vkcap::RenderDraw draw{true,0,instances,0,firstInstance};
 draw.multi={ranges,offsets,count,stride,true};
 resourceBatchedDraw(command,draw);
}
void resourceOnCmdBeginRendering(VkCommandBuffer c,const VkRenderingInfo* info){
 invalidateSceneCommands(c,true);
 gpuCmdBeginRendering.load()(c,info);
}
void resourceOnCmdBeginRenderingKHR(VkCommandBuffer c,const VkRenderingInfo* info){
 invalidateSceneCommands(c,true);
 gpuCmdBeginRenderingKHR.load()(c,info);
}
const char* transferScopeError(const TintDevice& device,const TintCmd& command);
void observeDeferredPass(TintDevice& device,TintCmd& command,bool begin){
 if(!command.deferred)return;
 auto& scene=*command.deferred;
 using Pass=DeferredRecording::Pass;
 if(!begin){
  if(scene.pass==Pass::Lighting){
   if(scene.sky&&scene.compositeRecorded){finishComposition(command,scene.transparency);}
   if(scene.sky&&device.deferredRoutes.size()<16&&device.deferredRoutes.emplace(scene.directional,scene.local).second){
    T().noteTextureEvent("vulkan-texfx-scene","识别到同一录制的原生深度副本、延迟光照和天空，方向光绘制 "+
                         std::to_string(scene.directional)+"，局部光绘制 "+std::to_string(scene.local)+
                         (scene.replayStateMissing?"，部分原生绘制状态不可重放":"，已捕获原生绘制状态"));
   }
   command.deferred.reset();
  }else{
   if(scene.pass==Pass::Geometry&&!scene.diagnostics&&
      !scene.layers[0].recorded&&!scene.layers[1].recorded){command.deferred.reset();return;}
   if(scene.pass==Pass::DepthCopy&&scene.depthDraws==1){scene.copiedDepth=scene.depthOutput;}
   scene.setPass(Pass::Between);
  }
  return;
 }
 const auto& catalog=device.targets;
 const auto& scope=command.targets;
 const auto pass=catalog.passes.find(scope.pass);
 const auto frame=catalog.framebuffers.find(scope.framebuffer);
 if(scene.pass!=Pass::Between||!scope.legacy||!scope.inlineCommands||
    pass==catalog.passes.end()||frame==catalog.framebuffers.end()||pass->second.subpasses.size()!=1||
    !pass->second.subpasses[0].simpleOutputs||transferScopeError(device,command)){
  command.deferred.reset();return;
 }
 const auto depth=catalog.target(scope,std::nullopt);
 const auto& subpass=pass->second.subpasses.front();
 if(depth&&depth->format==VK_FORMAT_D24_UNORM_S8_UINT&&depth->samples==VK_SAMPLE_COUNT_1_BIT&&
    !(depth->usage&VK_IMAGE_USAGE_STORAGE_BIT)&&sceneExtent(scope.area,scene.size)&&sceneExtent(scope.area,depth->size)){
  const auto identity=sceneImage(catalog,*depth);
  if(identity==scene.depth&&scene.copiedDepth&&subpass.colorCount==2){
   const auto mainColor=catalog.target(scope,0),secondaryColor=catalog.target(scope,1);
   const auto& depthUse=pass->second.attachments[depth->attachmentIndex];
   if(mainColor&&secondaryColor&&mainColor->format==VK_FORMAT_B10G11R11_UFLOAT_PACK32&&
      secondaryColor->format==mainColor->format&&mainColor->samples==VK_SAMPLE_COUNT_1_BIT&&
      secondaryColor->samples==mainColor->samples&&sceneExtent(scope.area,mainColor->size)&&sceneExtent(scope.area,secondaryColor->size)&&
      depthUse.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD&&depthUse.stencilLoadOp==VK_ATTACHMENT_LOAD_OP_LOAD){
    scene.setPass(Pass::Lighting);command.stencilReference={};return;
   }
  }else if(!(identity==scene.depth)&&!subpass.colorCount&&(depth->usage&VK_IMAGE_USAGE_SAMPLED_BIT)&&
           pass->second.attachments[depth->attachmentIndex].storeOp==VK_ATTACHMENT_STORE_OP_STORE){
   if(scene.copiedDepth==identity){scene.copiedDepth={};}
   scene.depthOutput=identity;scene.depthDraws=0;
   scene.setPass(Pass::DepthCopy);command.stencilReference={};return;
  }
 }
 // Intervening passes such as AO can read the geometry. A write to one of its
 // outputs or to the depth copy invalidates the chain before lighting starts.
 for(const auto& [view,generation]:frame->second.views){
  const auto image=sceneImage(catalog,view,generation,0);
  if(image&&(image==scene.depth||image==scene.copiedDepth||
     std::find(scene.colors.begin(),scene.colors.end(),image)!=scene.colors.end())){
   command.deferred.reset();return;
  }
 }
}
void requestDeferredObservation(TintDevice& device,TintCmd& command,bool transparency=false){
 const auto& scope=command.targets;
 if((!transparency&&device.upload.clock<device.nextDeferredProbe)||command.deferred||command.level!=VK_COMMAND_BUFFER_LEVEL_PRIMARY||
    !scope.legacy||!scope.inlineCommands||
    transferScopeError(device,command)||!gpuCmdSetStencilReference.load())return;
 const auto& catalog=device.targets;
 const auto pass=catalog.passes.find(scope.pass);
 if(pass==catalog.passes.end()||pass->second.subpasses.size()!=1||
    !pass->second.subpasses[0].simpleOutputs||pass->second.subpasses[0].colorCount!=3)return;
 const auto depth=catalog.target(scope,std::nullopt);
 constexpr auto depthStencil=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
 if(!depth||depth->format!=VK_FORMAT_D24_UNORM_S8_UINT||depth->range.aspectMask!=depthStencil||
    depth->samples!=VK_SAMPLE_COUNT_1_BIT||(depth->usage&VK_IMAGE_USAGE_STORAGE_BIT)||!sceneExtent(scope.area,depth->size))return;
 std::array<SceneImage,3> colors{};
 for(unsigned slot=0;slot<colors.size();++slot){
  const auto color=catalog.target(scope,slot);
  if(!color||color->format!=(slot?VK_FORMAT_R8G8B8A8_SRGB:VK_FORMAT_R8G8B8A8_UNORM)||
     color->samples!=VK_SAMPLE_COUNT_1_BIT||!(color->usage&VK_IMAGE_USAGE_SAMPLED_BIT)||(color->usage&VK_IMAGE_USAGE_STORAGE_BIT)||
     !sceneExtent(scope.area,color->size)||
     pass->second.attachments[color->attachmentIndex].storeOp!=VK_ATTACHMENT_STORE_OP_STORE)return;
  colors[slot]=sceneImage(catalog,*color);
  if(std::find(colors.begin(),colors.begin()+slot,colors[slot])!=colors.begin()+slot)return;
 }
 command.deferred=std::make_unique<DeferredRecording>();
 command.deferred->size=depth->size;command.deferred->depth=sceneImage(catalog,*depth);
 command.deferred->colors=colors;
 command.deferred->diagnostics=!transparency;
 device.nextDeferredProbe=device.upload.clock+120;
}
VkRenderPass captureAttachmentPass(VkCommandBuffer c,const VkRenderPassBeginInfo* p,VkSubpassContents contents,bool legacy=true){
 VkRenderPass replacement{};
 tintObserve([&](auto& s){
  const auto found=s.commands.find(c);if(found==s.commands.end())return;
  auto& [device,command]=found->second;
  auto& dev=s.devices.at(device);
  command.targets=p?dev.targets.begin(*p,contents):attachments::Recording{};
  command.targets.legacy=legacy;
  command.preservedPass.reset();
  observeDeferredPass(dev,command,p!=nullptr);
  if(!p||!legacy||dev.resumedPasses.empty())return;
  const auto& recording=command.targets;
  const auto at=dev.resumedPasses.find({recording.pass,recording.passGeneration});
  if(at==dev.resumedPasses.end()||!at->second->first||!at->second->expectsPreservation(recording,dev.upload.clock)||
     transferScopeError(dev,command)||!dev.targets.canPreserve(recording))return;
  command.preservedPass=at->second;
  command.attachmentPins.insert(at->second);
  replacement=at->second->first;
 });
 return replacement;
}
void advanceAttachmentPass(VkCommandBuffer c,VkSubpassContents contents){
 tintObserve([&](auto& s){
  const auto found=s.commands.find(c);if(found==s.commands.end())return;
  auto& command=found->second.second;
  command.deferred.reset();
  auto& targets=command.targets;
  if(!targets.pass)return;
  ++targets.subpass;
  targets.inlineCommands=contents==VK_SUBPASS_CONTENTS_INLINE;
 });
}
void resourceOnCmdBeginRenderPass(VkCommandBuffer c,const VkRenderPassBeginInfo* p,VkSubpassContents contents){
 if(const auto first=captureAttachmentPass(c,p,contents)){
  auto begin=*p;
  begin.renderPass=first;
  gpuCmdBeginRenderPass.load()(c,&begin,contents);
 }else{gpuCmdBeginRenderPass.load()(c,p,contents);}
}
void resourceOnCmdNextSubpass(VkCommandBuffer c,VkSubpassContents contents){
 gpuCmdNextSubpass.load()(c,contents);advanceAttachmentPass(c,contents);
}
void resourceOnCmdEndRenderPass(VkCommandBuffer c){
 gpuCmdEndRenderPass.load()(c);
 VkRenderPassBeginInfo finish{};
 tintObserve([&](auto& s){
  const auto at=s.commands.find(c);
  if(at==s.commands.end())return;
  auto& command=at->second.second;
  observeDeferredPass(s.devices.at(at->second.first),command,false);
  if(const auto& pass=command.preservedPass){
   finish={VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,pass->final,command.targets.framebuffer,command.targets.area,0,nullptr};
   command.preservedPass.reset();
  }
  command.targets={};
 });
 if(!finish.renderPass)return;
 // The final compatible pass restores the caller's store operations, including STORE_OP_NONE.
 constexpr auto all=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
 constexpr auto access=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
 const VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,access,access};
 upCmdPipelineBarrier.load()(c,all,all,0,1,&barrier,0,nullptr,0,nullptr);
 gpuCmdBeginRenderPass.load()(c,&finish,VK_SUBPASS_CONTENTS_INLINE);
 gpuCmdEndRenderPass.load()(c);
}
void conditionalAttachmentPass(VkCommandBuffer c,bool active){
 tintObserve([&](auto& state){
  const auto at=state.commands.find(c);
  if(at!=state.commands.end()){at->second.second.conditionalRendering=active;}
 });
}
void resourceOnCmdBeginConditionalRenderingEXT(VkCommandBuffer command,const VkConditionalRenderingBeginInfoEXT* info){
 gpuCmdBeginConditionalRenderingEXT.load()(command,info);
 conditionalAttachmentPass(command,true);
}
void resourceOnCmdEndConditionalRenderingEXT(VkCommandBuffer command){
 gpuCmdEndConditionalRenderingEXT.load()(command);
 conditionalAttachmentPass(command,false);
}
void captureAttachmentQuery(VkCommandBuffer command,bool begin){
 tintObserve([&](auto& state){
  const auto at=state.commands.find(command);
  if(at==state.commands.end())return;
  auto& bind=at->second.second;
  if(begin){++bind.openQueries;}
  else if(bind.openQueries){--bind.openQueries;}
  else{bind.queryStateUnknown=true;}
 });
}
void resourceOnCmdBeginQuery(VkCommandBuffer command,VkQueryPool pool,uint32_t query,VkQueryControlFlags flags){
 gpuCmdBeginQuery.load()(command,pool,query,flags);captureAttachmentQuery(command,true);
}
void resourceOnCmdEndQuery(VkCommandBuffer command,VkQueryPool pool,uint32_t query){
 gpuCmdEndQuery.load()(command,pool,query);captureAttachmentQuery(command,false);
}
void resourceOnCmdSetStencilReference(VkCommandBuffer command,VkStencilFaceFlags faces,uint32_t reference){
 gpuCmdSetStencilReference.load()(command,faces,reference);
 if(!deferredDrawScopes.load(std::memory_order_relaxed))return;
 tintObserve([&](auto& state){
  const auto at=state.commands.find(command);
  if(at==state.commands.end()||!at->second.second.deferred)return;
  auto& value=at->second.second.stencilReference;
  if(faces&VK_STENCIL_FACE_FRONT_BIT){value[0]=reference;}
  if(faces&VK_STENCIL_FACE_BACK_BIT){value[1]=reference;}
 });
}
void rememberSceneScissor(VkCommandBuffer command,const VkRect2D* scissor){
 if(!deferredDrawScopes.load(std::memory_order_relaxed))return;
 tintObserve([&](auto& state){
  const auto at=state.commands.find(command);
  if(at==state.commands.end())return;
  auto& scene=at->second.second.deferred;
  if(scene&&scene->observingDraws()){scene->scissor=scissor?std::optional(*scissor):std::nullopt;}
 });
}
void resourceOnCmdSetScissor(VkCommandBuffer command,uint32_t first,uint32_t count,const VkRect2D* scissors){
 gpuCmdSetScissor.load()(command,first,count,scissors);
 if(!first&&count){rememberSceneScissor(command,scissors);}
}
void resourceOnCmdSetScissorWithCount(VkCommandBuffer command,uint32_t count,const VkRect2D* scissors){
 gpuCmdSetScissorWithCount.load()(command,count,scissors);rememberSceneScissor(command,nullptr);
}
void resourceOnCmdSetScissorWithCountEXT(VkCommandBuffer command,uint32_t count,const VkRect2D* scissors){
 gpuCmdSetScissorWithCountEXT.load()(command,count,scissors);rememberSceneScissor(command,nullptr);
}
template<size_t Slot>
void resourceOnCmdSetFragmentRate(VkCommandBuffer command,const VkExtent2D* size,const VkFragmentShadingRateCombinerOpKHR* combiners){
 const auto original=fragmentRateEntries[Slot].load(std::memory_order_acquire);
 original(command,size,combiners);
 tintObserve([&](auto& state){
  const auto at=state.commands.find(command);
  if(at==state.commands.end())return;
  auto& bind=at->second.second;
  bind.fragmentRateKnown=size&&combiners&&size->width&&size->height;
  if(bind.fragmentRateKnown){bind.fragmentRate={original,*size,{combiners[0],combiners[1]}};}
 });
}
PFN sceneFragmentRateHook(PFN real){
 static constexpr std::array<PFN_vkCmdSetFragmentShadingRateKHR,fragmentRateEntries.size()> calls{
  resourceOnCmdSetFragmentRate<0>,resourceOnCmdSetFragmentRate<1>,
  resourceOnCmdSetFragmentRate<2>,resourceOnCmdSetFragmentRate<3>};
 const auto original=reinterpret_cast<PFN_vkCmdSetFragmentShadingRateKHR>(real);
 for(size_t i=0;i<calls.size();++i){
  PFN_vkCmdSetFragmentShadingRateKHR empty=nullptr;
  if(fragmentRateEntries[i].compare_exchange_strong(empty,original,std::memory_order_acq_rel)||empty==original){
   T().resolvedName(true);return reinterpret_cast<PFN>(calls[i]);
  }
 }
 fragmentRateTrackingIncomplete.store(true,std::memory_order_release);
 T().resolvedName(false);
 return real;
}
#define ATTACHMENT_PASS_VERSION(suffix) \
void resourceOnCmdBeginRenderPass2##suffix(VkCommandBuffer c,const VkRenderPassBeginInfo* p,const VkSubpassBeginInfo* b){ \
 gpuCmdBeginRenderPass2##suffix.load()(c,p,b);captureAttachmentPass(c,b&&!b->pNext?p:nullptr,b?b->contents:VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS,false); \
} \
void resourceOnCmdNextSubpass2##suffix(VkCommandBuffer c,const VkSubpassBeginInfo* b,const VkSubpassEndInfo* e){ \
 gpuCmdNextSubpass2##suffix.load()(c,b,e);advanceAttachmentPass(c,b&&!b->pNext&&e&&!e->pNext?b->contents:VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS); \
} \
void resourceOnCmdEndRenderPass2##suffix(VkCommandBuffer c,const VkSubpassEndInfo* p){ \
 gpuCmdEndRenderPass2##suffix.load()(c,p);captureAttachmentPass(c,nullptr,VK_SUBPASS_CONTENTS_INLINE); \
}
ATTACHMENT_PASS_VERSION()
ATTACHMENT_PASS_VERSION(KHR)
#undef ATTACHMENT_PASS_VERSION
bool fixedSkinPipeline(const VkGraphicsPipelineCreateInfo& p){
 const auto* v=p.pVertexInputState;
 if(!v||v->pNext||!v->pVertexBindingDescriptions||!v->pVertexAttributeDescriptions||!p.pInputAssemblyState||
    p.pInputAssemblyState->topology!=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST||p.pInputAssemblyState->primitiveRestartEnable)return false;
 if(const auto* dynamic=p.pDynamicState)for(uint32_t i=0;dynamic->pDynamicStates&&i<dynamic->dynamicStateCount;i++){
  auto state=dynamic->pDynamicStates[i];
  if(state==VK_DYNAMIC_STATE_VERTEX_INPUT_EXT||state==VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE||
     state==VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY||state==VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE)return false;
 }
 return true;
}
std::map<unsigned,VertexFormat> fixedVertexFormats(const VkGraphicsPipelineCreateInfo& p){
 const auto* v=p.pVertexInputState;
 if(!v||v->pNext||!v->pVertexBindingDescriptions||(v->vertexAttributeDescriptionCount&&!v->pVertexAttributeDescriptions))return {};
 if(const auto* dynamic=p.pDynamicState)for(uint32_t i=0;dynamic->pDynamicStates&&i<dynamic->dynamicStateCount;i++){
  const auto state=dynamic->pDynamicStates[i];
  if(state==VK_DYNAMIC_STATE_VERTEX_INPUT_EXT||state==VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE)return {};
 }
 std::map<unsigned,VertexFormat> formats;
 for(uint32_t i=0;i<v->vertexBindingDescriptionCount;i++){
  const auto& binding=v->pVertexBindingDescriptions[i];
  if(binding.binding>=maxSkinVertexBindings)return {};
  formats.emplace(binding.binding,VertexFormat{binding.stride,binding.inputRate,{}});
 }
 for(uint32_t i=0;i<v->vertexAttributeDescriptionCount;i++){
  const auto& attribute=v->pVertexAttributeDescriptions[i];
  if(auto at=formats.find(attribute.binding);at!=formats.end()){
   at->second.attributes.emplace_back(attribute.offset,attribute.format);
  }else{return {};}
 }
 for(auto& [binding,format]:formats){std::sort(format.attributes.begin(),format.attributes.end());}
 return formats;
}
unsigned skinVertexLayout(const VkGraphicsPipelineCreateInfo& p,uint32_t code,const std::array<uint8_t,32>* semantics=nullptr){
 if(p.pNext||!fixedSkinPipeline(p))return 0;
 const auto* v=p.pVertexInputState;
 const unsigned n=semantics?v->vertexBindingDescriptionCount:code==0xad6ddb74u?3:2;
 if(n<2||n>3||v->vertexBindingDescriptionCount!=n)return 0;
 unsigned seen=0;for(uint32_t i=0;i<n;i++){const auto& b=v->pVertexBindingDescriptions[i];if(b.binding>=n||b.stride!=(b.binding==1?20u:40u)||b.inputRate!=VK_VERTEX_INPUT_RATE_VERTEX||(seen&(1u<<b.binding)))return 0;seen|=1u<<b.binding;}
 bool position=false;
 for(uint32_t i=0;i<v->vertexAttributeDescriptionCount;i++){const auto& a=v->pVertexAttributeDescriptions[i];
  if(a.binding>=n)return 0;
  if(a.binding==0&&a.offset==0&&a.format==VK_FORMAT_R32G32B32_SFLOAT)position=true;
  if(semantics){if(a.location>=semantics->size())return 0;auto kind=(*semantics)[a.location];
   switch(kind){
   case 1:if(a.binding==0&&a.offset==0&&a.format==VK_FORMAT_R32G32B32_SFLOAT)continue;break;
   case 2:if(((a.binding==0&&a.offset==12)||(a.binding==2&&a.offset==0))&&a.format==VK_FORMAT_R32G32B32_SFLOAT)continue;break;
   case 3:if(a.binding==0&&a.offset==24&&a.format==VK_FORMAT_R32G32B32A32_SFLOAT)continue;break;
   case 4:if(a.binding==1&&a.offset==0&&a.format==VK_FORMAT_R8G8B8A8_UNORM)continue;break;
   case 5:case 6:if(a.binding==1&&a.offset==4+8u*(kind-5)&&a.format==VK_FORMAT_R32G32_SFLOAT)continue;break;
   default:break;}
   return 0;}
  if(a.binding==1){if(a.offset==0&&a.format==VK_FORMAT_R8G8B8A8_UNORM)continue;if((a.offset==4||a.offset==12)&&a.format==VK_FORMAT_R32G32_SFLOAT)continue;return 0;}
  if((a.offset==0||a.offset==12)&&a.format==VK_FORMAT_R32G32B32_SFLOAT)continue;
  if(a.binding==0&&a.offset==24&&a.format==VK_FORMAT_R32G32B32A32_SFLOAT)continue;
  return 0;
 }
 return position?n:0;
}
SkinDrawLayout skinDrawLayout(const VkGraphicsPipelineCreateInfo& p,const std::array<uint8_t,32>* semantics){
 if(!fixedSkinPipeline(p))return {};
 const auto& v=*p.pVertexInputState;
 if(v.vertexBindingDescriptionCount>maxSkinVertexBindings)return {};
 std::array<const VkVertexInputBindingDescription*,maxSkinVertexBindings> bindings{};
 for(uint32_t i=0;i<v.vertexBindingDescriptionCount;i++){
  const auto& b=v.pVertexBindingDescriptions[i];
  if(b.binding>=bindings.size()||bindings[b.binding])return {};
  bindings[b.binding]=&b;
 }
 SkinDrawLayout layout;
 bool position=false;
 for(uint32_t i=0;i<v.vertexAttributeDescriptionCount;i++){
  const auto& a=v.pVertexAttributeDescriptions[i];
  if(a.binding>=bindings.size()||!bindings[a.binding])return {};
  const auto& b=*bindings[a.binding];
  if(!b.stride)continue; // Vulkan reads the same value for every vertex, regardless of the replacement index.
  if(b.inputRate!=VK_VERTEX_INPUT_RATE_VERTEX)return {};
  if(a.binding==0&&b.stride==40){
   if(a.offset==0&&a.format==VK_FORMAT_R32G32B32_SFLOAT)position=true;
   else if(!((a.offset==12&&a.format==VK_FORMAT_R32G32B32_SFLOAT)||
             (a.offset==24&&a.format==VK_FORMAT_R32G32B32A32_SFLOAT)))return {};
  }else if(a.binding==2&&b.stride==40){
   if(a.offset!=0||a.format!=VK_FORMAT_R32G32B32_SFLOAT)return {};
  }else if(a.binding==1&&b.stride<=layout.attributes.bytes.size()){
   unsigned source=0,width=0;
   if(a.offset==0&&a.format==VK_FORMAT_R8G8B8A8_UNORM)width=4;
   else if(a.format==VK_FORMAT_R32G32_SFLOAT&&(a.offset==4||a.offset==12)){source=a.offset;width=8;}
   else if(a.format==VK_FORMAT_R32G32_SFLOAT&&!a.offset&&semantics&&a.location<semantics->size()){
    const auto kind=(*semantics)[a.location];
    if(kind==5||kind==6){source=kind==5?4:12;width=8;}
   }
   if(!width||a.offset+width>b.stride)return {};
   layout.attributes.stride=b.stride;
   for(unsigned j=0;j<width;j++){
    auto& mapped=layout.attributes.bytes[a.offset+j];
    if(mapped&&mapped!=source+j+1)return {};
    mapped=uint8_t(source+j+1);
   }
  }else return {};
  layout.bindings|=1u<<a.binding;
 }
 return position?layout:SkinDrawLayout{};
}
std::string skinLayoutDescription(const VkGraphicsPipelineCreateInfo& p){
 const auto* v=p.pVertexInputState;if(!v)return "无顶点输入声明";
 std::string result="绑定/步长";
 for(uint32_t i=0;v->pVertexBindingDescriptions&&i<std::min(v->vertexBindingDescriptionCount,8u);i++){
  const auto& b=v->pVertexBindingDescriptions[i];
  result+=" "+std::to_string(b.binding)+"/"+std::to_string(b.stride);
 }
 result+="；属性位置/绑定/偏移/格式";
 for(uint32_t i=0;v->pVertexAttributeDescriptions&&i<std::min(v->vertexAttributeDescriptionCount,16u);i++){
  const auto& a=v->pVertexAttributeDescriptions[i];
  result+=" "+std::to_string(a.location)+"/"+std::to_string(a.binding)+"/"+std::to_string(a.offset)+"/"+std::to_string(a.format);
 }
 return result;
}
void captureEvidenceStage(ShaderPipelines& shaders,VkPipeline pipeline,const VkPipelineShaderStageCreateInfo& stage){
 if(!T().inspectShaders||!stage.pName)return;
 const unsigned index=stage.stage==VK_SHADER_STAGE_VERTEX_BIT?0:stage.stage==VK_SHADER_STAGE_FRAGMENT_BIT?1:
                      stage.stage==VK_SHADER_STAGE_COMPUTE_BIT?2:3;
 if(index==3)return;
 auto found=shaders.evidenceStages.find(pipeline);
 if(found==shaders.evidenceStages.end()){
  if(shaders.evidenceStages.size()>=ShaderPipelines::maxRecipes)return;
  found=shaders.evidenceStages.try_emplace(pipeline).first;
 }
 if(const auto module=shaders.modules.find(stage.module);module!=shaders.modules.end()){
  found->second[index]={module->second,stage.pName};
 }
}
::VkResult tintOnCreateGraphicsPipelines(VkDevice d,VkPipelineCache c,uint32_t n,const VkGraphicsPipelineCreateInfo* p,const VkAllocationCallbacks* a,VkPipeline* out){
 auto r=tintCreateGraphicsPipelines.load()(d,c,n,p,a,out);
 if(T().gpuEnabled()&&p&&out)for(uint32_t i=0;i<n;i++)if(out[i]){
  std::vector<std::pair<unsigned,uint64_t>> stages;
  for(uint32_t j=0;p[i].pStages&&j<p[i].stageCount;j++)stages.emplace_back(p[i].pStages[j].stage,gpuHandle(p[i].pStages[j].module));
  T().pipelineCreated(gpuHandle(out[i]),gpuHandle(p[i].layout),stages);
 }
 if(r==VK_SUCCESS&&p&&out)tintObserve([&](auto& s){auto& dev=s.devices[d];for(uint32_t i=0;i<n;i++)if(out[i]){
  dev.pipelines.erase(out[i]);dev.textureSlots.erase(out[i]);dev.vertexFormats.erase(out[i]);dev.skin.graphics.erase(out[i]);
  dev.shaders.evidenceStages.erase(out[i]);
  dev.shaders.sceneShaders.erase(out[i]);
  if(T().renderTextures){
   dev.pipelines[out[i]]=p[i].layout;
  }
  if(T().renderTextures||T().allSkins){
   auto formats=fixedVertexFormats(p[i]);
   if(!formats.empty()){dev.vertexFormats.emplace(out[i],std::move(formats));}
   auto& recipes=dev.shaders;
   recipes.dynamicFragmentRate.erase(out[i]);
   if(const auto* dynamic=p[i].pDynamicState;dynamic&&dynamic->pDynamicStates&&
      std::find(dynamic->pDynamicStates,dynamic->pDynamicStates+dynamic->dynamicStateCount,VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR)!=
      dynamic->pDynamicStates+dynamic->dynamicStateCount){recipes.dynamicFragmentRate.insert(out[i]);}
   if(auto found=recipes.originals.find(out[i]);found!=recipes.originals.end()){
    found->second->alive.store(false,std::memory_order_release);recipes.originals.erase(found);
   }
   if(recipes.originals.size()<ShaderPipelines::maxRecipes&&(!p[i].renderPass||gpuDestroyRenderPass.load())){
    const auto pass=recipes.attachments.find(p[i].renderPass);
    const auto* attachments=pass!=recipes.attachments.end()&&p[i].subpass<pass->second.size()?&pass->second[p[i].subpass]:nullptr;
    if(auto recipe=customShader::Graphics::capture(p[i],recipes.modules,attachments)){
     if(auto layout=recipes.layouts.find(p[i].layout);layout!=recipes.layouts.end()){recipe->layout=layout->second;}
     recipes.originals.emplace(out[i],std::move(recipe));
    }
   }
  }
  dev.skin.drawLayouts.erase(out[i]);dev.skin.rejectedLayouts.erase(out[i]);dev.skin.layoutSamples.erase(out[i]);
  for(uint32_t j=0;p[i].pStages&&j<p[i].stageCount;j++){const auto& stage=p[i].pStages[j];
   if(T().inspectShaders){captureEvidenceStage(dev.shaders,out[i],stage);}
   if(stage.stage==VK_SHADER_STAGE_FRAGMENT_BIT){auto images=dev.materialShaders.find(stage.module);
    if(images!=dev.materialShaders.end()){
     dev.textureSlots[out[i]]=images->second;
     if(dev.pipelineLayouts.count(p[i].layout))dev.pipelines[out[i]]=p[i].layout;
    }}
   if(stage.stage==VK_SHADER_STAGE_VERTEX_BIT&&!stage.pNext&&!stage.pSpecializationInfo&&stage.pName&&std::strcmp(stage.pName,"main")==0){
    auto v=dev.skin.vertexCodes.find(stage.module);auto semantics=dev.skin.vertexSemantics.find(stage.module);
    const auto names=semantics!=dev.skin.vertexSemantics.end()?&semantics->second:nullptr;
    if(T().allSkins){
     auto layout=skinDrawLayout(p[i],names);
     if(layout.bindings)dev.skin.drawLayouts[out[i]]=layout;
    }else if(v!=dev.skin.vertexCodes.end()||names){
     const auto code=v!=dev.skin.vertexCodes.end()?v->second:0;
     if(auto bindings=skinVertexLayout(p[i],code,names))dev.skin.graphics[out[i]]=bindings;
    }
   }}
  if(T().allSkins&&!dev.skin.drawLayouts.count(out[i])&&dev.skin.rejectedLayouts.size()<4096)
   dev.skin.rejectedLayouts[out[i]]=skinLayoutDescription(p[i]);
 }});
 return r;
}
void tintOnDestroyPipeline(VkDevice d,VkPipeline pipeline,const VkAllocationCallbacks* a){
 if(T().gpuEnabled())T().pipelineDestroyed(gpuHandle(pipeline));
 tintObserve([&](auto& s){auto& dev=s.devices[d];dev.pipelines.erase(pipeline);dev.textureSlots.erase(pipeline);dev.vertexFormats.erase(pipeline);dev.skin.graphics.erase(pipeline);
  dev.shaders.sceneShaders.erase(pipeline);
  dev.shaders.evidenceStages.erase(pipeline);
  dev.shaders.dynamicFragmentRate.erase(pipeline);
  if(auto recipe=dev.shaders.originals.find(pipeline);recipe!=dev.shaders.originals.end()){
   recipe->second->alive.store(false,std::memory_order_release);dev.shaders.originals.erase(recipe);
  }
  dev.skin.drawLayouts.erase(pipeline);dev.skin.rejectedLayouts.erase(pipeline);dev.skin.layoutSamples.erase(pipeline);
  dev.skin.compute.erase(pipeline);dev.skin.descriptorCompute.erase(pipeline);});tintDestroyPipeline.load()(d,pipeline,a);
}
bool descriptorOnlyCompute(const std::vector<uint32_t>& code){
 for(size_t i=5;i<code.size();){
  const auto length=code[i]>>16,op=code[i]&0xffffu;
  if(!length||length>code.size()-i)return false;
  if(op==SpvOpCapability&&length==2&&code[i+1]==SpvCapabilityPhysicalStorageBufferAddresses)return false;
  if(op==SpvOpMemoryModel)return length==3&&code[i+1]==SpvAddressingModelLogical;
  i+=length;
 }
 return false;
}
::VkResult skinOnCreateComputePipelines(VkDevice d,VkPipelineCache c,uint32_t n,const VkComputePipelineCreateInfo* p,const VkAllocationCallbacks* a,VkPipeline* out){
 auto r=upCreateComputePipelines.load()(d,c,n,p,a,out);
 if(T().gpuEnabled()&&p&&out)for(uint32_t i=0;i<n;i++)if(out[i])
  T().pipelineCreated(gpuHandle(out[i]),gpuHandle(p[i].layout),{{p[i].stage.stage,gpuHandle(p[i].stage.module)}});
 if(r==VK_SUCCESS&&p&&out)tintObserve([&](auto& s){auto& dev=s.devices[d];auto& skin=dev.skin;for(uint32_t i=0;i<n;i++)if(out[i]){
  skin.compute.erase(out[i]);skin.descriptorCompute.erase(out[i]);const auto& stage=p[i].stage;
  if(T().inspectShaders){dev.shaders.evidenceStages.erase(out[i]);captureEvidenceStage(dev.shaders,out[i],stage);}
  if(!p[i].pNext&&!stage.pNext&&!stage.pSpecializationInfo&&stage.pName&&std::strcmp(stage.pName,"main")==0&&skin.layouts.count(p[i].layout)&&skin.kernels.count(stage.module))skin.compute[out[i]]=p[i].layout;
  const auto module=dev.shaders.modules.find(stage.module);
  if(!p[i].pNext&&!stage.pNext&&module!=dev.shaders.modules.end()&&dev.shaders.layouts.count(p[i].layout)&&
     descriptorOnlyCompute(module->second->code)){skin.descriptorCompute[out[i]]=p[i].layout;}
 }});
 return r;
}
::VkResult tintOnAllocateDescriptorSets(VkDevice d,const VkDescriptorSetAllocateInfo* p,VkDescriptorSet* out){
 auto r=tintAllocateDescriptorSets.load()(d,p,out);
 if(r==VK_SUCCESS&&T().gpuEnabled()&&p&&p->pSetLayouts&&out)for(uint32_t i=0;i<p->descriptorSetCount;i++)
  T().descriptorAllocated(gpuHandle(out[i]),gpuHandle(p->descriptorPool),gpuHandle(p->pSetLayouts[i]));
 if(r==VK_SUCCESS&&p&&p->pSetLayouts&&out)tintObserve([&](auto& s){auto& dev=s.devices[d];for(uint32_t i=0;i<p->descriptorSetCount;i++){
  dev.sets.erase(out[i]);dev.skin.sets.erase(out[i]);auto l=dev.layouts.find(p->pSetLayouts[i]);
  if(!p->pNext&&l!=dev.layouts.end()){
   if(l->second>=skinStorage)dev.skin.sets.emplace(out[i],SkinSet{p->descriptorPool,l->second});
   else{
    auto& set=dev.sets.emplace(out[i],TintSet{p->descriptorPool,l->second}).first->second;
    if(auto mix=dev.mixedLayouts.find(l->second);mix!=dev.mixedLayouts.end()){set.mixed=mix->second;}
   }}}});
 return r;
}
void tintOnUpdateDescriptorSets(VkDevice d,uint32_t n,const VkWriteDescriptorSet* p,uint32_t nc,const VkCopyDescriptorSet* copies){
 tintUpdateDescriptorSets.load()(d,n,p,nc,copies);
 if(T().gpuEnabled()){
  for(uint32_t i=0;p&&i<n;i++){
   const auto& write=p[i];const auto set=gpuHandle(write.dstSet);
   if(write.pNext||write.descriptorCount>256){T().descriptorUnknown(set);continue;}
   for(uint32_t j=0;j<write.descriptorCount;j++){
    ResourceBinding r{ResourceKind::Texture};
    switch(write.descriptorType){
     case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
      if(write.pImageInfo)r.handle=gpuHandle(write.pImageInfo[j].imageView);
      break;
     case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
     case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:
      if(write.pBufferInfo){const auto& b=write.pBufferInfo[j];
       const bool storage=write.descriptorType==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER||write.descriptorType==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
       r={storage?ResourceKind::Storage:ResourceKind::Constant,gpuHandle(b.buffer),b.offset,b.range};}
      break;
     default:break;
    }
    T().descriptorWrite(set,write.dstBinding,write.dstArrayElement+j,r);
   }
  }
  for(uint32_t i=0;copies&&i<nc;i++){
   const auto& c=copies[i];
   if(c.pNext){T().descriptorUnknown(gpuHandle(c.dstSet));}
   else{T().descriptorCopy(gpuHandle(c.srcSet),c.srcBinding,c.srcArrayElement,gpuHandle(c.dstSet),c.dstBinding,c.dstArrayElement,c.descriptorCount);}
  }
 }
 tintObserve([&](auto& s){auto& dev=s.devices[d];for(uint32_t i=0;p&&i<n;i++){
  const auto& w=p[i];auto it=dev.sets.find(w.dstSet);
  if(it==dev.sets.end()){
   auto a=dev.skin.sets.find(w.dstSet);if(a==dev.skin.sets.end())continue;auto& x=a->second;const bool storage=x.shape==skinStorage;
   if(w.pNext||w.dstBinding>=(storage?4u:1u)||w.dstArrayElement||w.descriptorCount!=1||w.descriptorType!=(storage?VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)||!w.pBufferInfo){x.bits=0;continue;}
   x.buffers[w.dstBinding]=*w.pBufferInfo;x.bits|=1u<<w.dstBinding;continue;
  }
  auto& set=it->second;
  set.cache={};set.textureCache.clear(); // a known handle value may now name a freshly allocated resource
  if(w.pNext||w.dstBinding>=tintBindings||!(writtenMask(set)&(1u<<w.dstBinding))||w.dstArrayElement||w.descriptorCount!=1){set.written=0;continue;}
  const auto type=set.mixed?set.mixed->bindings[w.dstBinding].first:VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  if(w.descriptorType!=type){set.written=0;continue;}
  if(type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER&&w.pImageInfo){set.images[w.dstBinding]=*w.pImageInfo;}
  else if(type!=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER&&w.pBufferInfo){set.buffers[w.dstBinding]=*w.pBufferInfo;}
  else{set.written=0;continue;}
  set.written|=1u<<w.dstBinding;
 }for(uint32_t i=0;copies&&i<nc;i++){
   const auto& c=copies[i];auto it=dev.sets.find(c.dstSet);
   if(it!=dev.sets.end()){
    auto& dst=it->second;dst.cache={};dst.textureCache.clear();
    const auto src=dev.sets.find(c.srcSet);
    const bool single=!c.pNext&&c.descriptorCount==1&&!c.srcArrayElement&&!c.dstArrayElement&&
                      c.srcBinding<tintBindings&&c.dstBinding<tintBindings;
    if(!single){dst.written=0;continue;}
    const bool known=src!=dev.sets.end()&&(src->second.written&(1u<<c.srcBinding));
    dst.written&=~(1u<<c.dstBinding);
    if(known&&(writtenMask(dst)&(1u<<c.dstBinding))){
     const auto type=[](const TintSet& set,unsigned slot){
      return set.mixed?set.mixed->bindings[slot].first:VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
     };
     const auto kind=type(dst,c.dstBinding);
     if(type(src->second,c.srcBinding)==kind){
      if(kind==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER){dst.images[c.dstBinding]=src->second.images[c.srcBinding];}
      else{dst.buffers[c.dstBinding]=src->second.buffers[c.srcBinding];}
      dst.written|=1u<<c.dstBinding;
     }
    }
   }
   auto a=dev.skin.sets.find(c.dstSet);if(a!=dev.skin.sets.end())a->second.bits=0;
  }});
}
void tintTemplateWrite(PFN_vkUpdateDescriptorSetWithTemplate fn,VkDevice d,VkDescriptorSet set,VkDescriptorUpdateTemplate t,const void* p){
 fn(d,set,t,p);if(T().gpuEnabled())T().descriptorUnknown(gpuHandle(set));
 tintObserve([&](auto& s){auto& dev=s.devices[d];auto i=dev.sets.find(set);if(i!=dev.sets.end()){i->second.written=0;i->second.cache={};i->second.textureCache.clear();}
  auto a=dev.skin.sets.find(set);if(a!=dev.skin.sets.end())a->second.bits=0;});
}
void tintOnUpdateDescriptorSetWithTemplate(VkDevice d,VkDescriptorSet set,VkDescriptorUpdateTemplate t,const void* p){tintTemplateWrite(tintUpdateDescriptorSetWithTemplate.load(),d,set,t,p);}
void tintOnUpdateDescriptorSetWithTemplateKHR(VkDevice d,VkDescriptorSet set,VkDescriptorUpdateTemplate t,const void* p){tintTemplateWrite(tintUpdateDescriptorSetWithTemplateKHR.load(),d,set,t,p);}
::VkResult tintOnFreeDescriptorSets(VkDevice d,VkDescriptorPool pool,uint32_t n,const VkDescriptorSet* p){
 auto r=tintFreeDescriptorSets.load()(d,pool,n,p);
 if(r==VK_SUCCESS&&p&&T().gpuEnabled())for(uint32_t i=0;i<n;i++)T().descriptorReleased(gpuHandle(p[i]));
 if(r==VK_SUCCESS)tintObserve([&](auto& s){auto& dev=s.devices[d];for(uint32_t i=0;p&&i<n;i++){dev.sets.erase(p[i]);dev.skin.sets.erase(p[i]);}});
 return r;
}
void tintForgetPool(VkDevice d,VkDescriptorPool pool){if(T().gpuEnabled())T().descriptorPoolReset(gpuHandle(pool));tintObserve([&](auto& s){auto& dev=s.devices[d];
 for(auto i=dev.sets.begin();i!=dev.sets.end();)if(i->second.pool==pool)i=dev.sets.erase(i);else ++i;
 for(auto i=dev.skin.sets.begin();i!=dev.skin.sets.end();)if(i->second.pool==pool)i=dev.skin.sets.erase(i);else ++i;});}
::VkResult tintOnResetDescriptorPool(VkDevice d,VkDescriptorPool p,VkDescriptorPoolResetFlags f){auto r=tintResetDescriptorPool.load()(d,p,f);if(r==VK_SUCCESS)tintForgetPool(d,p);return r;}
void tintOnDestroyDescriptorPool(VkDevice d,VkDescriptorPool pool,const VkAllocationCallbacks* a){tintForgetPool(d,pool);tintDestroyDescriptorPool.load()(d,pool,a);}
::VkResult tintOnAllocateCommandBuffers(VkDevice d,const VkCommandBufferAllocateInfo* p,VkCommandBuffer* out){
 auto r=tintAllocateCommandBuffers.load()(d,p,out);
 if(r==VK_SUCCESS&&p&&out)tintObserve([&](auto& s){for(uint32_t i=0;i<p->commandBufferCount;i++)s.commands[out[i]]={d,TintCmd{p->commandPool,p->level}};});
 return r;
}
void tintOnFreeCommandBuffers(VkDevice d,VkCommandPool p,uint32_t n,const VkCommandBuffer* buffers){
 tintFreeCommandBuffers.load()(d,p,n,buffers);
 if(T().gpuBuffersEnabled()&&buffers)for(uint32_t i=0;i<n;i++)T().beginCommands(gpuHandle(buffers[i]));
 tintObserve([&](auto& s){for(uint32_t i=0;buffers&&i<n;i++){
  if(auto at=s.commands.find(buffers[i]);at!=s.commands.end()){at->second.second.forgetPins();s.commands.erase(at);}
 }});
}
::VkResult tintOnResetCommandPool(VkDevice d,VkCommandPool p,VkCommandPoolResetFlags f){
 auto r=tintResetCommandPool.load()(d,p,f);
 if(r==VK_SUCCESS)tintObserve([&](auto& s){for(auto& kv:s.commands)if(kv.second.first==d&&kv.second.second.pool==p){
  if(T().gpuBuffersEnabled())T().beginCommands(gpuHandle(kv.first));
  kv.second.second.forgetPins();kv.second.second=TintCmd{p,kv.second.second.level};}});
 return r;
}
void tintOnDestroyCommandPool(VkDevice d,VkCommandPool p,const VkAllocationCallbacks* a){
 tintDestroyCommandPool.load()(d,p,a);
 tintObserve([&](auto& s){auto& dev=s.devices[d];dev.families.erase(p);dev.unprotectedPools.erase(p);for(auto i=s.commands.begin();i!=s.commands.end();)if(i->second.first==d&&i->second.second.pool==p){
  if(T().gpuBuffersEnabled())T().beginCommands(gpuHandle(i->first));
  i->second.second.forgetPins();
  i=s.commands.erase(i);
 }else ++i;});
}
void tintOnDestroyDevice(VkDevice d,const VkAllocationCallbacks* a){
 {
  std::unique_lock<std::shared_mutex> lifetime(shaderObjects);
  tintObserve([&](auto& s){if(auto i=s.devices.find(d);i!=s.devices.end()){
   for(auto& entry:i->second.shaders.originals){entry.second->alive.store(false,std::memory_order_release);}
  }});
 }
 tintObserve([&](auto& s){auto i=s.devices.find(d);if(i!=s.devices.end()){auto& dev=i->second;
  if(dev.shaders.running.valid()){
   const auto result=dev.shaders.running.get();
   customShader::release(d,shaderBuildApi(),result.variant);
  }
  for(auto& swap:dev.presentImages)for(auto& entry:swap.second){releasePresentImage(d,dev,entry.second);}
  if(!dev.retiredPresentSignals.empty()){
   // The presentation wait can outlive the overlay command fence when a swapchain is retired.
   upDeviceWaitIdle.load()(d);
   for(auto semaphore:dev.retiredPresentSignals){gpuDestroySemaphore.load()(d,semaphore,nullptr);}
  }
  for(const auto& entry:dev.shaders.cached){
   customShader::release(d,shaderBuildApi(),entry.second.variant);
  }
  if(dev.upload.fence&&upGetFenceStatus.load()(d,dev.upload.fence)!=VK_SUCCESS){upDeviceWaitIdle.load()(d);}
  if(dev.pool)tintDestroyDescriptorPool.load()(d,dev.pool,nullptr);
  for(const auto& sampler:dev.shaders.samplers){tintDestroySampler.load()(d,sampler.second,nullptr);}
  for(auto sampler:dev.ownedSamplers){tintDestroySampler.load()(d,sampler,nullptr);}
  for(const auto& v:dev.ownedViews)tintDestroyImageView.load()(d,v.second,nullptr);
  for(const auto& l:dev.ownedLayouts)tintDestroyDescriptorSetLayout.load()(d,l.second,nullptr);
  releaseSkin(d,dev.skin);
  for(auto& entry:dev.preparedSkins)for(auto& buffer:entry.second.input){releaseSkinBuffer(d,buffer);}
  for(auto& entry:dev.iniBuffers){releaseSkinBuffer(d,entry.second);}
  for(const auto& flag:dev.compositionUniforms){releaseCompositionUniform(d,*flag);}
  for(const auto& page:dev.skinGatePages){
   upUnmapMemory.load()(d,page->gpu.memory);releaseSkinBuffer(d,page->gpu);releaseSkinBuffer(d,page->arguments);
  }
  for(auto& entry:dev.temporaryBuffers){releaseSkinBuffer(d,entry.second.gpu);}
  for(const auto& entry:dev.outputFramebuffers){destroyOutputFramebuffer(d,dev,*entry.second);}
  for(const auto& entry:dev.resumedPasses){destroyResumedPass(d,*entry.second);}
  for(const auto& entry:dev.temporaryImages){releaseTemporaryImage(d,dev,entry.second.gpu);}
  for(auto& entry:dev.shaders.parameterImages){releaseParameterImage(d,dev,entry.second);}
  for(auto& entry:dev.shaders.parameterSnapshots){releaseParameterImage(d,dev,entry.second);}
  releaseUpload(d,dev.upload);
  savePublicLogic(i->second);s.devices.erase(i);}
  for(auto q=s.queues.begin();q!=s.queues.end();)if(q->second.first==d)q=s.queues.erase(q);else ++q;
  for(auto j=s.commands.begin();j!=s.commands.end();)if(j->second.first==d){j->second.second.forgetPins();j=s.commands.erase(j);}else ++j;
 });tintDestroyDevice.load()(d,a);
}
void tintBegin(VkCommandBuffer c,VkCommandBufferUsageFlags flags=0){tintObserve([&](auto& s){auto i=s.commands.find(c);if(i!=s.commands.end()){
 auto& state=i->second.second;state.forgetPins();state=TintCmd{state.pool,state.level};state.beginFlags=flags;
 }});}
::VkResult tintOnEndCommandBuffer(VkCommandBuffer command){
 const auto result=upEndCommandBuffer.load()(command);
 if(pendingCompositionRecordings.load(std::memory_order_relaxed))tintObserve([&](auto& s){
  const auto found=s.commands.find(command);
  if(found!=s.commands.end())if(auto& recording=found->second.second.composition){recording->seal(result==VK_SUCCESS);}
 });
 return result;
}
::VkResult tintOnResetCommandBuffer(VkCommandBuffer c,VkCommandBufferResetFlags flags){
 const auto result=tintResetCommandBuffer.load()(c,flags);
 if(result==VK_SUCCESS){T().beginCommands(gpuHandle(c));tintBegin(c);}
 return result;
}
void trackExecutedResources(VkCommandBuffer command,uint32_t n,const VkCommandBuffer* buffers){
 tintObserve([&](auto& state){
  auto parent=state.commands.find(command);if(parent==state.commands.end())return;
  auto& to=parent->second.second;
  to.deferred.reset();to.stencilReference={};to.fragmentRateKnown=false;
  // Core secondary execution leaves the primary compute state undefined.
  to.recordedViewports={};
  to.compute={};to.computeLayout={};to.computeSets={};
  to.computeRestoreLayout={};to.computeRestoreRecipe.reset();to.computeRestoreSets={};
  to.computeRestoreOffsets={};to.computeRestoreUnknown=false;
  for(uint32_t i=0;i<n;i++){
   const auto child=state.commands.find(buffers[i]);
   if(child==state.commands.end()||child->second.first!=parent->second.first){to.waitsForHost=true;continue;}
   const auto& from=child->second.second;
   if(from.publicRecording&&!to.conditionalRendering&&buffers[i]!=command){
    const auto& src=*from.publicRecording;
    if(!to.publicRecording){
     to.publicRecording=std::make_shared<PublicRecording>();
     to.publicRecording->program=src.program;to.publicRecording->version=src.version;
    }
    auto& dst=*to.publicRecording;
    if(src.overflow||src.version!=dst.version||src.program!=dst.program)dst.overflow=true;
    if(!dst.overflow)for(const auto& call:src.calls)dst.add(call);
   }
   to.waitsForHost|=from.waitsForHost;
   for(const auto& [buffer,source]:from.skinSources){to.skinSources.insert_or_assign(buffer,source);}
   for(const auto& job:from.sharedProduced){to.sharedProduced.insert_or_assign(job.first,job.second);}
   if(!from.skinUses.empty()){mergeSkinUses(to.skinUses,from.skinUses);}
   for(auto value:from.skinCatalogs){to.pinCatalog(value);}
   for(auto value:from.gpuSets){to.pin(value);}
   for(auto value:from.gpuBuffers){to.pinBuffer(value);}
   for(auto value:from.gpuPipelines){to.pinPipeline(value);}
   to.attachmentPins.insert(from.attachmentPins.begin(),from.attachmentPins.end());
  }
 });
}
void rememberViewports(VkCommandBuffer command,uint32_t first,uint32_t n,const VkViewport* viewports,PFN_vkCmdSetViewportWithCount setter){
 const bool all=trackShaderViewports.load(std::memory_order_relaxed);
 if(!all&&!deferredDrawScopes.load(std::memory_order_relaxed))return;
 tintObserve([&](auto& state){
  const auto found=state.commands.find(command);
  if(found==state.commands.end())return;
  auto& bind=found->second.second;
  if(all||(bind.deferred&&bind.deferred->observingDraws())){bind.recordedViewports.set(first,n,viewports,setter);}
 });
}
void tintOnCmdSetViewport(VkCommandBuffer c,uint32_t first,uint32_t n,const VkViewport* values){
 tintCmdSetViewport.load()(c,first,n,values);rememberViewports(c,first,n,values,nullptr);
}
void tintOnCmdSetViewportWithCount(VkCommandBuffer c,uint32_t n,const VkViewport* values){
 const auto set=tintCmdSetViewportWithCount.load();set(c,n,values);rememberViewports(c,0,n,values,set);
}
void tintOnCmdSetViewportWithCountEXT(VkCommandBuffer c,uint32_t n,const VkViewport* values){
 const auto set=tintCmdSetViewportWithCountEXT.load();set(c,n,values);rememberViewports(c,0,n,values,set);
}
void tintOnCmdBindPipeline(VkCommandBuffer c,VkPipelineBindPoint bp,VkPipeline pipe){
 if(T().gpuEnabled()&&(bp==VK_PIPELINE_BIND_POINT_GRAPHICS||bp==VK_PIPELINE_BIND_POINT_COMPUTE))
  T().bindPipeline(gpuHandle(c),bp==VK_PIPELINE_BIND_POINT_COMPUTE,gpuHandle(pipe));
 tintCmdBindPipeline.load()(c,bp,pipe);if(bp==VK_PIPELINE_BIND_POINT_GRAPHICS||(bp==VK_PIPELINE_BIND_POINT_COMPUTE&&(T().skinnedModel||T().renderTextures||T().allSkins)))tintObserve([&](auto& s){auto i=s.commands.find(c);if(i!=s.commands.end()){
  auto& cmd=i->second.second;
  if(bp==VK_PIPELINE_BIND_POINT_GRAPHICS){
   cmd.pipeline=pipe;
   auto& views=cmd.recordedViewports;
   const bool watchScene=cmd.deferred&&cmd.deferred->observingDraws();
   const auto& shaders=s.devices.at(i->second.first).shaders;
   if(cmd.fragmentRateKnown&&!shaders.dynamicFragmentRate.count(pipe)){cmd.fragmentRateKnown=false;}
   if(views.known||watchScene){
    const auto& pipelines=shaders.originals;
    const auto source=pipelines.find(pipe);
    const auto uses=[&](VkDynamicState dynamic){
     return source!=pipelines.end()&&std::find(source->second->dynamicStates.begin(),source->second->dynamicStates.end(),dynamic)!=
            source->second->dynamicStates.end();
    };
    if(views.known){
     if(source==pipelines.end()||!source->second->dynamicViewport){views.known=views.count=0;}
     else if(!source->second->dynamicViewportCount){views.count=0;}
    }
    if(watchScene){
     if(!uses(VK_DYNAMIC_STATE_STENCIL_REFERENCE)){cmd.stencilReference={};}
     if(!uses(VK_DYNAMIC_STATE_SCISSOR)){cmd.deferred->scissor.reset();}
    }
   }
  }else{cmd.compute=pipe;}}});
}
void rememberComputeBindings(TintCmd& cmd,const ShaderPipelines& shaders,VkPipelineLayout layout,uint32_t first,uint32_t n,
                             const VkDescriptorSet* sets,uint32_t offsetCount,const uint32_t* offsets){
 if(cmd.computeRestoreUnknown)return;
 const auto at=shaders.layouts.find(layout);
 if(at==shaders.layouts.end()||first>=cmd.computeRestoreSets.size()||n>cmd.computeRestoreSets.size()-first||
    first+n>at->second->sets.size()||!sets||(offsetCount&&!offsets)){
  cmd.computeRestoreUnknown=true;return;
 }
 if(cmd.computeRestoreRecipe&&cmd.computeRestoreRecipe!=at->second){
  for(unsigned i=0;i<cmd.computeRestoreSets.size();i++){
   if((i<first||i>=first+n)&&cmd.computeRestoreSets[i]){cmd.computeRestoreUnknown=true;return;}
  }
 }
 cmd.computeRestoreLayout=layout;cmd.computeRestoreRecipe=at->second;
 uint32_t used=0;
 for(unsigned i=first;i<first+n;i++){
  uint32_t count=0;
  if(offsetCount){
   for(const auto& b:at->second->sets[i]->bindings){
    if(b.descriptorType!=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC&&b.descriptorType!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC)continue;
    if(b.descriptorCount>offsetCount-count-used){cmd.computeRestoreUnknown=true;return;}
    count+=b.descriptorCount;
   }
  }
  auto& saved=cmd.computeRestoreOffsets[i];
  if(count){saved.assign(offsets+used,offsets+used+count);}
  else{saved.clear();}
  cmd.computeRestoreSets[i]=sets[i-first];
  used+=count;
 }
 if(used!=offsetCount){cmd.computeRestoreUnknown=true;}
}
bool rememberSceneDescriptors(SceneDescriptors& bound,const ShaderPipelines& shaders,VkPipelineLayout layout,
                              uint32_t first,uint32_t count,const VkDescriptorSet* sets,uint32_t offsetCount,const uint32_t* offsets){
 const auto found=shaders.layouts.find(layout);
 if(found==shaders.layouts.end()||!sets||(offsetCount&&!offsets)||first>=bound.sets.size()||
    count>bound.sets.size()-first||first+count>found->second->sets.size())return false;
 if(bound.layout!=layout){bound={};bound.layout=layout;}
 uint32_t used=0;
 for(uint32_t index=first;index<first+count;++index){
  uint32_t countForSet=0;
  for(const auto& slot:found->second->sets[index]->bindings){
   if(slot.descriptorType!=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC&&slot.descriptorType!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC)continue;
   if(slot.descriptorCount>offsetCount-used-countForSet)return false;
   countForSet+=slot.descriptorCount;
  }
  auto& row=bound.offsets[index];
  if(countForSet){row.assign(offsets+used,offsets+used+countForSet);}
  else{row.clear();}
  used+=countForSet;
  bound.sets[index]=sets[index-first];
 }
 return used==offsetCount;
}
void recordDescriptorSets(VkCommandBuffer c,VkPipelineBindPoint bp,VkPipelineLayout layout,uint32_t first,uint32_t n,const VkDescriptorSet* p,uint32_t offsets,const uint32_t* values){
 if(T().gpuEnabled()&&n&&p&&first<8&&(bp==VK_PIPELINE_BIND_POINT_GRAPHICS||bp==VK_PIPELINE_BIND_POINT_COMPUTE)){
  std::array<uint64_t,8> handles{};const auto count=std::min(n,8u-first);
  for(unsigned i=0;i<count;i++)handles[i]=gpuHandle(p[i]);
  T().bindDescriptors(gpuHandle(c),bp==VK_PIPELINE_BIND_POINT_COMPUTE,gpuHandle(layout),first,handles.data(),count,values,offsets);
 }
 const bool customShaders=T().renderTextures||T().allSkins;
 if(n&&(bp==VK_PIPELINE_BIND_POINT_GRAPHICS||(bp==VK_PIPELINE_BIND_POINT_COMPUTE&&(T().skinnedModel||customShaders))))tintObserve([&](auto& s){auto i=s.commands.find(c);if(i==s.commands.end())return;auto& cmd=i->second.second;
  if(bp==VK_PIPELINE_BIND_POINT_GRAPHICS){
   const bool watchScene=cmd.deferred&&cmd.deferred->observingDraws();
   if(watchScene){
    auto& saved=cmd.deferred->descriptors;
    const auto& recipes=s.devices.at(i->second.first).shaders;
    if(!rememberSceneDescriptors(saved,recipes,layout,first,n,p,offsets,values)){saved={};}
   }
   if(customShaders){
    if(!first){
     const auto& layouts=s.devices.at(i->second.first).shaders.layouts;
     const auto at=layouts.find(layout);
     const auto current=at==layouts.end()?nullptr:at->second;
     if(cmd.graphicsSetsUsed>n&&current&&cmd.boundSetZeroLayout&&current->incompatibleSetZero(*cmd.boundSetZeroLayout)){
      cmd.graphicsSetsUsed=0;
     }
     cmd.boundSetZeroLayout=current;
    }else if(layout!=cmd.layout){
     // A partial bind may disturb set zero. Keep the upper bound until a later proven disturbance.
     cmd.boundSetZeroLayout.reset();
    }
    cmd.graphicsSetsUsed=std::max(cmd.graphicsSetsUsed,first+n);
   }
   if(!first){cmd.layout=layout;cmd.set=p?p[0]:VkDescriptorSet{};}
   else if(cmd.layout!=layout){cmd.layout={};cmd.set={};}
   if((T().renderTextures||watchScene)&&p&&first<cmd.sampledSets.size()){
    if(cmd.sampledLayout!=layout){cmd.sampledLayout=layout;cmd.sampledSets={};}
    for(uint32_t set=0;set<std::min(n,uint32_t(cmd.sampledSets.size()-first));set++){cmd.sampledSets[first+set]=p[set];}
   }
  }
  else{
   if(customShaders){rememberComputeBindings(cmd,s.devices.at(i->second.first).shaders,layout,first,n,p,offsets,values);}
   if(!T().skinnedModel)return;
   if(!offsets&&p&&first<2&&n<=2-first){
   if(layout!=cmd.computeLayout)cmd.computeSets={};
   cmd.computeLayout=layout;for(uint32_t j=0;j<n;j++)cmd.computeSets[first+j]=p[j];
   }else{cmd.computeLayout={};cmd.computeSets={};}
  }
 });
}

void tintOnCmdBindDescriptorSets(VkCommandBuffer c,VkPipelineBindPoint bp,VkPipelineLayout layout,uint32_t first,uint32_t n,const VkDescriptorSet* p,uint32_t offsets,const uint32_t* values){
 tintCmdBindDescriptorSets.load()(c,bp,layout,first,n,p,offsets,values);
 recordDescriptorSets(c,bp,layout,first,n,p,offsets,values);
}
#ifdef VK_KHR_maintenance6
void recordDescriptorSets2(VkCommandBuffer c,const VkBindDescriptorSetsInfo* info){
 if(!info||!info->descriptorSetCount)return;
 const auto bind=[&](VkPipelineBindPoint bp){
  if(info->layout&&!info->pNext&&info->pDescriptorSets&&(!info->dynamicOffsetCount||info->pDynamicOffsets)){
   recordDescriptorSets(c,bp,info->layout,info->firstSet,info->descriptorSetCount,info->pDescriptorSets,
                        info->dynamicOffsetCount,info->pDynamicOffsets);
   return;
  }
  // Inline layouts (dynamicPipelineLayout) have no restorable VkPipelineLayout.
  // Forget both the resource tracker's old slots and the draw/skin restore recipe.
  const bool compute=bp==VK_PIPELINE_BIND_POINT_COMPUTE;
  const uint64_t empty=0;
  if(T().gpuEnabled())T().bindDescriptors(gpuHandle(c),compute,0,0,&empty,1,nullptr,0);
  tintObserve([&](auto& state){
   auto it=state.commands.find(c);if(it==state.commands.end())return;
   auto& cmd=it->second.second;
   if(compute){
    cmd.computeLayout={};cmd.computeSets={};cmd.computeRestoreUnknown=true;
    cmd.computeRestoreLayout={};cmd.computeRestoreRecipe.reset();cmd.computeRestoreSets={};cmd.computeRestoreOffsets={};
   }else{
    cmd.layout={};cmd.set={};cmd.sampledLayout={};cmd.sampledSets={};
    cmd.boundSetZeroLayout.reset();cmd.graphicsSetsUsed=UINT32_MAX;
    if(cmd.deferred)cmd.deferred->descriptors={};
   }
  });
 };
 if(info->stageFlags&(VK_SHADER_STAGE_ALL_GRAPHICS|VK_SHADER_STAGE_MESH_BIT_EXT|VK_SHADER_STAGE_TASK_BIT_EXT))
  bind(VK_PIPELINE_BIND_POINT_GRAPHICS);
 if(info->stageFlags&VK_SHADER_STAGE_COMPUTE_BIT)bind(VK_PIPELINE_BIND_POINT_COMPUTE);
}
void tintOnCmdBindDescriptorSets2(VkCommandBuffer c,const VkBindDescriptorSetsInfo* info){
 tintCmdBindDescriptorSets2.load()(c,info);recordDescriptorSets2(c,info);
}
void tintOnCmdBindDescriptorSets2KHR(VkCommandBuffer c,const VkBindDescriptorSetsInfo* info){
 tintCmdBindDescriptorSets2KHR.load()(c,info);recordDescriptorSets2(c,info);
}
#endif
void recordVertexBindings(VkCommandBuffer c,uint32_t first,uint32_t n,const VkBuffer* buffers,const VkDeviceSize* offsets,const VkDeviceSize* sizes=nullptr,bool dynamicStride=false){
 if(T().gpuBuffersEnabled()&&buffers&&offsets&&first<32)for(uint32_t j=0;j<std::min(n,32u-first);j++)
  T().bindVertex(gpuHandle(c),first+j,gpuHandle(buffers[j]),offsets[j],sizes?sizes[j]:VK_WHOLE_SIZE);
 if(T().skinnedModel||T().allSkins||T().renderTextures)tintObserve([&](auto& s){auto i=s.commands.find(c);if(i==s.commands.end()||!buffers||!offsets)return;auto& x=i->second.second;
  for(uint32_t j=0;j<n&&first<maxSkinVertexBindings&&j<maxSkinVertexBindings-first;j++){
   x.vertex[first+j]=sizes||dynamicStride?VkBuffer{}:buffers[j];x.vertexOffset[first+j]=offsets[j];}});
}
void skinOnCmdBindVertexBuffers(VkCommandBuffer c,uint32_t first,uint32_t n,const VkBuffer* buffers,const VkDeviceSize* offsets){
 upCmdBindVertexBuffers.load()(c,first,n,buffers,offsets);recordVertexBindings(c,first,n,buffers,offsets);
}
void resourceOnCmdBindVertexBuffers2(VkCommandBuffer c,uint32_t first,uint32_t n,const VkBuffer* b,const VkDeviceSize* o,const VkDeviceSize* sizes,const VkDeviceSize* strides){
 gpuCmdBindVertexBuffers2.load()(c,first,n,b,o,sizes,strides);recordVertexBindings(c,first,n,b,o,sizes,strides);
}
void resourceOnCmdBindVertexBuffers2EXT(VkCommandBuffer c,uint32_t first,uint32_t n,const VkBuffer* b,const VkDeviceSize* o,const VkDeviceSize* sizes,const VkDeviceSize* strides){
 gpuCmdBindVertexBuffers2EXT.load()(c,first,n,b,o,sizes,strides);recordVertexBindings(c,first,n,b,o,sizes,strides);
}
void skinBoundIndex(VkCommandBuffer c,VkBuffer b,VkDeviceSize offset,VkIndexType type,
                    VkDeviceSize size=VK_WHOLE_SIZE,BindIndexRange range=nullptr){
 tintObserve([&](auto& s){auto i=s.commands.find(c);if(i!=s.commands.end()){
  auto& x=i->second.second;x.index=b;x.indexOffset=offset;x.indexType=type;x.indexSize=size;x.indexRange=range;
 }});
}
template<std::atomic<BindIndexRange>& bind>
void resourceOnCmdBindIndexRange(VkCommandBuffer c,VkBuffer b,VkDeviceSize offset,VkDeviceSize size,VkIndexType type){
 const auto range=bind.load();
 range(c,b,offset,size,type);
 T().indexBound(gpuHandle(b),offset,gpuHandle(c),type);
 skinBoundIndex(c,b,offset,type,size,range);
}
void restoreIndexBuffer(VkCommandBuffer command,VkBuffer buffer,VkDeviceSize offset,VkIndexType type,
                        VkDeviceSize size,BindIndexRange range){
 if(range){range(command,buffer,offset,size,type);}
 else{cmdBindIndexBuffer.load()(command,gpuHandle(buffer),offset,type);}
}
void skinForgetBuffer(VkDevice d,VkBuffer buffer){tintObserve([&](auto& s){auto i=s.devices.find(d);if(i==s.devices.end())return;auto& x=i->second.skin;
 invalidateBufferClones(i->second,buffer);
 auto o=x.output.find(buffer);if(o!=x.output.end()){auto b=o->second.buffer;x.retired.push_back(b);x.output.erase(o);}
 for(auto a=x.sharedOutput.begin();a!=x.sharedOutput.end();)if(a->first.first==buffer){x.retired.push_back(a->second.buffer);a=x.sharedOutput.erase(a);}else ++a;
 for(auto a=x.seenOutputs.begin();a!=x.seenOutputs.end();)if(a->first==buffer||a->second.rest==buffer||a->second.weights==buffer)a=x.seenOutputs.erase(a);else ++a;
 for(auto a=x.recordedOrigins.begin();a!=x.recordedOrigins.end();)if(a->first==buffer||a->second.rest==buffer||a->second.weights==buffer)a=x.recordedOrigins.erase(a);else ++a;
 for(auto a=x.submittedOutputs.begin();a!=x.submittedOutputs.end();)if(a->first.first==buffer)a=x.submittedOutputs.erase(a);else ++a;
 for(auto a=x.sourceProfiles.begin();a!=x.sourceProfiles.end();)if(a->first.first==buffer||a->first.second==buffer)a=x.sourceProfiles.erase(a);else ++a;
 for(auto a=x.sourceVersions.begin();a!=x.sourceVersions.end();)if(a->first.first==buffer||a->first.second==buffer)a=x.sourceVersions.erase(a);else ++a;
 for(auto a=x.sourceMisses.begin();a!=x.sourceMisses.end();)if(a->first.first==buffer||a->first.second==buffer)a=x.sourceMisses.erase(a);else ++a;
 for(auto a=x.earlySources.begin();a!=x.earlySources.end();)if(a->first.first==buffer||a->first.second==buffer)a=x.earlySources.erase(a);else ++a;
 for(auto a=x.sharedRemaps.begin();a!=x.sharedRemaps.end();){
  if(std::get<0>(a->first)!=buffer&&std::get<1>(a->first)!=buffer){++a;continue;}
  if(a->second){x.retiredSets.push_back(a->second);}
  a=x.sharedRemaps.erase(a);
 }
 for(auto q=x.remaps.begin();q!=x.remaps.end();){
  if(q->first.first!=buffer&&q->first.second!=buffer){++q;continue;}
  if(q->second){x.retiredSets.push_back(q->second);}
  q=x.remaps.erase(q);
 }
 for(auto& kv:s.commands)if(kv.second.first==d){auto& cmd=kv.second.second;cmd.skinProduced.erase(buffer);
  for(auto a=cmd.skinSources.begin();a!=cmd.skinSources.end();){
   if(a->first==buffer||a->second.rest==buffer||a->second.weights==buffer)a=cmd.skinSources.erase(a);
   else ++a;
  }
  for(auto a=cmd.sharedProduced.begin();a!=cmd.sharedProduced.end();)if(a->first.first==buffer)a=cmd.sharedProduced.erase(a);else ++a;}
 });}
bool skinLayouts(VkDevice d,SkinDevice& s,bool legacy=true){
 auto create=[&](VkDescriptorSetLayout& slot,uint32_t n,VkDescriptorType type){if(slot)return true;std::array<VkDescriptorSetLayoutBinding,4> bindings{};
  for(uint32_t i=0;i<n;i++)bindings[i]={i,type,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
  const VkDescriptorSetLayoutCreateInfo p{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,n,bindings.data()};
  if(tintCreateDescriptorSetLayout.load()(d,&p,nullptr,&slot)==VK_SUCCESS)return true;
  slot={};return false;};
 if(!create(s.storage,4,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)||!create(s.uniform,1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER))return false;
 if(!s.pool){const uint32_t uniforms=legacy?1u:std::max(256u,uint32_t(s.profiles.size()))+maxSkinCountVariants;const VkDescriptorPoolSize sizes[]={{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,uint32_t(4*maxSkinSets)},{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,uniforms}};
  const VkDescriptorPoolCreateInfo p{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,uint32_t(maxSkinSets+uniforms),2,sizes};
  if(tintCreateDescriptorPool.load()(d,&p,nullptr,&s.pool)!=VK_SUCCESS){s.pool={};return false;}}
 if(legacy&&!s.count){const VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,s.pool,1,&s.uniform};
  if(tintAllocateDescriptorSets.load()(d,&a,&s.count)!=VK_SUCCESS){s.count={};return false;}
  const VkDescriptorBufferInfo data{s.input[Count].buffer,0,s.input[Count].size};
  const VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,s.count,0,0,1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,nullptr,&data,nullptr};
  tintUpdateDescriptorSets.load()(d,1,&w,0,nullptr);}
 return true;
}
VkDescriptorSet writeSkinSet(VkDevice device,SkinDevice& s,const std::array<SkinBuffer,SkinStreamCount>& input,
                             const VkDescriptorBufferInfo& palette,const SkinBuffer& output,SkinVertices vertices={}){
 if(s.allocated>=maxSkinSets)return {};
 const auto stream=[&](const SkinBuffer& buffer,VkDeviceSize stride){
  return VkDescriptorBufferInfo{buffer.buffer,vertices.first*stride,vertices.count()?vertices.count()*stride:buffer.size};
 };
 const auto rest=stream(input[Rest],40),weights=stream(input[Weights],32),skinned=stream(output,40);
 if(rest.offset+rest.range>input[Rest].size||weights.offset+weights.range>input[Weights].size||
    skinned.offset+skinned.range>output.size)return {};
 const VkDescriptorSetAllocateInfo p{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,s.pool,1,&s.storage};VkDescriptorSet set{};
 if(tintAllocateDescriptorSets.load()(device,&p,&set)!=VK_SUCCESS)return {};
 ++s.allocated;
 const VkDescriptorBufferInfo info[]={rest,weights,palette,skinned};
 std::array<VkWriteDescriptorSet,4> writes{};for(uint32_t i=0;i<4;i++)writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,i,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,info+i,nullptr};
 tintUpdateDescriptorSets.load()(device,4,writes.data(),0,nullptr);return set;
}
VkDescriptorSet skinSetFor(VkDevice device,SkinDevice& s,VkBuffer original,const VkDescriptorBufferInfo& palette,const SkinBuffer& output){
 const auto key=std::make_pair(original,palette.buffer);auto it=s.remaps.find(key);if(it!=s.remaps.end())return it->second;
 if(!skinLayouts(device,s))return {};
 auto set=writeSkinSet(device,s,s.input,palette,output);if(set)s.remaps.emplace(key,set);return set;
}
struct SkinTail {VkDescriptorSet set{},count{};uint32_t vertices=0;};
void issueSkin(VkCommandBuffer cmd,TintCmd& cstate,VkDescriptorSet set,VkDescriptorSet uniform,const SkinBuffer& out,uint32_t vertices,SkinTail tail={}){
 if(T().hotReload){cstate.pinBuffer(out.buffer);cstate.pin(set);}
 auto barrier=upCmdPipelineBarrier.load();VkBufferMemoryBarrier memory{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,nullptr,VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT,
  VK_ACCESS_SHADER_WRITE_BIT,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,out.buffer,0,out.size};
 barrier(cmd,VK_PIPELINE_STAGE_VERTEX_INPUT_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,0,nullptr,1,&memory,0,nullptr);
 auto bind=tintCmdBindDescriptorSets.load();const VkDescriptorSet own[]={set,uniform};
 bind(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,cstate.computeLayout,0,2,own,0,nullptr);
 upCmdDispatch.load()(cmd,(vertices+63)/64,1,1);
 if(tail.vertices){
  cstate.pin(tail.set);cstate.pin(tail.count);
  const VkDescriptorSet second[]={tail.set,tail.count};
  bind(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,cstate.computeLayout,0,2,second,0,nullptr);
  upCmdDispatch.load()(cmd,(tail.vertices+63)/64,1,1);
 }
 bind(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,cstate.computeLayout,0,2,cstate.computeSets.data(),0,nullptr);
 memory.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;memory.dstAccessMask=VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
 barrier(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,0,0,nullptr,1,&memory,0,nullptr);
 T().skinDispatches.fetch_add(tail.vertices?2:1,std::memory_order_relaxed);
 T().skinModVertices.fetch_add(vertices+tail.vertices,std::memory_order_relaxed);
}
bool skinFits(const SharedSkin& skin,const SkinSource& source,unsigned profile){
 if(skin.mesh->pcMatrixView&&skin.mesh->pcMatrixView!=source.bones){
  T().noteSkinMiss(ms::vkcap::SkinMiss::PaletteLayout);return false;
 }
 if(skin.mesh->requiredBones>source.bones){
  T().skinBoneErrors[profile].store(skin.mesh->requiredBones<<16|source.bones,std::memory_order_relaxed);
  T().noteSkinMiss(ms::vkcap::SkinMiss::Bones);return false;
 }
 if(skin.requireInputEvidence){
  const auto& position=source.restIdentity.hash;
  const auto& blend=source.blendIdentity.hash;
  const bool pc=skin.pcSkinInputs&&position&&blend&&
   (skin.pcSkinInputs->first==*position||skin.pcSkinInputs->first==ms::vkcap::pcVertexHash(*position,source.vertices*40))&&
   (skin.pcSkinInputs->second==*blend||skin.pcSkinInputs->second==ms::vkcap::pcVertexHash(*blend,source.vertices*32));
  const bool explicitMatch=source.inputCatalog==T().registryVersion&&
   std::binary_search(source.verifiedInputs.begin(),source.verifiedInputs.end(),profile);
  if(!pc&&(skin.mesh->pcMatrixView||!explicitMatch)){T().noteSkinMiss(ms::vkcap::SkinMiss::InputEvidence);return false;}
 }
 if(skin.generic()||(skin.originalVertices==source.vertices&&skin.bones==source.bones))return true;
 T().noteSkinMiss(ms::vkcap::SkinMiss::SkinOutput);return false;
}
bool skinOriginLive(VkBuffer output,const SkinSource& source){
 if(!source.vertices)return false;
 if(!T().hotReload)return true;
 const auto& view=source.outputIdentity;
 const auto binding=T().skinBufferView(gpuHandle(output),view.offset,view.bytes,VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
 return binding&&binding->generation==view.generation;
}
void learnSkinAssociation(SkinDevice& skin,const SkinSource& source,unsigned profile){
 if(T().hotReload&&(!source.restIdentity.generation||!source.blendIdentity.generation))return;
 const auto key=std::make_pair(source.rest,source.weights);
 if(T().hotReload){
  const auto inputs=SkinInputPair{source.restIdentity,source.blendIdentity};
  const auto previous=skin.sourceVersions.find(key);
  if(skin.earlySources.erase(key)||(previous!=skin.sourceVersions.end()&&previous->second!=inputs)){
   skin.sourceProfiles.erase(key);
  }
  skin.sourceVersions.insert_or_assign(key,inputs);
 }
 if(skin.sourceProfiles[key].insert(profile).second){T().skinMatches.fetch_add(1,std::memory_order_relaxed);}
}
const ms::Assignment& skinAssignment(SharedGpuSkin& gpu,const SharedSkin& skin,unsigned profile,
                                     const std::shared_ptr<const ms::vkcap::SkinChoiceSnapshot>& choices){
 if(!choices)return skin.variants.defaults;
 if(choices!=gpu.choices){
  gpu.choices=choices;const auto selected=choices->values.find(T().skinMods[profile]);
  gpu.assignment=selected!=choices->values.end()?ms::pick(skin.variants,selected->second):skin.variants.defaults;
 }
 return gpu.assignment;
}
const ms::Assignment& skinAssignment(SharedGpuSkin& gpu,const SharedSkin& skin,unsigned profile){
 return skinAssignment(gpu,skin,profile,std::atomic_load(&T().skinChoices));
}
bool liveLogic(const SharedSkin& skin){
 return skin.logic&&(!skin.animated||skin.frameState.has_value());
}
ms::Assignment warmAssignment(TintDevice& device,const SharedSkin& skin,unsigned profile){
 auto values=skinAssignment(device.skin.profiles[profile],skin,profile);
 if(!liveLogic(skin))return values;
 const auto running=device.logic.find(skin.logic.get());
 const auto saved=running==device.logic.end()?T().logicState(skin.persistFile,skin.logic->mainNs):nullptr;
 const auto app=std::atomic_load(&T().skinChoices);
 const auto& name=T().skinMods[profile];
 for(const auto& [var,allowed]:skin.variants.vars){
  std::optional<float> next;
  if(running!=device.logic.end()){next=running->second.driver.value(var);}
  else if(saved){
   if(app){
    const auto applied=saved->appEdits.find(var);
    if(app->edit(name,var)>(applied==saved->appEdits.end()?0:applied->second))continue;
   }
   auto at=saved->values.find(migoto::namespacedVar(migoto::lower(var),skin.logic->mainNs));
   if(at==saved->values.end()){at=saved->values.find(migoto::lower(var));}
   if(at!=saved->values.end()){next=at->second;}
  }
  if(!next||std::fabs(*next)>1000000||std::floor(*next)!=*next)continue;
  if(std::find(allowed.begin(),allowed.end(),int(*next))!=allowed.end()){values.insert_or_assign(var,int(*next));}
 }
 return values;
}
std::set<unsigned> selectedSkinImages(TintDevice& device,unsigned profile){
 const auto& skin=sharedSkins[profile];
 const auto assignment=warmAssignment(device,skin,profile);
 if(!ms::drawn(skin.replaceWhen,assignment))return {};
 std::set<unsigned> images;
 if(skin.generic()){
  for(const auto& slot:skin.iniDraws){
   for(const auto& row:slot){if(ms::drawn(row.when,assignment)){images.insert(row.images.begin(),row.images.end());}}
  }
 }else{images.insert(skin.images.begin(),skin.images.end());}
 if(skin.frameState){
  images.insert(skin.frameEffectImages.begin(),skin.frameEffectImages.end());
  for(const auto& route:skin.logicPasses)for(const auto& layer:route.convertedLayers){
   images.insert(layer.second.images.begin(),layer.second.images.end());
  }
 }
 images.erase(~0u);
 return images;
}
void requestSkinImages(TintDevice& device,const Profiles& profiles){
 for(unsigned profile:profiles){
  if(profile>=sharedSkins.size()||profile>=device.skin.profiles.size()||device.oversizedSkins.count(profile))continue;
  for(auto id:selectedSkinImages(device,profile)){skinImage(device.upload,id);}
 }
}
void syncSkinLogic(SkinLogic& logic,const SharedSkin& skin,unsigned profile){
 const auto choices=std::atomic_load(&T().skinChoices);
 if(logic.initialized&&choices==logic.choices)return;
 const bool initial=!logic.initialized;
 const auto oldChoices=std::exchange(logic.choices,choices);
 logic.initialized=true;
 const auto& name=T().skinMods[profile];
 const ms::Assignment* app=nullptr;
 if(choices){
  const auto it=choices->values.find(name);
  if(it!=choices->values.end()){app=&it->second;}
 }
 ms::Assignment selected;
 if(app&&!skin.logic->driven&&skin.bundleSession.empty()){
  for(const auto& [var,allowed]:skin.variants.vars){
   const auto value=app->find(var);
   if(value!=app->end()&&std::find(allowed.begin(),allowed.end(),value->second)!=allowed.end()){
    selected.emplace(var,value->second);
   }
  }
 }
 for(const auto& [var,value]:selected){
  const auto edit=choices->edit(name,var);
  const auto applied=logic.appliedEdits.find(var);
  const bool newEdit=edit&&(applied==logic.appliedEdits.end()||applied->second<edit);
  if(initial&&logic.driver.restoredVar(var)&&!newEdit)continue;
  const auto previous=logic.pushed.find(var);
  const bool requested=newEdit&&(!oldChoices||edit!=oldChoices->edit(name,var));
  if((requested||previous==logic.pushed.end()||previous->second!=value)&&logic.driver.set(var,value)&&newEdit){
   logic.appliedEdits.insert_or_assign(var,edit);logic.editsChanged=true;
  }
 }
 logic.pushed=std::move(selected);
}
std::string publicVariableScope(const std::string& name){
 auto at=name.rfind('\\');
 return at==std::string::npos?std::string():migoto::lower(name.substr(0,at));
}
void savePublicLogic(TintDevice& device){
 if(!device.publicLogic||!device.publicLogic->persistDirty)return;
 auto values=device.publicLogic->persistent();
 if(!values.empty()&&!device.publicIni->persistFile.empty()){
  std::string trace;
  if(T().allForms){
   for(const auto& [name,value]:values){
    const auto old=device.observedPersist.find(name);
    if(old==device.observedPersist.end()||old->second==value)continue;
    const auto found=device.observationSources.find(publicVariableScope(name));
    const auto change=name+" old="+std::to_string(old->second)+" new="+std::to_string(value)+
     " present="+std::to_string(device.publicLogic->frameNumber);
    T().noteTextureEvent("vulkan-public-change",change+(found==device.observationSources.end()?
     " cause=unattributed":" last_scope_change="+found->second));
    if(trace.size()<2048)trace+=change+" ";
   }
   device.observedPersist=values;
  }
  T().rememberLogic(device.publicIni->persistFile,{"",std::move(values),{},std::move(trace)},true);
 }
 device.publicLogic->persistDirty=false;
}
void startPublicLogic(migoto::Engine& engine,const PublicIni& program,std::map<std::string,float> saved){
 // The Windows first-run acknowledgement is already complete on Android. The
 // upstream guide commands and their manual keys still run normally.
 constexpr const char* firstRun="$\\gimiv8\\first_run";
 bool saveAcknowledgement=false;
 if(program.bundledGuide&&engine.globals.count(firstRun)){
  const auto previous=saved.find(firstRun);
  saveAcknowledgement=previous==saved.end()||previous->second!=0;
  saved[firstRun]=0;
 }
 engine.start(saved);
 engine.persistDirty|=saveAcknowledgement;
}
std::shared_ptr<migoto::Engine> publicLogic(TintDevice& device,const std::shared_ptr<const PublicIni>& program){
 if(!program)return {};
 if(program!=device.publicIni){
  savePublicLogic(device);
  device.textLayouts.clear();
  device.textPagers.clear();
  auto replacement=std::atomic_exchange(&program->prepared,std::shared_ptr<migoto::Engine>{});
  if(!replacement){
   replacement=std::make_shared<migoto::Engine>();
   replacement->load(program->files,true);
  }
  replacement->cpuBuffers=program->cpuBuffers;
  const auto saved=T().savedLogic(program->persistFile,"");
  startPublicLogic(*replacement,*program,saved.value_or(std::map<std::string,float>{}));
  device.publicIni=program;device.publicLogic=std::move(replacement);device.publicDiagnostics=0;
  device.observationWarnings.clear();device.observationHits.clear();
  device.observationSources.clear();
  device.observedPersist=device.publicLogic->persistent();
 for(const auto* scope:{"global\\tracking","global\\region","global\\healthbar"}){
  if(program->namespaces.count(scope)&&!program->observationScopes.count(scope)){
   T().noteTextureEvent("vulkan-public-observation",std::string(scope)+"：缺少经验证的 Android 观测规则，保留上游默认值或持久值");
  }
 }
 }
 return device.publicLogic;
}
VkImageView attachmentView(migoto::AttachmentRef ref){return reinterpret_cast<VkImageView>(uintptr_t(ref.view));}
bool unknownConditionalRendering(const TintDevice& device){
 return device.conditionalExtension&&(!gpuCmdBeginConditionalRenderingEXT.load()||!gpuCmdEndConditionalRenderingEXT.load());
}
const char* transferScopeError(const TintDevice& device,const TintCmd& command){
 if(command.isolatedPass)return nullptr; // Fresh primary recording owned by the Present backend.
 if(!gpuCmdBeginRenderPass.load()||!gpuCmdEndRenderPass.load()||!upCmdPipelineBarrier.load()||
    !gpuCreateRenderPass.load()||!gpuDestroyRenderPass.load()||!gpuCmdBeginQuery.load()||!gpuCmdEndQuery.load()){
  return "设备缺少可安全截获的 Vulkan 渲染通道或传输入口";
 }
 if(device.transformFeedback)return "当前设备启用了 Vulkan Transform Feedback，通道状态未跟踪";
 if(unknownConditionalRendering(device))return "当前设备的 Vulkan 条件渲染命令未跟踪";
 if(!device.unprotectedPools.count(command.pool)||command.conditionalRendering||command.openQueries||command.queryStateUnknown||
    !graphicsRecordingQueue(device,command)){
  return "当前命令池、查询或条件绘制状态不能拆分渲染通道";
 }
 return nullptr;
}
const char* requestResumePass(TintDevice& device,const TintCmd& command){
 if(command.isolatedPass)return nullptr;
 const ResumeKey key{command.targets.pass,command.targets.passGeneration};
 if(const auto found=device.resumedPasses.find(key);found!=device.resumedPasses.end()){
  auto& pass=*found->second;
  if(!device.targets.resume(command.targets)){
   if(!device.targets.canPreserve(command.targets))return "当前 Vulkan 附件无法通过 STORE / LOAD 保留内容";
   if(!pass.unavailable){pass.expectPreservation(command.targets,device.upload.clock);}
  }
  pass.used=device.upload.clock;
  if(pass.unavailable)return "设备拒绝创建兼容的 Vulkan LOAD 渲染通道";
  if(!pass.handle)return "Vulkan LOAD 渲染通道正在准备";
  if(pass.first&&command.preservedPass!=found->second)
   return "当前通道以 STORE_OP_NONE 开始，等待下一次开始时保留 Vulkan 附件";
  return nullptr;
 }
 ResumeRequest request;
 if(!device.targets.resume(command.targets,&request.resume)){
  auto preservation=device.targets.preserve(command.targets);
  if(!preservation)return "当前 Vulkan 附件无法通过 STORE / LOAD 保留内容";
  request.resume=std::move(preservation->resume);
  request.preservation.emplace(std::move(preservation->first),std::move(preservation->final));
 }
 if(device.resumeRequests.size()>=16)return "等待排队创建 Vulkan LOAD 渲染通道";
 auto pass=std::make_shared<ResumedPass>();
 pass->used=device.upload.clock;
 if(request.preservation){pass->expectPreservation(command.targets,device.upload.clock);}
 device.resumedPasses.emplace(key,std::move(pass));
 device.resumeRequests.emplace(key,std::move(request));
 return "Vulkan LOAD 渲染通道正在准备";
}
const char* checkAttachmentCopy(TintDevice& device,const TintCmd& command,const migoto::Ref& source){
 if(const char* error=transferScopeError(device,command))return error;
 if(!gpuCmdCopyImage.load())return "设备未提供 Vulkan 图像复制命令";
 const auto view=attachmentView(source.attachment);
 const auto* image=device.targets.describe(view,source.attachment.generation);
 if(!image||(!source.attachmentLease&&!device.targets.bound(command.targets,view,source.attachment.generation))){
  return "copy 需要原 framebuffer 的附件或由本后端管理的临时附件";
 }
 if(!(image->usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT))return "copy 的源附件没有 Vulkan TRANSFER_SRC 用途";
 const auto& range=device.targets.views.at(view).range;
 if(range.aspectMask!=attachments::imageAspects(image->format))return "copy 需要完整的图像平面";
 const auto extent=attachments::mipExtent(image->size,range.baseMipLevel);
 const auto& area=command.targets.area;
 if(!range.levelCount||range.levelCount>32||!range.layerCount||
    (!source.attachmentLease&&(range.levelCount!=1||range.layerCount!=1))||
    (!source.attachmentLease&&(area.offset.x||area.offset.y||area.extent.width!=extent.width||area.extent.height!=extent.height))){
  return "copy 需要受管子资源范围或完整覆盖的活动附件";
 }
 return requestResumePass(device,command);
}
bool managedAttachment(const TintDevice& device,const migoto::Ref& ref){
 if(!ref.liveOwner()||!ref.attachmentLease)return false;
 const auto view=attachmentView(ref.attachment);
 const auto found=device.temporaryImageLeases.find(view);
 return found!=device.temporaryImageLeases.end()&&found->second.lock()==ref.attachmentLease&&
        device.targets.describe(view,ref.attachment.generation);
}
void describeRenderTarget(migoto::DrawInfo& draw,TintDevice& device,const TintCmd& command,bool computeImages=false){
 draw.validAttachment=[&device](const migoto::Ref& r){return managedAttachment(device,r);};
 draw.attachmentClears=bool(command.targets.pass);
 if(draw.attachmentClears){
  draw.attachmentAt=[&catalog=device.targets,&recording=command.targets](const std::string& slot){
   std::optional<unsigned> color;
   if(slot!="od"&&slot!="oD"){
    const auto index=std::strtoul(slot.c_str()+1,nullptr,10);
    if(index>=8)return migoto::Ref{};
    color=unsigned(index);
   }
   bool empty=false;
   const auto target=catalog.target(recording,color,&empty);
   if(target)return migoto::Ref::attached({gpuHandle(target->view),target->viewGeneration});
   return migoto::Ref{empty?migoto::Ref::Null:migoto::Ref::None,0,{}};
  };
  draw.backBufferAt=[&catalog=device.targets,&recording=command.targets]{
   const auto current=catalog.backBuffer(recording);
   return current?migoto::Ref::attached({gpuHandle(current->view),current->viewGeneration}):migoto::Ref{};
  };
  draw.allocateAttachment=[&device,&command,computeImages](uint64_t scope,const std::string& name,migoto::AttachmentRef source,
                                                          std::string_view format,bool resolve){
   return requestTemporaryImage(device,command,scope,name,source,format,computeImages||!device.skin.profiles.empty(),resolve);
  };
  draw.checkAttachmentCopy=[&device,&command](const migoto::Ref& source){return checkAttachmentCopy(device,command,source);};
 }
 draw.describeAttachment=[&catalog=device.targets](migoto::AttachmentRef ref)->std::optional<migoto::ImageDimensions>{
  if(const auto* image=catalog.describe(attachmentView(ref),ref.generation)){
   return imageDescription({image->size.width,image->size.height,image->layers,image->mips,0,2,1,
                            image->samples,unsigned(image->format),image->usage});
  }
  return {};
 };
 draw.renderTargetSize=[&catalog=device.targets,&recording=command.targets]() -> std::optional<std::array<uint32_t,2>>{
  const auto current=catalog.target(recording,0);
  if(!current)return {};
  return std::array<uint32_t,2>{current->imageSize.width,current->imageSize.height};
 };
}
void describeDrawBuffers(migoto::DrawInfo& draw,TintDevice& device,const TintCmd& bind,VkCommandBuffer command,
                         const migoto::Engine& logic,const std::map<std::string,IniGeometryAsset>* packed=nullptr,
                         bool compute=false,bool observation=false);
void syncTextureLogic(TintDevice& device,TintDevice::TextureLogic& logic,const TextureProgram& program,unsigned profile,bool original);
void captureNativeEvidence(VkCommandBuffer command,ms::vkcap::EvidenceCall call,bool compute){
 tintObserve([&](auto& state){
  const auto at=state.commands.find(command);
  if(at==state.commands.end())return;
  const auto& bind=at->second.second;
  const auto pipeline=compute?bind.compute:bind.pipeline;
  call.command=gpuHandle(command);call.pipeline=gpuHandle(pipeline);
  if(!T().captureEvidence(call,compute))return;
  const auto& shaders=state.devices.at(at->second.first).shaders;
  ms::vkcap::ShaderDrawSample sample;
  if(const auto stages=shaders.evidenceStages.find(pipeline);stages!=shaders.evidenceStages.end()){
   const auto load=[&](unsigned index,std::string& entry,std::shared_ptr<const std::vector<uint32_t>>& code){
    const auto& stage=stages->second[index];
    if(stage.module){entry=stage.entry;code={stage.module,&stage.module->code};}
   };
   load(0,sample.vertexEntry,sample.vertex);load(1,sample.entry,sample.fragment);load(2,sample.computeEntry,sample.compute);
  }
  if(const auto recipe=shaders.originals.find(pipeline);recipe!=shaders.originals.end()){
   sample.colorFormats.assign(recipe->second->attachments.color.begin(),recipe->second->attachments.color.end());
   sample.subpass=recipe->second->state.subpass;
  }else{sample.subpass=bind.targets.subpass;}
  sample.evidence=std::move(call);
  T().noteEvidence(std::move(sample));
 });
}
void captureNativeEvidence(VkCommandBuffer command,const ms::vkcap::RenderDraw& draw){
 using Call=ms::vkcap::EvidenceCall;
 Call call{};
 if(draw.indirectCall()){
  call.kind=draw.indexed?Call::DrawIndexedIndirect:Call::DrawIndirect;
  const auto& args=draw.indirect;
  call.arguments={args.arguments,args.offset,args.countBuffer,args.countOffset,args.drawCount,args.stride};
  call.indirectEntry=args.entry;
 }else if(draw.multi.active){
  call.kind=draw.indexed?Call::DrawMultiIndexed:Call::DrawMulti;
  call.arguments={draw.multi.drawCount,draw.instances,draw.firstInstance,draw.multi.stride};
 }else{
  call.kind=draw.indexed?Call::DrawIndexed:Call::Draw;
  call.arguments={draw.count,draw.instances,draw.first,uint32_t(draw.baseVertex),draw.firstInstance,0};
 }
 captureNativeEvidence(command,std::move(call),false);
}
std::string observationTrace(const PublicResourceCall::Hit& hit,uint64_t serial,uint64_t frame){
 const auto& id=hit.id;
 const auto& resource=id.resource;
 char text[280];
 std::snprintf(text,sizeof text," pc=%08x android=%08x handle=%llx gen=%llu offset=%llu upload=%llu view_gen=%llu set_gen=%llu mip=%u layer=%u frame=%llu submit_cb=%llu submitted=1 visibility=unknown",
  hit.rule->originalHash.value_or(resource.hash),resource.raw.value_or(resource.hash),
  (unsigned long long)id.handle,(unsigned long long)id.generation,(unsigned long long)id.offset,
  (unsigned long long)id.upload,(unsigned long long)id.viewGeneration,(unsigned long long)id.setGeneration,id.mip,id.layer,
  (unsigned long long)frame,(unsigned long long)serial);
 return hit.rule->section+" slot="+ms::vkcap::resourceSlotName(resource.slot)+text;
}
// This is a submission-order observation, not proof of rasterized pixels.
// Nothing from an abandoned, reset or failed recording is published.
void submitPublicResources(VkQueue queue,VkCommandBuffer command,uint64_t serial){
 std::shared_lock<std::shared_mutex> catalog(T().registryMutex);
 if(!T().publicEnabled||!publicObservers)return;
 tintObserve([&](auto& state){
  const auto cb=state.commands.find(command);
  if(cb==state.commands.end()||!cb->second.second.publicRecording)return;
  const auto q=state.queues.find(queue);
  if(q==state.queues.end()||cb->second.first!=q->second.first)return;
  const auto& recording=*cb->second.second.publicRecording;
  if(recording.version!=T().publicEpoch||recording.program!=publicObservers)return;
  auto& device=state.devices.at(cb->second.first);
  const auto engine=publicLogic(device,recording.program);
  auto warn=[&](const std::string& reason){
   if(device.observationWarnings.size()<32&&device.observationWarnings.insert(reason).second)
    T().noteTextureEvent("vulkan-public-observation",reason);
  };
  if(recording.overflow){warn("公共观察记录超限或版本不一致，放弃本次提交的观察");return;}
  const bool debug=T().allForms.load(std::memory_order_relaxed);
  for(const auto& call:recording.calls){
   const auto& args=call->args;
   migoto::DrawInfo draw;draw.live=true;draw.callerGeometry=args;
   draw.call=call->filters;
   draw.call[args.indexed?"index_count":"vertex_count"]=float(args.count);
   draw.call[args.indexed?"first_index":"first_vertex"]=float(args.first);
   draw.call["instance_count"]=float(args.instances);draw.call["first_instance"]=float(args.firstInstance);
   if(call->extent)draw.renderTargetSize=[size=call->extent]{return size;};
   std::vector<const PublicResourceCall::Hit*> valid;
   for(const auto& hit:call->hits){
    if(!T().observationCurrent(hit.id)){
     if(debug)warn(hit.rule->section+"：提交时资源身份或内容已变化");
     continue;
    }
    const auto& resource=hit.id.resource;
    draw.bindings.try_emplace(ms::vkcap::resourceSlotName(resource.slot),migoto::Ref::game(resource.hash));
    if(hit.rule->commands&&(valid.empty()||valid.back()->rule->section!=hit.rule->section))valid.push_back(&hit);
   }
   for(const auto* hit:valid)draw.shaderLists.push_back(hit->rule->section);
   for(bool post:{false,true})for(auto& hit:valid){
    if(!hit)continue;
    const auto& section=hit->rule->section;
    std::vector<std::pair<std::string,float>> changes;
    const auto reason=engine->observe(section,draw,post,nullptr,debug?&changes:nullptr);
    if(!reason.empty()){warn(section+"："+reason);hit=nullptr;continue;}
    if(!debug)continue;
    if(post&&device.observationHits.size()<512&&device.observationHits.insert(section).second){
     const auto& match=hit->id.resource;
     char hash[9];std::snprintf(hash,sizeof hash,"%08x",match.hash);
     T().noteTextureEvent("vulkan-public-hit",section+" "+ms::vkcap::resourceSlotName(match.slot)+"="+hash);
    }
    if(!changes.empty()){
     const auto trace=observationTrace(*hit,serial,engine->frameNumber);
     for(const auto& [name,before]:changes){
      const auto var=engine->globals.find(name);if(var==engine->globals.end())continue;
      device.observationSources[publicVariableScope(name)]=trace;
      T().noteTextureEvent("vulkan-public-variable",name+" old="+std::to_string(before)+
       " new="+std::to_string(var->second.value)+" "+trace);
     }
    }
   }
  }
 });
}
struct PublicPass {
 VkCommandBuffer command{};
 std::shared_ptr<const PublicIni> program;
 std::optional<migoto::DrawInfo> observed;
 std::vector<std::pair<unsigned,unsigned>> computeRules;
 std::shared_ptr<PublicResourceCall> resourceCall;
 bool begun=false,compute=false;
 bool skipNative=false;
 size_t nativeCalls=0;
 VkBuffer dispatchArguments{};
 VkDeviceSize dispatchOffset=0;
 std::array<uint32_t,3> dispatchGroups{};
 PublicPass(VkCommandBuffer cmd,bool isCompute) noexcept:compute(isCompute){
  command=cmd;
  const uint32_t publicStages=publicObservers?publicObservers->observerStages[compute]:0;
  const bool local=compute&&!computeIniPrograms.empty();
  if(!publicStages&&!local)return;
  const auto enabled=std::atomic_load(&T().activeRenderMods);
  if(!T().publicEnabled&&enabled->empty()&&std::atomic_load(&T().activeSkins)->empty())return;
  try{
   std::array<bool,6> ambiguous{};
   const auto hashes=T().observationShaders(gpuHandle(command),compute,publicStages|(local?uint32_t(VK_SHADER_STAGE_COMPUTE_BIT):0));
   if(local&&hashes[5])if(const auto rules=computeIniPrograms.find(*hashes[5]);rules!=computeIniPrograms.end()){
    for(const auto& [profile,index]:rules->second){
     if(!enabled->count(profile))continue;
     const auto& route=texturePrograms[profile].original->shaders[index].second;
     if(T().observationMatches(gpuHandle(command),true,route.terms)){computeRules.emplace_back(profile,index);}
    }
   }
   for(unsigned stage=compute?5:0;stage<(compute?6u:5u);++stage){
    const auto& hash=hashes[stage];
    if(!hash||!(publicStages&(1u<<stage)))continue;
    const auto& routes=publicObservers->observers[stage];
    const auto found=routes.find(*hash);
    if(found==routes.end())continue;
    for(const auto& route:found->second){
     if(route.terms.size()>1&&!T().observationMatches(gpuHandle(command),compute,route.terms))continue;
     if(!observed){observed.emplace();program=publicObservers;}
     if(route.commands){observed->shaderLists.push_back(route.section);}
     if(route.filter&&!ambiguous[stage]){
      const auto slot=ms::vkcap::resourceSlotName({ResourceKind::Shader,0,1u<<stage});
      const auto [existing,inserted]=observed->call.emplace(slot,*route.filter);
      if(!inserted&&existing->second!=*route.filter){observed->call.erase(existing);ambiguous[stage]=true;}
     }
    }
   }
   if(observed&&observed->shaderLists.empty()){observed.reset();}
   if(!observed&&!computeRules.empty()){observed.emplace();}
   if(observed){std::sort(observed->shaderLists.begin(),observed->shaderLists.end());}
  }catch(...){observed.reset();}
 }
 void run(bool post,std::initializer_list<std::pair<const char*,float>> facts={}) noexcept{
  tintObserve([&](auto& state){
   const auto found=state.commands.find(command);
   if(found==state.commands.end())return;
   if(!post){
    observed->live=true;
    for(const auto& [name,value]:facts){observed->call.emplace(name,value);}
   }
   auto& device=state.devices.at(found->second.first);
   const auto& bind=found->second.second;
   describeRenderTarget(*observed,device,bind);
   const bool canReplay=compute&&bind.compute&&!bind.targets.pass&&!bind.conditionalRendering&&
                        !bind.openQueries&&!bind.queryStateUnknown&&upCmdPipelineBarrier.load();
   const auto run=[&](migoto::Engine& engine,const std::string& rule){
    migoto::Engine::CallerReplay replay;
    const auto reason=engine.observe(rule,*observed,post,canReplay?&replay:nullptr);
    skipNative|=replay.skip;
    for(size_t i=0;i<replay.count;++i){recordDispatch();}
    if(reason.empty())return true;
    auto& warnings=device.observationWarnings;
    const auto message=rule+"："+reason;
    if(warnings.size()<32&&warnings.insert(message).second){T().noteTextureEvent("vulkan-public-observation",message);}
    return false;
   };
   if(program&&!observed->shaderLists.empty()){
    auto engine=publicLogic(device,program);
    describeDrawBuffers(*observed,device,bind,command,*engine,&program->graphicsAssets.buffers,compute,true);
    for(auto rule=observed->shaderLists.begin();rule!=observed->shaderLists.end();){
     if(!run(*engine,*rule)){rule=observed->shaderLists.erase(rule);continue;}
     ++rule;
    }
   }
   for(auto rule=computeRules.begin();rule!=computeRules.end();){
    const auto [profile,index]=*rule;
    const auto& local=texturePrograms[profile];
    auto& logic=device.textureLogic[{textureKey(profile),true}];
    syncTextureLogic(device,logic,local,profile,true);
    describeDrawBuffers(*observed,device,bind,command,logic.engine(),&local.original->buffers,true,true);
    if(run(logic.engine(),local.original->shaders[index].first)){++rule;}else{rule=computeRules.erase(rule);}
   }
   begun=!observed->shaderLists.empty()||!computeRules.empty();
  });
 }
 void draw(const ms::vkcap::RenderDraw& draw) noexcept{
  if(!draw.hasWork()){observed.reset();return;}
  // Indirect / multi-draw counts and conditional execution are not proof of work.
  if(!draw.opaque()&&publicObservers&&publicObservers->observesResources()&&T().publicEnabled){
   try{
    const auto& library=*publicObservers;
    const auto collect=[&](const auto& index,const ms::vkcap::ResourceMatch& identity,uint32_t first,uint64_t upload=0){
     const auto found=index.find(identity.hash);
     if(found==index.end())return;
     for(const auto& route:found->second){
      if((identity.raw&&!upload&&(route.textureOnly||route.slot))||
         (route.textureOnly&&identity.slot.kind!=ResourceKind::Texture)||
         (route.slot&&!(*route.slot==identity.slot)))continue;
      if(!route.matches(draw,first)||(!route.terms.empty()&&
         !T().renderMatches(gpuHandle(command),draw,route.terms,false)))continue;
      auto id=T().observationIdentity(gpuHandle(command),identity);
      if(!id)continue;
      id->upload=upload;
      if(!resourceCall)resourceCall=std::make_shared<PublicResourceCall>();
      resourceCall->hits.push_back({&route,*id});
     }
    };
    if(draw.indexed)for(const auto& index:draw.indices){
     if(!index.observable)continue;
     const ms::vkcap::ResourceMatch hit{{ResourceKind::Index},index.hash,index.raw};
     collect(library.indexObservers,hit,index.first,index.upload);
     collect(library.resourceObservers,hit,index.first,index.upload);
    }
    if(!library.resourceObservers.empty()){
     std::vector<ms::vkcap::ResourceMatch> hits;
     T().boundObservationResources(gpuHandle(command),library.resourceObservers,hits);
     for(const auto& hit:hits)collect(library.resourceObservers,hit,draw.first);
    }
    if(resourceCall){
     auto& hits=resourceCall->hits;
     if(std::none_of(hits.begin(),hits.end(),[](const auto& hit){return hit.rule->commands;})){
      resourceCall.reset();
     }else{
      const auto priority=[&](const std::string& name){
       const auto it=library.priorities.find(name);
       return it!=library.priorities.end()?it->second:0;
      };
      std::stable_sort(hits.begin(),hits.end(),[&](const auto& a,const auto& b){
       const auto x=priority(a.rule->section),y=priority(b.rule->section);
       return x==y?a.rule->section<b.rule->section:x<y;
      });
      resourceCall->args={draw.indexed,draw.count,draw.instances,draw.first,draw.firstInstance,draw.baseVertex};
      if(observed)resourceCall->filters=observed->call;
     }
    }
   }catch(...){resourceCall.reset();}
  }
  if(!observed)return;
  if(draw.indirectCall()){
   run(false,{{"draw_type",draw.indexed?6.f:5.f},{"indirect_offset",float(draw.indirect.offset)}});
   return;
  }
  if(draw.multi.active){
   run(false,{{"instance_count",float(draw.instances)},{"first_instance",float(draw.firstInstance)}});
   return;
  }
  observed->callerGeometry=migoto::DrawArguments{draw.indexed,draw.count,draw.instances,draw.first,draw.firstInstance,draw.baseVertex};
  run(false,{{draw.indexed?"index_count":"vertex_count",float(draw.count)},
             {draw.indexed?"first_index":"first_vertex",float(draw.first)},
             {"instance_count",float(draw.instances)},{"first_instance",float(draw.firstInstance)}});
 }
 void emitted() noexcept{
  if(!resourceCall)return;
  tintObserve([&](auto& state){
   auto at=state.commands.find(command);if(at==state.commands.end())return;
   auto& bind=at->second.second;
   if(bind.conditionalRendering)return;
   auto& device=state.devices.at(at->second.first);
   if(const auto it=device.shaders.originals.find(bind.pipeline);it!=device.shaders.originals.end()){
    const auto& pipeline=*it->second;
    const auto dynamic=[&](VkDynamicState mode){
     return std::find(pipeline.dynamicStates.begin(),pipeline.dynamicStates.end(),mode)!=pipeline.dynamicStates.end();
    };
    if(pipeline.raster.rasterizerDiscardEnable&&!dynamic(VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE))return;
    if(!dynamic(VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT)&&pipeline.viewport.scissorCount==1){
     const VkRect2D* clip=nullptr;
     if(!dynamic(VK_DYNAMIC_STATE_SCISSOR)){
      if(pipeline.scissors.size()==1)clip=&pipeline.scissors.front();
     }else if(bind.deferred&&bind.deferred->scissor)clip=&*bind.deferred->scissor;
     if(clip&&(!clip->extent.width||!clip->extent.height))return;
    }
   }
   if(bind.targets.pass){
    if(!bind.targets.area.extent.width||!bind.targets.area.extent.height)return;
    const auto target=device.targets.target(bind.targets,0);
    if(target)resourceCall->extent=std::array<uint32_t,2>{target->imageSize.width,target->imageSize.height};
   }
   auto& recording=bind.publicRecording;
   if(!recording){
    recording=std::make_shared<PublicRecording>();
    recording->program=publicObservers;recording->version=T().publicEpoch;
   }
   if(recording->program!=publicObservers||recording->version!=T().publicEpoch){recording->overflow=true;return;}
   recording->add(resourceCall);
  });
  resourceCall.reset();
 }
 void dispatch(uint32_t x,uint32_t y,uint32_t z) noexcept{
  if(!observed)return;
  dispatchGroups={x,y,z};
  run(false,{{"draw_type",8.f},{"thread_group_count_x",float(x)},{"thread_group_count_y",float(y)},{"thread_group_count_z",float(z)}});
 }
 void dispatch(VkBuffer buffer,VkDeviceSize offset) noexcept{
  if(!observed)return;
  dispatchArguments=buffer;dispatchOffset=offset;
  run(false,{{"draw_type",9.f},{"indirect_offset",float(offset)}});
 }
 void recordDispatch(){
  if(nativeCalls++){
   constexpr auto stages=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;
   constexpr auto access=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
   const VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,access};
   upCmdPipelineBarrier.load()(command,stages,stages,0,1,&barrier,0,nullptr,0,nullptr);
  }
  if(dispatchArguments){gpuCmdDispatchIndirect.load()(command,dispatchArguments,dispatchOffset);}
  else{upCmdDispatch.load()(command,dispatchGroups[0],dispatchGroups[1],dispatchGroups[2]);}
 }
 ~PublicPass(){if(begun){run(true);}}
};
void otherComputeWrites(VkCommandBuffer command,bool indirect){
 if(!T().hotReload||T().skinMods.empty())return;
 const auto id=gpuHandle(command);
 tintObserve([&](auto& state){
  const auto found=state.commands.find(command);
  if(found==state.commands.end()){T().opaqueComputeWrite(id);return;}
  const auto& cmd=found->second.second;
  const auto& dev=state.devices.at(found->second.first);
  const auto& skin=dev.skin;
  if(const auto known=skin.compute.find(cmd.compute);known!=skin.compute.end()&&known->second==cmd.computeLayout){
   const auto set=skin.sets.find(cmd.computeSets[0]);
   if(set!=skin.sets.end()&&set->second.shape==skinStorage&&(set->second.bits&8)){
    const auto family=dev.families.find(cmd.pool);
    const bool canRecordDirect=T().allSkins&&dev.upload.queued&&family!=dev.families.end()&&
     family->second==dev.upload.usedFamily;
    if(indirect||!canRecordDirect){
     const auto& out=set->second.buffers[3];
     T().updated(id,gpuHandle(out.buffer),out.offset,out.range,nullptr);
    }
    return;
   }
  }
  const auto tracked=skin.descriptorCompute.find(cmd.compute);
  if(tracked!=skin.descriptorCompute.end()){
   const auto layout=dev.shaders.layouts.find(tracked->second);
   if(layout!=dev.shaders.layouts.end()){
    if(layout->second->sets.empty())return;
    if(!cmd.computeRestoreUnknown&&cmd.computeRestoreLayout==tracked->second){T().computeStorageWrites(id);return;}
   }
  }
  T().opaqueComputeWrite(id);
 });
}
void resourceOnCmdDispatchIndirect(VkCommandBuffer command,VkBuffer buffer,VkDeviceSize offset){
 std::shared_lock<std::shared_mutex> catalog(T().registryMutex);
 if(T().inspectShaders&&T().evidenceActive()){
  ms::vkcap::EvidenceCall call{};call.kind=ms::vkcap::EvidenceCall::DispatchIndirect;
  call.arguments={gpuHandle(buffer),offset};captureNativeEvidence(command,std::move(call),true);
 }
 PublicPass observation(command,true);observation.dispatch(buffer,offset);
 if(T().inspectResources){T().observeResources(gpuHandle(command),true);}
 if(observation.skipNative)return;
 otherComputeWrites(command,true);
 if(observation.nativeCalls){observation.recordDispatch();}
 else{gpuCmdDispatchIndirect.load()(command,buffer,offset);++observation.nativeCalls;}
}
void resourceOnCmdDispatchBase(VkCommandBuffer command,uint32_t bx,uint32_t by,uint32_t bz,uint32_t x,uint32_t y,uint32_t z){
 std::shared_lock<std::shared_mutex> catalog(T().registryMutex);
 otherComputeWrites(command,true);
 gpuCmdDispatchBase.load()(command,bx,by,bz,x,y,z);
}
void resourceOnCmdDispatchBaseKHR(VkCommandBuffer command,uint32_t bx,uint32_t by,uint32_t bz,uint32_t x,uint32_t y,uint32_t z){
 std::shared_lock<std::shared_mutex> catalog(T().registryMutex);
 otherComputeWrites(command,true);
 gpuCmdDispatchBaseKHR.load()(command,bx,by,bz,x,y,z);
}
SceneShader identifySceneShader(const customShader::Graphics& pipeline){
 const auto& fragment=pipeline.stages[1];
 if(pipeline.dynamicRendering||!pipeline.attachments.legacyWithoutRateAttachment||!pipeline.depthPresent||
    !pipeline.depth.depthTestEnable||pipeline.samples.rasterizationSamples!=VK_SAMPLE_COUNT_1_BIT||
    !fragment.module||!fragment.entries.empty())return {};
 for(const auto state:pipeline.dynamicStates){
  if(state!=VK_DYNAMIC_STATE_VIEWPORT&&state!=VK_DYNAMIC_STATE_SCISSOR&&
     state!=VK_DYNAMIC_STATE_STENCIL_REFERENCE&&state!=VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR)return {};
 }
 const auto& code=fragment.module->code;
 constexpr std::array<std::string_view,SceneInputCount> names{
  "_CameraNormalsTexture","_CameraAlbedoTexture","_CameraSpecularTexture","_CameraDepthTexture"};
 constexpr std::array<std::string_view,4> fields{
  "_DepthScalerFactor","_ES_SkyWorldUpDir","_ES_SunDirection","_ES_MoonDirection"};
 std::array<uint32_t,SceneInputCount> variables{};
 std::map<std::pair<uint32_t,uint32_t>,unsigned> namedMembers;
 bool depthReplacing=false;
 std::vector<customShader::regex::Instruction> instructions;
 for(size_t at=5;at<code.size();){
  const auto length=code[at]>>16;
  if(!length||length>code.size()-at)return {};
  const customShader::regex::Instruction inst{code.data()+at,length};
  if((inst[0]&0xffff)==SpvOpName){
   const auto name=inst.name(2);
   for(unsigned i=0;i<names.size();++i)if(name==names[i]){
    if(variables[i])return {};
    variables[i]=inst[1];
   }
  }else if((inst[0]&0xffff)==SpvOpMemberName){
   const auto name=inst.name(3);
   for(unsigned i=0;i<fields.size();++i)if(fields[i]==name){namedMembers.emplace(std::make_pair(inst[1],inst[2]),i);}
  }else if(inst.is(SpvOpExecutionMode,3)&&inst[2]==SpvExecutionModeDepthReplacing){depthReplacing=true;}
  instructions.push_back(inst);at+=length;
 }
 if(!variables[SceneDepth]&&namedMembers.size()<3)return {};
 std::map<uint32_t,uint32_t> uniforms,uniformTypes,constants;
 std::set<uint32_t> loaded,sampled;
 for(const auto& inst:instructions){
  const auto opcode=inst[0]&0xffff;
  if(inst.is(SpvOpVariable,4)&&inst[3]==SpvStorageClassUniform){uniforms.emplace(inst[2],inst[1]);}
  if(inst.is(SpvOpTypePointer,4)&&inst[2]==SpvStorageClassUniform){uniformTypes.emplace(inst[1],inst[3]);}
  if(inst.is(SpvOpConstant,4)){constants.emplace(inst[2],inst[3]);}
  if(inst.is(SpvOpLoad,4)){loaded.insert(inst[3]);}
  if(opcode==SpvOpImageSampleImplicitLod||opcode==SpvOpImageSampleExplicitLod){sampled.insert(inst[3]);}
 }
 std::array<bool,4> readFields{};
 for(const auto& inst:instructions){
  const auto opcode=inst[0]&0xffff;
  if((opcode!=SpvOpAccessChain&&opcode!=SpvOpInBoundsAccessChain)||inst.length<5||!loaded.count(inst[2]))continue;
  const auto base=uniforms.find(inst[3]),constant=constants.find(inst[4]);
  if(base==uniforms.end()||constant==constants.end())continue;
  const auto block=uniformTypes.find(base->second);
  if(block==uniformTypes.end())continue;
  const auto field=namedMembers.find({block->second,constant->second});
  if(field!=namedMembers.end()){readFields[field->second]=true;}
 }
 const bool skyReads=readFields[1]&&readFields[2]&&readFields[3];
 try{
  const auto& bindings=fragment.bindings();
  SceneShader result;
  for(unsigned i=0;i<variables.size();++i){
   const auto id=variables[i];
   if(!id)continue;
   unsigned set=~0u,binding=~0u;
   bool sampledValue=false;
   for(const auto& inst:instructions){
    if(inst.is(SpvOpDecorate,4)&&inst[1]==id){
     if(inst[2]==SpvDecorationDescriptorSet){set=inst[3];}
     if(inst[2]==SpvDecorationBinding){binding=inst[3];}
    }else if(inst.is(SpvOpLoad,4)&&inst[3]==id&&sampled.count(inst[2])){sampledValue=true;}
   }
   const auto slot=std::make_pair(set,binding);
   const auto resource=bindings.resources.find(slot);
   if(!sampledValue||set>=8||binding>=tintBindings||resource==bindings.resources.end())return {};
   const auto& image=resource->second;
   if(image.type!=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER||image.count!=1||
      image.dimension!=SpvDim2D||image.arrayed||image.multisampled)return {};
   result.inputs[i]=slot;
  }
  const auto output=[&](unsigned location){
   return bindings.output.count({location,0})!=0;
  };
  const auto anyBlend=std::any_of(pipeline.blends.begin(),pipeline.blends.end(),[](const auto& b){return b.blendEnable;});
  const auto& input=result.inputs;
  if(pipeline.attachments.color.empty()&&pipeline.depth.depthWriteEnable&&!pipeline.depth.stencilTestEnable&&
     pipeline.depth.depthCompareOp==VK_COMPARE_OP_ALWAYS&&depthReplacing&&readFields[0]&&input[SceneDepth]&&
     !input[SceneNormals]&&!input[SceneAlbedo]&&!input[SceneSpecular]){
   result.kind=SceneDraw::DepthCopy;
  }else if(pipeline.attachments.color.size()==2&&
           pipeline.attachments.color[0]==VK_FORMAT_B10G11R11_UFLOAT_PACK32&&
           pipeline.attachments.color[1]==VK_FORMAT_B10G11R11_UFLOAT_PACK32&&!pipeline.depth.depthWriteEnable&&
           !depthReplacing&&pipeline.depth.stencilTestEnable&&output(0)){
   if(!anyBlend&&output(1)&&input[SceneNormals]&&input[SceneAlbedo]&&input[SceneSpecular]&&input[SceneDepth]){
    result.kind=SceneDraw::Directional;
   }else if(anyBlend&&!output(1)&&input[SceneNormals]&&!input[SceneAlbedo]&&input[SceneSpecular]&&input[SceneDepth]){
    result.kind=SceneDraw::Local;
   }else if(!anyBlend&&output(1)&&skyReads&&!input[SceneNormals]&&!input[SceneAlbedo]&&!input[SceneSpecular]&&!input[SceneDepth]&&
            pipeline.depth.front.compareOp==VK_COMPARE_OP_NOT_EQUAL&&pipeline.depth.back.compareOp==VK_COMPARE_OP_NOT_EQUAL&&
            pipeline.depth.front.compareMask&&pipeline.depth.back.compareMask){
    result.kind=SceneDraw::Sky;
   }
  }
  return result;
 }catch(const std::runtime_error&){return {};}
}
const VkDescriptorImageInfo* sceneDescriptor(const TintDevice& device,const TintCmd& command,VkPipelineLayout layout,
                                            customShader::Interface::Slot slot){
 const auto [set,binding]=slot;
 if(set>=command.sampledSets.size()||binding>=tintBindings)return nullptr;
 auto handle=command.sampledLayout==layout?command.sampledSets[set]:VkDescriptorSet{};
 if(set==0&&!handle&&command.layout==layout){handle=command.set;}
 const auto layoutInfo=device.pipelineLayouts.find(layout);
 const auto at=device.sets.find(handle);
 if(layoutInfo==device.pipelineLayouts.end()||at==device.sets.end()||
    at->second.shape!=(set?layoutInfo->second.sets[set]:layoutInfo->second.shape)||
    !(at->second.written&imageMask(at->second)&(1u<<binding)))return nullptr;
 return &at->second.images[binding];
}
SceneImage sceneSample(const TintDevice& device,const TintCmd& command,VkPipelineLayout layout,
                       customShader::Interface::Slot slot,VkImageAspectFlags aspects){
 const auto* descriptor=sceneDescriptor(device,command,layout,slot);
 if(!descriptor)return {};
 const auto view=device.targets.views.find(descriptor->imageView);
 if(view==device.targets.views.end())return {};
 return sceneImage(device.targets,view->first,view->second.generation,aspects);
}
bool sceneSkyStencil(const customShader::Graphics& pipeline,const TintCmd& command){
 const auto dynamic=std::find(pipeline.dynamicStates.begin(),pipeline.dynamicStates.end(),VK_DYNAMIC_STATE_STENCIL_REFERENCE)!=
                    pipeline.dynamicStates.end();
 for(unsigned i=0;i<command.stencilReference.size();++i){
  const auto& stencil=i?pipeline.depth.back:pipeline.depth.front;
  const auto reference=dynamic?command.stencilReference[i]:std::optional(stencil.reference);
  if(!reference||(*reference&stencil.compareMask)!=stencil.compareMask)return false;
 }
 return true;
}
std::optional<NativeSceneDraw> snapshotSceneDraw(const TintDevice& device,const TintCmd& command,
                                                const std::shared_ptr<customShader::Graphics>& source,
                                                const SceneShader& shader,const ms::vkcap::RenderDraw& draw){
 const auto& recipe=*source;
 if(!command.deferred||!recipe.layout||!recipe.layout->push.empty()||device.shaders.descriptorGuard||
    command.deferred->descriptors.layout!=recipe.state.layout||
    recipe.layout->sets.size()>command.deferred->descriptors.sets.size())return {};
 NativeSceneDraw result;
 for(size_t set=0;set<recipe.layout->sets.size();++set){
  if(!command.deferred->descriptors.sets[set])return {};
 }
 for(unsigned role=0;role<shader.inputs.size();++role){
  if(!shader.inputs[role])continue;
  const auto* binding=sceneDescriptor(device,command,recipe.state.layout,*shader.inputs[role]);
  if(!binding||!binding->sampler)return {};
  result.samples[role]=*binding;
  const auto aspects=role==SceneDepth?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT;
  result.images[role]=sceneSample(device,command,recipe.state.layout,*shader.inputs[role],aspects);
  if(!result.images[role])return {};
 }
 for(const auto& binding:recipe.bindings){
  const auto slot=binding.binding;
  if(slot>=command.vertex.size()||!command.vertex[slot])return {};
  result.vertices[slot]=command.vertex[slot];result.offsets[slot]=command.vertexOffset[slot];
 }
 if(draw.indexed){
  if(!command.index||command.indexType==VK_INDEX_TYPE_MAX_ENUM)return {};
  result.index=command.index;result.indexOffset=command.indexOffset;result.indexType=command.indexType;
  result.indexSize=command.indexSize;result.indexRange=command.indexRange;
 }
 for(const auto dynamic:recipe.dynamicStates)switch(dynamic){
  case VK_DYNAMIC_STATE_VIEWPORT:
   if(recipe.viewport.viewportCount!=1||!(command.recordedViewports.known&1)||command.recordedViewports.countSetter)return {};
   result.viewport=command.recordedViewports.values.front();break;
  case VK_DYNAMIC_STATE_SCISSOR:
   if(recipe.viewport.scissorCount!=1||!command.deferred->scissor)return {};
   result.scissor=command.deferred->scissor;break;
  case VK_DYNAMIC_STATE_STENCIL_REFERENCE:
   if(!recipe.depth.stencilTestEnable)break;
   if(!command.stencilReference[0]||!command.stencilReference[1])return {};
   result.stencil=std::array<uint32_t,2>{*command.stencilReference[0],*command.stencilReference[1]};break;
  case VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR:
   if(!command.fragmentRateKnown||device.shaders.alternateFragmentRate||
      fragmentRateTrackingIncomplete.load(std::memory_order_acquire))return {};
   result.rate=command.fragmentRate;break;
  default:return {};
 }
 result.pipeline=command.pipeline;result.recipe=source;result.shader=shader;
 result.targets=command.targets;
 result.descriptors=command.deferred->descriptors;
 result.draw={draw.indexed,draw.count,draw.instances,draw.first,draw.firstInstance,draw.baseVertex};
 return result;
}
void saveSceneDraw(TintDevice& device,TintCmd& command,const std::shared_ptr<customShader::Graphics>& source,
                   const SceneShader& shader,const ms::vkcap::RenderDraw& draw){
 auto& scene=*command.deferred;
 if(scene.replayStateMissing)return;
 constexpr size_t lightLimit=96;
 if(scene.lights.size()>=lightLimit){scene.replayStateMissing=true;return;}
 auto snapshot=snapshotSceneDraw(device,command,source,shader,draw);
 if(!snapshot){scene.replayStateMissing=true;return;}
 if(shader.kind==SceneDraw::DepthCopy){scene.depthCopy=std::move(*snapshot);}
 else if(shader.kind==SceneDraw::Sky){scene.skyState=std::move(*snapshot);}
 else{scene.lights.push_back(std::move(*snapshot));}
}
bool acceptDeferredDraw(TintDevice& device,TintCmd& command,const ms::vkcap::RenderDraw& draw){
 using Pass=DeferredRecording::Pass;
 auto& scene=*command.deferred;
 if(scene.pass==Pass::Geometry||scene.pass==Pass::Between||!draw.count||!draw.instances)return true;
 const auto found=device.shaders.originals.find(command.pipeline);
 if(found==device.shaders.originals.end()||transferScopeError(device,command))return false;
 const auto& recipe=*found->second;
 const auto [cached,inserted]=device.shaders.sceneShaders.try_emplace(command.pipeline);
 if(inserted){cached->second=identifySceneShader(recipe);}
 const auto& shader=cached->second;
 const auto layout=recipe.state.layout;
 const auto sample=[&](unsigned role,VkImageAspectFlags aspects){
  return shader.inputs[role]?sceneSample(device,command,layout,*shader.inputs[role],aspects):SceneImage{};
 };
 const auto depth=sample(SceneDepth,VK_IMAGE_ASPECT_DEPTH_BIT);
 if(scene.pass==Pass::DepthCopy){
  if(scene.depthDraws++||shader.kind!=SceneDraw::DepthCopy||draw.indexed||draw.instances!=1||!(depth==scene.depth))return false;
  saveSceneDraw(device,command,found->second,shader,draw);
  return true;
 }
 if(scene.sky){
  if(shader.kind!=SceneDraw::Other)return false;
  // An unexpected late consumer rules out the sky boundary for this frame.
  try{
   for(const auto& [slot,resource]:recipe.stages[1].bindings().resources){
    if(resource.type!=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER&&resource.type!=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE)continue;
    const auto image=sceneSample(device,command,layout,slot,VK_IMAGE_ASPECT_COLOR_BIT);
    if(image&&std::find(scene.colors.begin(),scene.colors.end(),image)!=scene.colors.end())return false;
   }
  }catch(const std::runtime_error&){return false;}
  return true;
 }
 if(shader.kind==SceneDraw::Sky){
  scene.sky=scene.directional&&sceneSkyStencil(recipe,command);
  if(scene.sky){saveSceneDraw(device,command,found->second,shader,draw);}
  return scene.sky;
 }
 if(!(depth==scene.copiedDepth))return false;
 if(shader.kind==SceneDraw::Directional&&!scene.local){
  std::array<SceneImage,3> inputs{};
  for(unsigned i=0;i<inputs.size();++i){inputs[i]=sample(i,VK_IMAGE_ASPECT_COLOR_BIT);}
  if(inputs[SceneNormals]!=scene.colors[0]||
     !std::is_permutation(inputs.begin(),inputs.end(),scene.colors.begin())||
     (scene.directional&&inputs!=scene.lightInputs))return false;
  scene.lightInputs=inputs;++scene.directional;
  saveSceneDraw(device,command,found->second,shader,draw);return true;
 }
 if(shader.kind==SceneDraw::Local&&scene.directional&&
    sample(SceneNormals,VK_IMAGE_ASPECT_COLOR_BIT)==scene.lightInputs[SceneNormals]&&
    sample(SceneSpecular,VK_IMAGE_ASPECT_COLOR_BIT)==scene.lightInputs[SceneSpecular]){
  ++scene.local;
  saveSceneDraw(device,command,found->second,shader,draw);return true;
 }
 return false;
}
bool observeDeferredDraw(VkCommandBuffer command,const ms::vkcap::RenderDraw& draw){
 if(!deferredDrawScopes.load(std::memory_order_relaxed))return false;
 bool afterSky=false;
 tintObserve([&](auto& state){
  const auto found=state.commands.find(command);
  if(found==state.commands.end())return;
  auto& [device,bind]=found->second;
  if(!bind.deferred)return;
  const bool beforeSky=!bind.deferred->sky;
  if(!acceptDeferredDraw(state.devices.at(device),bind,draw)){bind.deferred.reset();return;}
  afterSky=beforeSky&&bind.deferred->sky&&bind.deferred->transparency&&
   (bind.deferred->layers[0].recorded||bind.deferred->layers[1].recorded);
 });
 return afterSky;
}
void compositeTransparency(VkCommandBuffer command);
struct DeferredNativeCall {
 VkCommandBuffer command;
 bool pending=deferredDrawScopes.load(std::memory_order_relaxed)!=0;
 bool afterSky=false;
 void native(const ms::vkcap::RenderDraw& draw){
  if(pending){afterSky=observeDeferredDraw(command,draw);pending=false;}
 }
 ~DeferredNativeCall(){
  if(afterSky){compositeTransparency(command);}
  if(!pending)return;
  tintObserve([&](auto& state){
   const auto at=state.commands.find(command);
   if(at==state.commands.end())return;
   auto& scene=at->second.second.deferred;
   if(scene&&scene->observingDraws()){scene.reset();}
  });
 }
};
void resourceOnCmdDraw(VkCommandBuffer c,uint32_t n,uint32_t i,uint32_t first,uint32_t instance){
 std::shared_lock<std::shared_mutex> catalog(T().registryMutex);
 if(T().inspectResources)T().observeResources(gpuHandle(c),false);
 const ms::vkcap::RenderDraw draw{false,n,i,first,instance,0};
 if(T().inspectShaders&&T().evidenceActive()){captureNativeEvidence(c,draw);}
 DeferredNativeCall scene{c};
 PublicPass observation(c,false);observation.draw(draw);
 if(T().renderTextures&&renderTextureDraw(c,draw,observation))return;
 observation.emitted();
 scene.native(draw);
 gpuCmdDraw.load()(c,n,i,first,instance);
}
struct PresentFrame {
 uint64_t version=0;
 double seconds=0;
 std::vector<const migoto::Engine*> handled;
 VkDevice device{};
 VkFence submitted{};
 VkSemaphore signal{};
 PresentResult result=PresentResult::Empty;
 uint32_t waitCount=0;
 bool planRejected=false;
 VkStructureType rejectedExtension=VK_STRUCTURE_TYPE_MAX_ENUM;
 std::vector<ms::UiRect> inputRegions;
 std::vector<ms::UiAction> textControls;
 ms::UiInput::Layout inputLayout;
 ::VkResult error=VK_SUCCESS;
 bool ran(const migoto::Engine& engine)const{
  return std::find(handled.begin(),handled.end(),&engine)!=handled.end();
 }
};
void reportPresent(TintDevice& dev,const PresentFrame& frame,bool menuDrawn){
 auto& counts=dev.presentResults;
 ++counts[size_t(frame.result)];
 if(frame.result==PresentResult::Drawn){
  dev.presentMenus+=menuDrawn;
  dev.presentPartial+=frame.planRejected;
  dev.presentZeroWaits+=frame.waitCount==0;
  dev.presentMultiWaits+=frame.waitCount>1;
 }
 if(frame.rejectedExtension!=VK_STRUCTURE_TYPE_MAX_ENUM){dev.presentRejectedExtension=frame.rejectedExtension;}
 const auto now=std::chrono::steady_clock::now();
 if(dev.nextPresentReport.time_since_epoch().count()==0){dev.nextPresentReport=now+std::chrono::seconds(5);}
 if(now<dev.nextPresentReport)return;
 dev.nextPresentReport=now+std::chrono::seconds(5);
 const auto count=[&](PresentResult result){return counts[size_t(result)];};
 if(count(PresentResult::Drawn)||count(PresentResult::Plan)||count(PresentResult::Submit)||
    count(PresentResult::Busy)||count(PresentResult::Sync)){
  T().noteTextureEvent("vulkan-present-frames","drawn="+std::to_string(count(PresentResult::Drawn))+
   " menu="+std::to_string(dev.presentMenus)+" partial="+std::to_string(dev.presentPartial)+
   " empty="+std::to_string(count(PresentResult::Empty))+" sync="+std::to_string(count(PresentResult::Sync))+
   " swapchain="+std::to_string(count(PresentResult::Swapchain))+" busy="+std::to_string(count(PresentResult::Busy))+
   " plan_failed="+std::to_string(count(PresentResult::Plan))+" submit_failed="+std::to_string(count(PresentResult::Submit))+
   " drawn_zero_waits="+std::to_string(dev.presentZeroWaits)+" drawn_multi_waits="+std::to_string(dev.presentMultiWaits)+
   " rejected_extension="+std::to_string(dev.presentRejectedExtension==VK_STRUCTURE_TYPE_MAX_ENUM?0:int(dev.presentRejectedExtension)));
 }
 counts.fill(0);dev.presentMenus=dev.presentPartial=dev.presentZeroWaits=dev.presentMultiWaits=0;
 dev.presentRejectedExtension=VK_STRUCTURE_TYPE_MAX_ENUM;
}
std::shared_ptr<const PublicIni> presentPublicProgram(const ms::vkcap::Profiles& textures,const ms::vkcap::Profiles& skins){
 for(auto profile:textures){
  if(const auto& original=texturePrograms[profile].original;original&&original->publicIni)return original->publicIni;
 }
 for(auto profile:skins){
  if(sharedSkins[profile].publicIni)return sharedSkins[profile].publicIni;
 }
 return T().publicEnabled?publicObservers:nullptr;
}
std::pair<std::shared_ptr<migoto::Engine>,bool> bundleEngine(TintDevice& device,const std::string& session){
 if(session.empty())return {std::make_shared<migoto::Engine>(),false};
 for(auto it=device.bundleLogic.begin();it!=device.bundleLogic.end();){
  if(it->second.expired()){it=device.bundleLogic.erase(it);}else{++it;}
 }
 auto& cached=device.bundleLogic[session];
 if(auto ready=cached.lock())return {std::move(ready),true};
 auto engine=std::make_shared<migoto::Engine>();
 cached=engine;
 return {std::move(engine),false};
}
SkinLogic& skinLogicFor(TintDevice& device,const SharedSkin& skin){
 if(auto previous=device.logic.find(skin.logic.get());previous!=device.logic.end())return previous->second;
 auto [engine,ready]=bundleEngine(device,skin.bundleSession);
 const auto source=liveLogic(skin)?ms::LogicDriver::Source::VulkanModel:ms::LogicDriver::Source::Replay;
 return device.logic.try_emplace(skin.logic.get(),skin.logic,skin.persistFile,skin.effectLibraries,
  source,publicLogic(device,skin.publicIni),skin.bundleSession,std::move(engine),ready).first->second;
}
PresentFrame runPresentPre(VkQueue queue,const VkPresentInfoKHR* info);
auto keyInput(const ms::vkcap::SkinKey& key){
 using Input=migoto::Engine::KeyInput;
 return key.back?Input::Back:key.select>=0?Input::Select:key.hold==1?Input::HoldDown:key.hold==2?Input::HoldUp:Input::Press;
}
void deliverRenderKeys(migoto::Engine& engine,const TextureProgram::Original& original,const std::string& mod,
                       const std::vector<ms::vkcap::SkinKey>& events,ms::vkcap::ModelLogicStatus* report){
 const auto fileOf=[&](const std::string& path){
  return std::find(original.appKeyFiles.begin(),original.appKeyFiles.end(),path);
 };
 for(const auto& event:events){
  if(event.mod!=mod||event.file>=original.appKeyFiles.size())continue;
  const auto it=std::find_if(engine.keys.begin(),engine.keys.end(),[&](const auto& key){
   return key.path==original.appKeyFiles[event.file]&&migoto::lower(key.section())==migoto::lower(event.section);
  });
  if(it!=engine.keys.end()){engine.appKey(*it,keyInput(event),event.select);}
 }
 if(!report)return;
 const auto states=engine.keyStates();
 for(size_t i=0;i<states.size();++i){
  const auto& key=engine.keys[i];
  const auto file=fileOf(key.path);
  if(file==original.appKeyFiles.end())continue;
  const auto& state=states[i];
  report->keys.push_back({key.section(),state.current,state.active,state.matches,size_t(file-original.appKeyFiles.begin())});
 }
}
::VkResult logicOnQueuePresent(VkQueue queue,const VkPresentInfoKHR* info){
 auto pre=runPresentPre(queue,info);
 if(pre.error!=VK_SUCCESS){ms::uiInput().clearCapture();return pre.error;}
 VkPresentInfoKHR replaced{};
 if(pre.signal){
  replaced=*info;
  replaced.waitSemaphoreCount=1;replaced.pWaitSemaphores=&pre.signal;
 }
 const auto result=logicQueuePresent.load()(queue,pre.signal?&replaced:info);
 const bool menuDrawn=!pre.inputRegions.empty();
 if(result==VK_SUCCESS||result==VK_SUBOPTIMAL_KHR){
  ms::uiInput().captureIfCurrent(pre.inputLayout,std::move(pre.inputRegions),std::move(pre.textControls));
 }else{
  ms::uiInput().clearCapture();
  if(pre.submitted&&result!=VK_ERROR_DEVICE_LOST){
   // The game can retire its producer waits immediately when Present is rejected.
   upWaitForFences.load()(pre.device,1,&pre.submitted,VK_TRUE,UINT64_MAX);
  }
  if(pre.signal)tintObserve([&](auto& state){
   const auto device=state.devices.find(pre.device);
   if(device==state.devices.end())return;
   const auto swap=device->second.presentImages.find(info->pSwapchains[0]);
   if(swap==device->second.presentImages.end())return;
   const auto image=swap->second.find(info->pImageIndices[0]);
   if(image!=swap->second.end()&&image->second.rendered==pre.signal){image->second.rejected=true;}
  });
 }
 std::shared_lock<std::shared_mutex> catalog(T().registryMutex);
 if(!T().routesReady.load(std::memory_order_acquire)||(result!=VK_SUCCESS&&result!=VK_SUBOPTIMAL_KHR))return result;
 SkinUses submitted;
 tintObserve([&](auto& state){
  const auto q=state.queues.find(queue);if(q==state.queues.end())return;
  auto& device=state.devices.at(q->second.first);
  if(!device.upload.queued||device.upload.usedFamily!=q->second.second||(T().hotReload&&device.catalogVersion!=T().registryVersion))return;
  T().perf.present();
  submitted.swap(device.submittedSkinUses);
  ++device.renderFrame;
  const bool prepared=pre.device==q->second.first&&pre.version==T().registryVersion;
  const auto seconds=prepared?pre.seconds:std::chrono::duration<double>(std::chrono::steady_clock::now()-device.logicEpoch).count();
  const auto render=std::atomic_load(&T().activeRenderMods);
  const auto active=std::atomic_load(&T().activeSkins);
  if(!render->empty()||!active->empty()){reportPresent(device,pre,menuDrawn);}
  const auto physical=ms::uiInput().frame(device.uiInputSeen);
  const auto shared=publicLogic(device,presentPublicProgram(*render,*active));
  if(shared&&(!prepared||!pre.ran(*shared))){physical.pointer.apply(*shared,0,0);shared->beginFrame(seconds);}
  auto keys=T().takeSkinKeys();
  const bool report=seconds>=device.nextLogicStatus||!keys.empty();
  std::map<std::string,ms::vkcap::ModelLogicStatus> status;
  std::set<const migoto::Engine*> advancedEngines;
  std::map<uint64_t,unsigned> textureKeys;
  for(auto profile:*render){
   const auto key=textureKey(profile);textureKeys.emplace(key,profile);
   const auto& program=texturePrograms[profile];
   auto running=device.textureLogic.find({key,true});
   if(program.original&&!program.original->appKeyFiles.empty()&&running==device.textureLogic.end()){
    running=device.textureLogic.try_emplace({key,true}).first;
   }
   if(program.original&&running!=device.textureLogic.end()){syncTextureLogic(device,running->second,program,profile,true);}
  }
  for(auto it=device.textureLogic.begin();it!=device.textureLogic.end();){
   const auto profile=textureKeys.find(it->first.first);
   if(profile==textureKeys.end()){
    it->second.release();it=device.textureLogic.erase(it);continue;
   }
   auto& logic=it->second;
   const auto& program=texturePrograms[profile->second];
   const auto& name=T().renderMods[profile->second];
   const bool advance=advancedEngines.insert(&logic.engine()).second;
   const bool handlesKeys=advance&&it->first.second&&program.original&&!program.original->appKeyFiles.empty()&&
    (!program.bundleSession.empty()||std::none_of(active->begin(),active->end(),[&](unsigned index){
      return sharedSkins[index].logic&&T().skinMods[index]==name;
     }));
   if(advance){
    if(!prepared||!pre.ran(logic.engine())){physical.pointer.apply(logic.engine(),0,0);}
    physical.dispatch(logic.engine());
    if(handlesKeys){deliverRenderKeys(logic.engine(),*program.original,name,keys,nullptr);}
    logic.engine().frame(seconds,prepared&&pre.ran(logic.engine()));
   }
   if(handlesKeys&&report){
    auto& state=status[name];
    deliverRenderKeys(logic.engine(),*program.original,name,{},&state);
    for(const auto& [var,allowed]:program.vars){
     const auto* found=logic.engine().privateGlobal(var,program.original->mainNs);
     if(found&&std::abs(found->value)<=1000000&&std::floor(found->value)==found->value&&
        std::find(allowed.begin(),allowed.end(),int(found->value))!=allowed.end()){state.variables.emplace(var,int(found->value));}
    }
   }
   if(logic.engine().persistDirty){
    auto values=logic.engine().persistent();
    if(!values.empty()){T().rememberLogic(texturePrograms[profile->second].persistFile,{"",std::move(values)},true);}
    logic.engine().persistDirty=false;
   }
   ++it;
  }
  std::set<const ms::LogicSpec*> advanced;
  for(unsigned profile:*active){
   const auto& skin=sharedSkins[profile];
   if(!skin.logic||advanced.count(skin.logic.get()))continue;
   auto running=device.logic.find(skin.logic.get());
   const auto& name=T().skinMods[profile];
   if(running==device.logic.end()){
    if(!skin.presentDrivenGeometry&&std::none_of(keys.begin(),keys.end(),[&](const auto& key){return key.mod==name;}))continue;
    skinLogicFor(device,skin);
    running=device.logic.find(skin.logic.get());
   }
   advanced.insert(skin.logic.get());
   auto& logic=running->second;
   syncSkinLogic(logic,skin,profile);
   const bool advance=advancedEngines.insert(&logic.driver.core()).second;
   if(advance){
    if(!prepared||!pre.ran(logic.driver.core())){physical.pointer.apply(logic.driver.core(),0,0);}
    physical.dispatch(logic.driver.core());
    for(const auto& key:keys){
     if(key.mod!=name)continue;
     for(const auto& spec:skin.logic->keys){
      if(spec.file!=key.file||spec.section!=key.section)continue;
      logic.driver.input(spec,keyInput(key),key.select);
      break;
     }
    }
    logic.driver.present(seconds,prepared&&pre.ran(logic.driver.core()));
   }
   if(skin.animated&&!skin.frameState){logic.driver.reselect(false);}
   logic.save();
   logic.skinPasses.clear();
   if(report){
    auto& model=status[name];
    const auto states=advance?logic.driver.keyStates():std::vector<migoto::Engine::KeyState>{};
    for(size_t i=0;i<states.size();++i){
     const auto& key=states[i];
     model.keys.push_back({key.name,key.current,key.active,key.matches,skin.logic->keys[i].file});
    }
    for(const auto& [var,allowed]:skin.variants.vars){
     const auto value=logic.driver.value(var);
     if(value&&std::abs(*value)<=1000000&&std::floor(*value)==*value&&
        std::find(allowed.begin(),allowed.end(),int(*value))!=allowed.end()){model.variables.emplace(var,int(*value));}
    }
   }
  }
  for(auto it=device.logic.begin();it!=device.logic.end();){
   if(advanced.count(it->first)){++it;}
   else{
    it->second.save();it->second.release();it=device.logic.erase(it);
   }
  }
  if(shared){
   physical.dispatch(*shared);
   shared->advanceFrame();shared->finishFrame();
   const auto& diagnostics=shared->diag.list;
   for(;device.publicDiagnostics<std::min<size_t>(diagnostics.size(),32);++device.publicDiagnostics){
    const auto& note=diagnostics[device.publicDiagnostics];
    T().noteTextureEvent("vulkan-public-ini",note.where+" "+note.message);
   }
  }
  savePublicLogic(device);
  device.observationSources.clear();
  if(report){device.nextLogicStatus=seconds+0.25;T().publishLogicStatus(std::move(status));}
  if(!skinAnimations.empty()){selectSkinFrames(&device,true);}
 });
 if(!submitted.empty()){
  T().skinUsageSets.fetch_add(submitted.size(),std::memory_order_relaxed);
  T().skinUsedVertices.fetch_add(consumedSkinVertices(submitted),std::memory_order_relaxed);
 }
 return result;
}
struct PreparedSkinJob {
 unsigned profile;
 std::pair<VkBuffer,uint64_t> output;
 VkDescriptorSet set{},count{};
 bool reuseNative=false;
 SkinVertices coverage{};
 SkinTail tail{};
};
SkinVertices packedRowVertices(const ms::VulkanSkinPayload& mesh,ms::Submesh row){
 if(!row.count)return {};
 const SkinVertices full{0,mesh.vertices};
 if(mesh.indexBytes!=2&&mesh.indexBytes!=4)return full;
 const auto count=mesh.indices.size()/mesh.indexBytes;
 if(row.start>count||row.count>count-row.start)return full;
 auto* index=mesh.indices.data()+size_t(row.start)*mesh.indexBytes;
 uint32_t low=mesh.vertices,high=0;
 for(uint32_t i=0;i<row.count;++i,index+=mesh.indexBytes){
  uint32_t value=0;
  std::memcpy(&value,index,mesh.indexBytes);
  low=std::min(low,value);high=std::max(high,value);
 }
 if(high>=mesh.vertices)return full;
 SkinVertices result{low,high+1};
 // Catalog construction only. A single row can index two distant Position
 // streams. Mark every touched workgroup, never inferring a hole from counts.
 if(result.count()<=4096||mesh.vertices>ms::model::maxVertices)return result;
 constexpr uint32_t block=64;
 const auto base=low/block;
 std::vector<uint8_t> used(high/block-base+1);
 index=mesh.indices.data()+size_t(row.start)*mesh.indexBytes;
 for(uint32_t i=0;i<row.count;++i,index+=mesh.indexBytes){
  uint32_t value=0;std::memcpy(&value,index,mesh.indexBytes);
  used[value/block-base]=1;
 }
 uint32_t previous=0;
 for(uint32_t i=1;i<used.size();++i)if(used[i]){
  const auto begin=(base+previous+1)*block,end=(base+i)*block;
  if(end-begin>result.gapEnd-result.gapBegin){result.gapBegin=begin;result.gapEnd=end;}
  previous=i;
 }
 return result;
}
SkinVertices skinVertexDemand(SharedGpuSkin& gpu,const SharedSkin& skin,unsigned profile,
                            const std::shared_ptr<const ms::vkcap::SkinChoiceSnapshot>& choice,
                            std::optional<unsigned> slot={}){
 const SkinVertices full{0,skin.mesh->vertices};
 if(!skin.generic())return full;
 // For live INI, include every packed row the executor can select, including
 // separate TexFx geometry. Dynamic, external VB bindings use their own buffer.
 const auto* rows=&skin.liveVertexBounds;
 if(!skin.logic&&!skin.animated&&!skin.presentDrivenGeometry){
  if(!gpu.vertexAssignment||choice!=gpu.vertexChoices){
   const auto& assignment=skinAssignment(gpu,skin,profile,choice);
   gpu.vertexChoices=choice;
   if(!gpu.vertexAssignment||*gpu.vertexAssignment!=assignment){
    gpu.vertexAssignment=assignment;
    gpu.selectedVertices.assign(skin.iniDraws.size(),{});
    for(size_t i=0;i<skin.iniDraws.size();++i){
     for(const auto& row:skin.iniDraws[i]){
      if(row.range.count&&ms::drawn(row.when,assignment)){
       gpu.selectedVertices[i].include(row.vertices.count()?row.vertices:full);
      }
     }
    }
   }
  }
  rows=&gpu.selectedVertices;
 }
 if(rows->size()!=skin.iniDraws.size())return full;
 if(slot)return *slot<rows->size()?(*rows)[*slot]:full;
 if(rows==&skin.liveVertexBounds&&skin.allLiveVertices)return *skin.allLiveVertices;
 SkinVertices result;
 for(const auto range:*rows){result.include(range);}
 return result;
}
SkinVertices skinStorageWindow(SkinVertices wanted,uint32_t total,VkDeviceSize alignment){
 const SkinVertices full{0,total};
 if(!wanted.count()||!full.covers(wanted))return full;
 // The stock kernel indexes Position, Blend and Output relative to each
 // descriptor. Their strides are 40, 32 and 40 bytes, with a common factor of 8.
 if(alignment&&!(alignment&(alignment-1))){
  const auto step=std::max<VkDeviceSize>(1,alignment/8);
  wanted.first=uint32_t(wanted.first/step*step);
 }else{wanted.first=0;}
 if(wanted.gapEnd>wanted.gapBegin&&alignment&&!(alignment&(alignment-1))){
  const auto step=std::max<VkDeviceSize>(1,alignment/8);
  const auto right=uint32_t(wanted.gapEnd/step*step);
  // Only pay for a second dispatch when a large majority of work disappears.
  if(right>wanted.gapBegin&&right-wanted.gapBegin>=std::max(4096u,wanted.count()/2)){
   wanted.gapEnd=right;
   return wanted;
  }
 }
 wanted.gapBegin=wanted.gapEnd=0;
 return (wanted.count()+63)/64<(total+63)/64?wanted:full;
}
VkDescriptorSet skinCountFor(VkDevice device,TintDevice& dev,uint32_t vertices){
 auto& counts=dev.skin.vertexCounts;
 if(const auto found=counts.find(vertices);found!=counts.end()){
  found->second.used=dev.upload.clock;
  return found->second.set;
 }
 if(counts.size()>=maxSkinCountVariants){dev.skin.countPressure=true;return {};}
 if(!geometryRoom(dev,65536,false)){dev.skin.countPressure=true;return {};}
 SkinBuffer count;
 if(!makeSkinBuffer(device,dev.upload,count,sizeof(vertices),VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,&vertices))return {};
 const VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,dev.skin.pool,1,&dev.skin.uniform};
 VkDescriptorSet set{};
 if(tintAllocateDescriptorSets.load()(device,&alloc,&set)!=VK_SUCCESS){
  releaseSkinBuffer(device,count);return {};
 }
 const VkDescriptorBufferInfo data{count.buffer,0,sizeof(vertices)};
 const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,0,0,1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,nullptr,&data,nullptr};
 tintUpdateDescriptorSets.load()(device,1,&write,0,nullptr);
 counts.emplace(vertices,SkinAllocations::CountBinding{count,set,dev.upload.clock});
 return set;
}
SkinOutput* ensureSharedSkinOutput(VkDevice device,TintDevice& dev,const SkinOutputKey& key,VkDeviceSize size){
 auto& skin=dev.skin;
 auto existing=skin.sharedOutput.find(key);
 if(existing!=skin.sharedOutput.end()&&existing->second.buffer.buffer){
  return existing->second.buffer.size>=size?&existing->second:nullptr;
 }
 if((!T().hotReload&&skin.sharedOutput.size()+skin.retired.size()>=maxSkinOutputs)||!geometryRoom(dev,size+65536))return nullptr;
 auto entry=skin.sharedOutput.try_emplace(key).first;
 if(!makeSkinBuffer(device,dev.upload,entry->second.buffer,size,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_VERTEX_BUFFER_BIT)){
  skin.sharedOutput.erase(entry);return nullptr;
 }
 return &entry->second;
}
std::optional<PreparedSkinJob> prepareSharedSkin(VkDevice device,TintDevice& d,
        const std::array<VkDescriptorBufferInfo,4>& v,const VkDescriptorBufferInfo& count,
        uintptr_t command,unsigned profile,const SkinSource& source){
 auto& s=d.skin;const auto& skin=sharedSkins[profile];auto& p=s.profiles[profile];const auto& mesh=*skin.mesh;
 const auto output=std::make_pair(v[3].buffer,skinKey(profile));
 // Reuse only an identical native output. The original dispatch and all of its consumers see their own buffers.
 if(T().hotReload&&mesh.vertices==source.vertices&&mesh.rest.size()==v[0].range&&mesh.weights.size()==v[1].range&&
    T().equalMappedBuffer(command,gpuHandle(count.buffer),&mesh.vertices,sizeof(mesh.vertices),count.offset)&&
    T().equalMappedBuffer(command,gpuHandle(v[0].buffer),mesh.rest.data(),mesh.rest.size(),v[0].offset)&&
    T().equalMappedBuffer(command,gpuHandle(v[1].buffer),mesh.weights.data(),mesh.weights.size(),v[1].offset)){
  s.sharedOutput.try_emplace(output);
  return PreparedSkinJob{profile,output,{},{},true,{0,mesh.vertices}};
 }
 const auto* buffer=ensureSharedSkinOutput(device,d,output,mesh.rest.size());
 if(!buffer||!skinLayouts(device,s,false))return {};
 if(!p.count){
  const VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,s.pool,1,&s.uniform};
  if(tintAllocateDescriptorSets.load()(device,&a,&p.count)!=VK_SUCCESS){p.count={};return {};}
  const VkDescriptorBufferInfo data{p.input[Count].buffer,0,p.input[Count].size};
  const VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,p.count,0,0,1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,nullptr,&data,nullptr};
  tintUpdateDescriptorSets.load()(device,1,&w,0,nullptr);
 }
 const auto palette=T().skinBufferView(gpuHandle(v[2].buffer),v[2].offset,v[2].range,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
 const auto remapKey=[&](SkinVertices vertices){
  return std::make_tuple(v[3].buffer,v[2].buffer,output.second,v[2].offset,v[2].range,
                                 palette?palette->generation:0,vertices.first,vertices.end);
 };
 const auto bind=[&](SkinVertices vertices)->VkDescriptorSet{
  const auto key=remapKey(vertices);
  if(const auto at=s.sharedRemaps.find(key);at!=s.sharedRemaps.end())return at->second;
  const auto set=writeSkinSet(device,s,p.input,v[2],buffer->buffer,vertices);
  if(set){s.sharedRemaps.emplace(key,set);}
  return set;
 };
 if(T().hotReload){
  const auto choice=std::atomic_load(&T().skinChoices);
  auto vertices=skinStorageWindow(skinVertexDemand(p,skin,profile,choice),mesh.vertices,s.storageAlignment);
  if(vertices.gapEnd>vertices.gapBegin){
   const SkinVertices left{vertices.first,vertices.gapBegin},right{vertices.gapEnd,vertices.end};
   const auto a=skinCountFor(device,d,left.count()),b=skinCountFor(device,d,right.count());
   const auto needed=unsigned(!s.sharedRemaps.count(remapKey(left)))+unsigned(!s.sharedRemaps.count(remapKey(right)));
   if(a&&b&&s.allocated+needed<=maxSkinSets){
    const auto first=bind(left),second=bind(right);
    if(first&&second)return PreparedSkinJob{profile,output,first,a,false,vertices,{second,b,right.count()}};
   }
   vertices.gapBegin=vertices.gapEnd=0;
  }
  if(vertices.count()<mesh.vertices){
   if(const auto uniform=skinCountFor(device,d,vertices.count())){
    if(const auto set=bind(vertices)){return PreparedSkinJob{profile,output,set,uniform,false,vertices};}
   }
  }
 }
 if(const auto set=bind({})){return PreparedSkinJob{profile,output,set,p.count,false,{0,mesh.vertices}};}
 return {};
}
void recordSharedSkin(VkCommandBuffer cmd,TintCmd& state,TintDevice& d,const PreparedSkinJob& job,const SkinSource& source){
 auto& output=d.skin.sharedOutput.at(job.output);
 if(T().hotReload){
  state.pinCatalog(d.skinVersion);
  if(!job.reuseNative){
   state.pin(job.count);
   for(const auto& buffer:d.skin.profiles[job.profile].input){if(buffer.buffer){state.pinBuffer(buffer.buffer);}}
  }
 }
 output.revision=source.revision;output.used=d.upload.clock;output.nativeOutput=job.reuseNative;output.drawn=false;
 state.sharedProduced.insert_or_assign(job.output,SkinProduction{source.revision,job.reuseNative?job.output.first:output.buffer.buffer,job.coverage});
 const auto packed=sharedSkins[job.profile].mesh->vertices;
 T().skinPackedVertices.fetch_add(packed,std::memory_order_relaxed);
 if(job.reuseNative){
  if(d.singleSkinQueue&&source.outputIdentity.revision){
   const VkBufferMemoryBarrier ready{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,
    VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,job.output.first,
    source.outputIdentity.offset,source.outputIdentity.bytes};
   upCmdPipelineBarrier.load()(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
                              0,0,nullptr,1,&ready,0,nullptr);
  }
  T().nativeSkinReused.fetch_add(1,std::memory_order_relaxed);return;
 }
 const auto processed=job.coverage.processed();
 if(processed<packed){
  T().skinTrimmedDispatches.fetch_add(1,std::memory_order_relaxed);
  T().skinSavedVertices.fetch_add(packed-processed,std::memory_order_relaxed);
 }
 issueSkin(cmd,state,job.set,job.count,output.buffer,processed-job.tail.vertices,job.tail);
}
Profiles identifySkinInputs(uintptr_t command,const SkinSource& source,const Profiles& active,
                            const std::shared_ptr<const ms::vkcap::SkinFrameSelection>& frames){
 Profiles profiles;
 const auto position=source.restIdentity.hash,blend=source.blendIdentity.hash;
 if(position&&blend&&!pcSkinProfiles.empty()){
  const std::array<uint32_t,2> positions{*position,ms::vkcap::pcVertexHash(*position,source.vertices*40)};
  const std::array<uint32_t,2> blends{*blend,ms::vkcap::pcVertexHash(*blend,source.vertices*32)};
  for(auto rawPosition:positions)for(auto rawBlend:blends){
   if(auto candidates=pcSkinProfiles.find({rawPosition,rawBlend});candidates!=pcSkinProfiles.end()){
    for(auto profile:candidates->second){if(active.count(profile)){profiles.insert(frames?frames->resolve(profile):profile);}}
   }
  }
 }
 for(auto profile:explicitSkinProfiles){
  if(active.count(profile)&&T().computeMatches(command,sharedSkins[profile].gpuSkinInputs,position,blend)){
   profiles.insert(frames?frames->resolve(profile):profile);
  }
 }
 return profiles;
}
bool sharedSkinLayout(const std::array<VkDescriptorBufferInfo,4>& v,uint32_t groups){
 const auto n=v[0].range/40,bones=v[2].range/64;
 return n&&bones&&n<=ms::model::maxVertices&&bones<=ms::model::maxBones&&
        v[0].range==n*40&&v[1].range==n*32&&v[2].range==bones*64&&v[3].range==v[0].range&&
        groups==(n+63)/64&&v[3].buffer!=v[0].buffer&&v[3].buffer!=v[1].buffer&&v[3].buffer!=v[2].buffer;
}
bool validateSkinDescriptors(uintptr_t cmd,const std::array<VkDescriptorBufferInfo,4>& streams,
                             const VkDescriptorBufferInfo& count,uint32_t groups){
 if(streams[3].offset||count.range!=sizeof(uint32_t)||!sharedSkinLayout(streams,groups))return false;
 std::array<ms::vkcap::ResourceBinding,4> ranges{};
 for(unsigned i=0;i<streams.size();++i){
  const auto& view=streams[i];
  const auto usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|(i==3?VK_BUFFER_USAGE_VERTEX_BUFFER_BIT:0);
  const auto range=T().skinBufferView(gpuHandle(view.buffer),view.offset,view.range,usage);
  if(!range)return false;
  ranges[i]=*range;
 }
 const auto uniform=T().skinBufferView(gpuHandle(count.buffer),count.offset,count.range,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
 if(!uniform)return false;
 for(unsigned i=0;i<3;i++){if(T().skinRangesAlias(ranges[i],ranges[3]))return false;}
 if(T().skinRangesAlias(*uniform,ranges[3]))return false;
 const auto vertices=T().skinCount(cmd,*uniform);
 if(vertices)return *vertices==streams[0].range/40;
 // The verified stock layout predates mapped count tracking. Require a known count
 // for suballocated inputs, where the descriptor size need not equal the logical count.
 return !count.offset&&std::none_of(streams.begin(),streams.end(),[](const auto& stream){return stream.offset!=0;});
}
template<class Dispatch>
void sharedSkinDispatch(VkDevice device,VkCommandBuffer cmd,TintCmd& state,TintDevice& d,const std::array<VkDescriptorBufferInfo,4>& v,
                        const VkDescriptorBufferInfo& count,uint32_t groups,Dispatch&& original,
                        const std::optional<SkinInputPair>& inputs={}){
 auto& s=d.skin;
 if(!sharedSkinLayout(v,groups)){original();return;}
 const unsigned n=unsigned(v[0].range/40),b=unsigned(v[2].range/64);
 const auto command=gpuHandle(cmd);
 SkinSource observed{v[0].buffer,v[1].buffer,n,b,++s.poseRevision};
 const auto active=std::atomic_load(&T().activeSkins);
 const auto key=std::make_pair(observed.rest,observed.weights);
 const auto currentRules=[&](const SkinDevice::SkinRuleCache& entry){
  return entry.catalog==T().registryVersion&&entry.active==active;
 };
 if(auto early=s.earlySources.find(key);early!=s.earlySources.end()&&!currentRules(early->second)){
  s.earlySources.erase(early);s.sourceVersions.erase(key);s.sourceProfiles.erase(key);
 }
 if(T().hotReload&&!active->empty()){
  const auto checked=inputs?*inputs:SkinInputPair{T().skinInput(command,gpuHandle(v[0].buffer),v[0].range,true,v[0].offset),
                                                T().skinInput(command,gpuHandle(v[1].buffer),v[1].range,true,v[1].offset)};
  observed.restIdentity=checked.first;observed.blendIdentity=checked.second;
  const auto version=std::make_pair(observed.restIdentity,observed.blendIdentity);
  if(auto cached=s.sourceVersions.find(key);cached!=s.sourceVersions.end()&&cached->second!=version){
   s.sourceVersions.erase(cached);s.sourceProfiles.erase(key);s.earlySources.erase(key);
  }
 }
 T().skinOutputCaptures.fetch_add(1,std::memory_order_relaxed);
 T().skinOriginalVertices.fetch_add(n,std::memory_order_relaxed);
 if(T().hotReload&&d.skinVersion!=T().skinVersion){
  original();T().updated(command,gpuHandle(v[3].buffer),v[3].offset,v[3].range,nullptr);return;
 }
 auto stale=s.sharedOutput.lower_bound({v[3].buffer,0});
 while(stale!=s.sharedOutput.end()&&stale->first.first==v[3].buffer){
  stale->second.queued=false;state.sharedProduced.erase(stale->first);++stale;
 }
 Profiles candidates;
 const auto frames=skinAnimations.empty()?nullptr:T().recordingSkinFrames(command);
 if(!explicitSkinProfiles.empty()){
  observed.inputCatalog=T().registryVersion;
  for(unsigned profile:explicitSkinProfiles){
   const unsigned current=frames?frames->resolve(profile):profile;
   if(active->count(profile)&&sharedSkins[current].requireInputEvidence&&
      T().computeMatches(command,sharedSkins[profile].gpuSkinInputs,observed.restIdentity.hash,observed.blendIdentity.hash)){
    observed.verifiedInputs.push_back(current);
   }
  }
  std::sort(observed.verifiedInputs.begin(),observed.verifiedInputs.end());
 }
 if(auto learned=s.sourceProfiles.find(key);learned!=s.sourceProfiles.end()){
  for(auto profile:learned->second){if(active->count(profile)){candidates.insert(frames?frames->resolve(profile):profile);}}
 }
 if(!candidates.empty()){T().perf.count(ms::vkcap::RenderPerf::SkinHit);}
 if(candidates.empty()&&T().hotReload&&observed.restIdentity.generation&&observed.blendIdentity.generation){
  const auto checked=SkinInputPair{observed.restIdentity,observed.blendIdentity};
  const bool cacheable=std::none_of(explicitSkinProfiles.begin(),explicitSkinProfiles.end(),[&](unsigned profile){return active->count(profile);});
  const auto prior=s.sourceMisses.find(key);
  if(cacheable&&prior!=s.sourceMisses.end()&&prior->second.inputs==checked&&currentRules(prior->second)){
   T().perf.count(ms::vkcap::RenderPerf::SkinHit);
  }else{
   T().perf.count(ms::vkcap::RenderPerf::SkinMiss);
   auto direct=identifySkinInputs(command,observed,*active,frames);
   if(direct.size()==1){
    requestSkinImages(d,direct);
    candidates.swap(direct);
    if(cacheable){
     s.sourceProfiles[key]=candidates;s.sourceVersions[key]=checked;
     s.earlySources.insert_or_assign(key,SkinDevice::SkinRuleCache{checked,T().registryVersion,active});
    }
    T().earlySkinMatches.fetch_add(1,std::memory_order_relaxed);
    T().noteSkinTime(*candidates.begin(),ms::vkcap::SkinPhase::Association);
   }else if(cacheable){
    if(s.sourceMisses.size()>=4096){s.sourceMisses.erase(s.sourceMisses.begin());}
    s.sourceMisses.insert_or_assign(key,SkinDevice::SkinRuleCache{checked,T().registryVersion,active});
   }
  }
 }
 std::vector<PreparedSkinJob> jobs;
 if(!candidates.empty()){T().originalSkinJobs.fetch_add(1,std::memory_order_relaxed);}
 for(unsigned profile:candidates){
  if(!ensureSkinInputs(device,d,profile))continue;
  const auto& skin=sharedSkins[profile];auto& gpu=s.profiles[profile];
  if(skin.generic()&&!liveLogic(skin)&&!ms::drawn(skin.replaceWhen,skinAssignment(gpu,skin,profile)))continue;
  if(!skinFits(skin,observed,profile))continue;
  if(auto job=prepareSharedSkin(device,d,v,count,command,profile,observed)){jobs.push_back(*job);}
 }
 original();
 T().updated(command,gpuHandle(v[3].buffer),v[3].offset,v[3].range,nullptr);
 observed.outputIdentity=T().skinProducer(command,gpuHandle(v[3].buffer),v[3].offset,v[3].range);
 for(const auto& job:jobs){recordSharedSkin(cmd,state,d,job,observed);}
 if(!skinAnimations.empty()&&!jobs.empty()){
  observed.preparedCatalog=d.skinVersion;
  for(const auto& job:jobs){
   if(sharedSkins[job.profile].animated){observed.preparedProfiles.push_back(job.profile);}
  }
 }
 if(observed.outputIdentity.revision&&observed.restIdentity.generation&&observed.blendIdentity.generation&&
    (s.recordedOrigins.size()<4096||s.recordedOrigins.count(v[3].buffer))){
  s.recordedOrigins.insert_or_assign(v[3].buffer,observed);
 }
 if(state.skinSources.size()<4096||state.skinSources.count(v[3].buffer))state.skinSources.insert_or_assign(v[3].buffer,std::move(observed));
 if(candidates.empty()){T().perf.count(RenderPerf::SkinUnmatched);}
}
void skinOnCmdDispatch(VkCommandBuffer cmd,uint32_t x,uint32_t y,uint32_t z){
 auto dispatch=upCmdDispatch.load();
 std::shared_lock<std::shared_mutex> catalog(T().registryMutex);
 if(T().inspectShaders&&T().evidenceActive()){
  ms::vkcap::EvidenceCall call{};call.kind=ms::vkcap::EvidenceCall::Dispatch;
  call.arguments={x,y,z};captureNativeEvidence(cmd,std::move(call),true);
 }
 PublicPass observation(cmd,true);observation.dispatch(x,y,z);
 bool issued=observation.skipNative;
 auto original=[&]{
  if(issued)return;
  if(observation.nativeCalls){observation.recordDispatch();}
  else{dispatch(cmd,x,y,z);++observation.nativeCalls;}
  issued=true;
 };
 if(T().inspectResources)T().observeResources(gpuHandle(cmd),true);
 if(issued&&!observation.nativeCalls)return;
 otherComputeWrites(cmd,false);
 if(observation.nativeCalls){original();}
 if(!T().skinnedModel){original();return;}
 if(T().allSkins)T().computeDispatches.fetch_add(1,std::memory_order_relaxed);
 if(!T().allSkins&&(x!=132||y!=1||z!=1||!T().tintOn.load(std::memory_order_relaxed))){original();return;}
 struct SkinRequest {
  VkDevice device;
  VkPipeline pipeline;
  std::array<VkDescriptorSet,2> sets;
   std::array<VkDescriptorBufferInfo,4> rawStreams;
   VkDescriptorBufferInfo rawCount;
  std::array<VkDescriptorBufferInfo,4> streams;
  VkDescriptorBufferInfo count;
 };
 std::optional<SkinRequest> pending;
 tintObserve([&](auto& state){auto c=state.commands.find(cmd);if(c==state.commands.end())return;auto& cstate=c->second.second;
  const auto device=c->second.first;auto& d=state.devices.at(device);auto& s=d.skin;auto f=d.families.find(cstate.pool);
  if(!d.upload.queued||(!T().allSkins&&!s.ready)||f==d.families.end()||f->second!=d.upload.usedFamily)return;
  if(T().hotReload){synchronizeCatalog(d);}
  auto pipeline=s.compute.find(cstate.compute);if(pipeline==s.compute.end()||pipeline->second!=cstate.computeLayout)return;
  if(T().allSkins)T().skinKernelDispatches.fetch_add(1,std::memory_order_relaxed);
  auto refused=[&]{if(T().allSkins)T().noteSkinMiss(ms::vkcap::SkinMiss::ComputeDescriptors);};
  const auto a=s.sets.find(cstate.computeSets[0]),b=s.sets.find(cstate.computeSets[1]);
  if(a==s.sets.end()||a->second.shape!=skinStorage){refused();return;}
  const auto& raw=a->second.buffers;
  const auto invalidateOutput=[&]{
   if(!T().allSkins||!(a->second.bits&8)||!raw[3].buffer)return;
   T().updated(gpuHandle(cmd),gpuHandle(raw[3].buffer),raw[3].offset,raw[3].range,nullptr);
   if(cstate.skinSources.size()<4096||cstate.skinSources.count(raw[3].buffer)){
    cstate.skinSources.insert_or_assign(raw[3].buffer,SkinSource{});
   }
  };
  if(b==s.sets.end()||a->second.bits!=15||b->second.shape!=skinUniform||b->second.bits!=1){
   invalidateOutput();refused();return;
  }
  const auto rawCount=b->second.buffers[0];
  auto v=raw;
  auto count=rawCount;
  if(T().allSkins){
   const auto resolveRange=[&](VkDescriptorBufferInfo& view,uint32_t usage){
    if(!view.buffer)return false;
    if(view.range!=VK_WHOLE_SIZE)return true;
    const auto binding=T().skinBufferView(gpuHandle(view.buffer),view.offset,view.range,usage);
    if(!binding)return false;
    view.range=binding->size;return true;
   };
   if(y!=1||z!=1||!resolveRange(count,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)||count.range!=sizeof(uint32_t)||
      !std::all_of(v.begin(),v.end(),[&](auto& view){return resolveRange(view,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);})||
      v[3].offset||!sharedSkinLayout(v,x)){
    invalidateOutput();refused();return;
   }
   const auto active=std::atomic_load(&T().activeSkins);
   const auto n=v[0].range/40,bones=v[2].range/64;
   const bool possible=T().hotReload&&d.skinVersion==T().skinVersion&&
    std::any_of(active->begin(),active->end(),[&](unsigned profile){
     const auto& skin=sharedSkins[profile];
     return !skin.rigid&&skin.mesh->requiredBones<=bones&&
            (skin.generic()||(skin.originalVertices==n&&skin.bones==bones));
    });
   if(!possible){
    sharedSkinDispatch(device,cmd,cstate,d,v,count,x,original,SkinInputPair{});return;
   }
   if(!validateSkinDescriptors(gpuHandle(cmd),v,count,x)){
    // A rejected job may overwrite a range produced earlier in this recording.
    invalidateOutput();refused();return;
   }
   pending=SkinRequest{device,cstate.compute,cstate.computeSets,raw,rawCount,v,count};return;
  }
  if(count.range!=4||count.offset||std::any_of(v.begin(),v.end(),[](const auto& view){return !view.buffer||view.offset!=0;}))return;
  original();
  if(v[0].range!=335880||v[1].range!=268704||v[2].range!=4608||v[3].range!=335880||v[0].buffer==v[3].buffer)return;
  if(!T().skinSource(reinterpret_cast<uintptr_t>(v[0].buffer),v[0].range,0x72b1a301u)||!T().skinSource(reinterpret_cast<uintptr_t>(v[1].buffer),v[1].range,0x21911ac3u))return;
  T().originalSkinJobs.fetch_add(1,std::memory_order_relaxed);
  auto o=s.output.find(v[3].buffer);if(o==s.output.end()){
   if(s.output.size()+s.retired.size()>=maxSkinOutputs)return;
   auto ins=s.output.try_emplace(v[3].buffer);o=ins.first;
   if(!makeSkinBuffer(device,d.upload,o->second.buffer,paimonSkin.rest.size(),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_VERTEX_BUFFER_BIT)){s.output.erase(o);return;}}
  const auto& out=o->second.buffer;auto set=skinSetFor(device,s,v[3].buffer,v[2],out);
  if(!set||!T().tintOn.load(std::memory_order_relaxed))return;
  cstate.skinProduced.insert(v[3].buffer);
  issueSkin(cmd,cstate,set,s.count,out,paimonSkin.vertices);
 });
 if(pending){
  const auto& request=*pending;
  const auto command=gpuHandle(cmd);
  const SkinInputPair inputs{
   T().skinInput(command,gpuHandle(request.streams[0].buffer),request.streams[0].range,true,request.streams[0].offset),
   T().skinInput(command,gpuHandle(request.streams[1].buffer),request.streams[1].range,true,request.streams[1].offset)
  };
  bool recorded=false;
  tintObserve([&](auto& state){
   const auto c=state.commands.find(cmd);
   if(c==state.commands.end()||c->second.first!=request.device)return;
   auto& recording=c->second.second;
   if(recording.compute!=request.pipeline||recording.computeSets!=request.sets)return;
   auto& dev=state.devices.at(request.device);
   const auto storage=dev.skin.sets.find(request.sets[0]),uniform=dev.skin.sets.find(request.sets[1]);
   if(storage==dev.skin.sets.end()||uniform==dev.skin.sets.end()||storage->second.shape!=skinStorage||
      uniform->second.shape!=skinUniform||storage->second.bits!=15||uniform->second.bits!=1)return;
   auto same=[](const VkDescriptorBufferInfo& a,const VkDescriptorBufferInfo& b){
    return a.buffer==b.buffer&&a.offset==b.offset&&a.range==b.range;
   };
   if(!std::equal(request.rawStreams.begin(),request.rawStreams.end(),storage->second.buffers.begin(),same)||
      !same(request.rawCount,uniform->second.buffers[0]))return;
   sharedSkinDispatch(request.device,cmd,recording,dev,request.streams,request.count,x,original,inputs);
   recorded=true;
  });
  if(!recorded){otherComputeWrites(cmd,true);}
 }
 original();
}

bool tintPool(VkDevice device,TintDevice& dev){
 if(dev.pool)return true;
 constexpr auto limit=uint32_t(tintSetLimit*tintBindings);
 const VkDescriptorPoolSize sizes[]={{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,limit},
  {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,limit},{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,limit},
  {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,limit},{VK_DESCRIPTOR_TYPE_SAMPLER,limit},{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,limit},
  {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,limit}};
 const VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
                                       uint32_t(tintSetLimit),(T().renderTextures||T().allSkins)?uint32_t(std::size(sizes)):1u,sizes};
 if(tintCreateDescriptorPool.load()(device,&info,nullptr,&dev.pool)==VK_SUCCESS)return true;
 dev.pool={};return false;
}
VkDescriptorSet tintClone(VkDevice d,TintDevice& dev,TintSet& target,TintImg* image,unsigned part,const TintViews& overrides,
                         const TintSamplers& samplers={},TintCmd* command=nullptr,const TintBuffers& buffers={},
                         uint32_t temporaryViews=0){
 const bool preset=std::any_of(overrides.begin(),overrides.end(),[](auto view){return bool(view);})||
                   std::any_of(buffers.begin(),buffers.end(),[](const auto& buffer){return bool(std::get<0>(buffer));});
 if(!preset&&!image)return {};
 const auto generation=image?image->generation:0;
 if(target.textureCache.size()>=tintSetLimit){target.textureCache.clear();}
 auto& saved=preset?target.textureCache[{overrides,samplers,buffers,temporaryViews}]:target.cache.at(part);
 if(auto clone=dev.clones.find(saved.set);clone!=dev.clones.end()&&clone->second.valid&&saved.generation==generation&&clone->second.serial==saved.serial){
  clone->second.used=dev.upload.clock;
  if(command){command->pin(saved.set);}
  return saved.set;
 }
 const auto count=tintSlotCount(target.shape);
 const auto slots=writtenMask(target),sampled=imageMask(target);
 if(dev.allocated>=tintSetLimit)return {};
 for(unsigned i=0;i<count;i++){
  if((overrides[i]||(!preset&&i==0))&&!(temporaryViews&(1u<<i))&&
     target.images[i].imageLayout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)return {};
 }
 for(uint32_t i=0;i<count;i++){
  if((sampled&(1u<<i))&&(!target.images[i].imageView||!target.images[i].sampler))return {};
 }
 if(!tintPool(d,dev))return {};
 auto& layout=dev.ownedLayouts[target.shape];
 if(!layout){std::array<VkDescriptorSetLayoutBinding,tintBindings> b{};
  uint32_t bindings=0;
  for(uint32_t i=0;i<count;i++){
   if(!(slots&(1u<<i)))continue;
   const auto [type,stages]=target.mixed?target.mixed->bindings[i]:std::make_pair(VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,tintSlotStages(target.shape,i));
   b[bindings++]={i,type,1,stages,nullptr};
  }
  const VkDescriptorSetLayoutCreateInfo p{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,bindings,b.data()};
  if(tintCreateDescriptorSetLayout.load()(d,&p,nullptr,&layout)!=VK_SUCCESS){layout={};return {};}}
 VkImageView unused{};auto& view=preset?unused:image->colored.at(part);
 if(!preset&&!view){if(dev.ownedViews.size()>=tintSetLimit)return {};auto ci=image->info;auto a=ci.components.a;
  ci.components=part?VkComponentMapping{VK_COMPONENT_SWIZZLE_ONE,VK_COMPONENT_SWIZZLE_ZERO,VK_COMPONENT_SWIZZLE_ONE,a}:
                      VkComponentMapping{VK_COMPONENT_SWIZZLE_ZERO,VK_COMPONENT_SWIZZLE_ONE,VK_COMPONENT_SWIZZLE_ZERO,a};
  // Reserve the bookkeeping slot before calling the driver so a failed allocation cannot leak a view.
  dev.ownedViews.emplace_back(ci.image,VkImageView{});
  if(tintCreateImageView.load()(d,&ci,nullptr,&view)!=VK_SUCCESS){view={};dev.ownedViews.pop_back();return {};}
  dev.ownedViews.back().second=view;
 }
 const VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,dev.pool,1,&layout};VkDescriptorSet set{};
 if(tintAllocateDescriptorSets.load()(d,&a,&set)!=VK_SUCCESS)return {};
 ++dev.allocated;
 auto images=target.images;if(!preset)images[0].imageView=view;
 else for(unsigned b=0;b<count;b++){
  if(overrides[b]){
   images[b].imageView=overrides[b];
   if(temporaryViews&(1u<<b)){images[b].imageLayout=VK_IMAGE_LAYOUT_GENERAL;}
  }
  if(samplers[b]){images[b].sampler=samplers[b];}
 }
 std::array<VkWriteDescriptorSet,tintBindings> writes{};
 std::array<VkDescriptorBufferInfo,tintBindings> bufferInfos{};
 std::array<VkBuffer,tintBindings> usedBuffers{};
 uint32_t filled=0;
 for(uint32_t i=0;i<count;i++){
  if(!(slots&(1u<<i)))continue;
  const auto type=target.mixed?target.mixed->bindings[i].first:VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  const bool hasImage=(sampled&(1u<<i))!=0;
  if(!hasImage){
   const auto [buffer,offset,size]=buffers[i];
   bufferInfos[i]=buffer?VkDescriptorBufferInfo{buffer,offset,size}:target.buffers.at(i);
   usedBuffers[i]=bufferInfos[i].buffer;
  }
  writes[filled++]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,i,0,1,type,hasImage?&images[i]:nullptr,hasImage?nullptr:&bufferInfos[i],nullptr};
 }
 tintUpdateDescriptorSets.load()(d,filled,writes.data(),0,nullptr);
 TintViews views{};TintSamplers usedSamplers{};
 for(size_t i=0;i<views.size();i++){views[i]=images[i].imageView;usedSamplers[i]=images[i].sampler;}
 const auto serial=++dev.cloneSerial;
 TintDevice::Clone clone{};
 clone.serial=serial;clone.used=dev.upload.clock;
 std::copy(views.begin(),views.end(),clone.views.begin());
 std::copy(usedSamplers.begin(),usedSamplers.end(),clone.samplers.begin());
 std::copy(usedBuffers.begin(),usedBuffers.end(),clone.buffers.begin());
 dev.clones.insert_or_assign(set,clone);
 saved={set,generation,serial};
 if(command){command->pin(set);}
 return set;
}
TintSet* boundTintSet(TintDevice& device,const TintCmd& state){
 auto p=device.pipelines.find(state.pipeline);
 if(p==device.pipelines.end()||p->second!=state.layout)return nullptr;
 auto layout=device.pipelineLayouts.find(state.layout);
 if(layout==device.pipelineLayouts.end())return nullptr;
 auto set=device.sets.find(state.set);
 if(set==device.sets.end()||set->second.shape!=layout->second.shape||set->second.written!=writtenMask(set->second))return nullptr;
 return &set->second;
}
VkSampler clampSampler(VkDevice d,TintDevice& dev,VkSampler sampler){
 auto at=dev.samplers.find(sampler);if(at==dev.samplers.end())return {};
 auto info=at->second;
 if(info.addressModeU==VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE&&info.addressModeV==VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE)return sampler;
 if(auto existing=dev.clamped.find(sampler);existing!=dev.clamped.end())return existing->second;
 if(dev.ownedSamplers.size()>=tintSetLimit)return {};
 info.addressModeU=info.addressModeV=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
 VkSampler replacement{};
 if(tintCreateSampler.load()(d,&info,nullptr,&replacement)!=VK_SUCCESS)return {};
 dev.ownedSamplers.push_back(replacement);dev.clamped.emplace(sampler,replacement);
 return replacement;
}
std::string textureCheck(uint32_t value){return "vkcheck"+std::to_string(value);}
bool srgbSampled(VkFormat f){
 if(f>=VK_FORMAT_ASTC_4x4_UNORM_BLOCK&&f<=VK_FORMAT_ASTC_12x12_SRGB_BLOCK){return (f-VK_FORMAT_ASTC_4x4_UNORM_BLOCK)%2==1;}
 switch(f){
  case VK_FORMAT_R8_SRGB:case VK_FORMAT_R8G8_SRGB:case VK_FORMAT_R8G8B8_SRGB:case VK_FORMAT_B8G8R8_SRGB:
  case VK_FORMAT_R8G8B8A8_SRGB:case VK_FORMAT_B8G8R8A8_SRGB:case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
  case VK_FORMAT_BC1_RGB_SRGB_BLOCK:case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:case VK_FORMAT_BC2_SRGB_BLOCK:
  case VK_FORMAT_BC3_SRGB_BLOCK:case VK_FORMAT_BC7_SRGB_BLOCK:case VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK:
  case VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK:case VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK:return true;
  default:return false;
 }
}
std::optional<uint32_t> textureRouteStart(VkCommandBuffer command,const ms::vkcap::RenderDraw& draw,const TextureRoute& rule){
 if(draw.opaque()&&(rule.first>=0||rule.firstVertex>=0||rule.count>=0||rule.vertices>=0||rule.baseVertex||rule.total||rule.limit>=0||
                    (draw.indirectCall()&&(rule.instances>=0||rule.firstInstance>=0))))return {};
 const int64_t first=draw.indexed?rule.first:rule.firstVertex,count=draw.indexed?rule.count:rule.vertices;
 if(draw.indexed?(rule.firstVertex>=0||rule.vertices>=0):(rule.first>=0||rule.count>=0))return {};
 if(count>=0&&draw.count!=count)return {};
 if((rule.instances>=0&&draw.instances!=rule.instances)||(rule.firstInstance>=0&&draw.firstInstance!=rule.firstInstance)||
    (rule.baseVertex&&(!draw.indexed||draw.baseVertex!=*rule.baseVertex)))return {};
 if(rule.ib){
  if(draw.opaque())return draw.indexed&&T().boundResource(gpuHandle(command),{ResourceKind::Index},false)==rule.ib&&
                           T().renderMatches(gpuHandle(command),draw,rule.terms)?
                           std::optional<uint32_t>(0):std::nullopt;
  if(!draw.indexed||draw.instances!=1||draw.baseVertex)return {};
  for(const auto& index:draw.indices){
   if(index.hash!=*rule.ib||(first>=0&&index.first!=first)||(rule.total&&rule.total!=index.total))continue;
   if(rule.limit>=0&&uint64_t(index.first)+draw.count>uint64_t(rule.limit))continue;
   return index.first;
  }
  return {};
 }
 if(first>=0&&draw.first!=first)return {};
 return T().renderMatches(gpuHandle(command),draw,rule.terms)?std::optional<uint32_t>(draw.first):std::nullopt;
}
void syncTextureLogic(TintDevice& device,TintDevice::TextureLogic& logic,const TextureProgram& program,unsigned profile,bool original){
 const bool initial=!logic.initialized;
 std::map<std::string,float> saved;
 if(initial){
  auto [engine,ready]=bundleEngine(device,original?program.bundleSession:std::string{});
  logic.instance=std::move(engine);
  saved=T().savedLogic(program.persistFile,"").value_or(std::map<std::string,float>{});
  if(original){
   if(!ready){
    logic.engine().linkPublic(publicLogic(device,program.original->publicIni));
    logic.engine().load(program.original->files,true);
   }
   logic.engine().publicOverrides.insert(program.original->publicOverrides.begin(),program.original->publicOverrides.end());
   logic.engine().preparedCopies.insert(program.original->copies.begin(),program.original->copies.end());
  }else{logic.engine().load({{"",program.ini}});}
  if(!ready)logic.engine().start(saved);
  logic.initialized=true;
 }
 if(original&&!program.bundleSession.empty())return; // The author INI owns the shared namespaces.
 const auto choices=std::atomic_load(&T().skinChoices);
 if(!initial&&choices==logic.choices)return;
 logic.choices=choices;
 auto wanted=program.defaults;
 std::set<std::string> explicitVars;
 if(choices){
  const auto mod=choices->values.find(T().renderMods[profile]);
  if(mod!=choices->values.end())for(const auto& [key,value]:mod->second){
   auto found=program.vars.find(key);
   if(found!=program.vars.end()&&std::find(found->second.begin(),found->second.end(),value)!=found->second.end()){
    wanted[key]=value;explicitVars.insert(key);
   }
  }
 }
 for(const auto& [key,value]:wanted){
  const auto pushed=logic.pushed.find(key);
  if(pushed==logic.pushed.end()||pushed->second!=value){
   if(auto* var=logic.engine().privateGlobal(key,original?program.original->mainNs:"")){
    if(initial&&saved.count(var->name)&&!explicitVars.count(key)){continue;}
    if(var->value!=float(value)){
     var->value=float(value);
     if(var->flags&migoto::VarPersist){logic.engine().persistDirty=true;}
    }
   }
  }
 }
 logic.pushed=std::move(wanted);
}
struct ParameterUpdate {
 VkBuffer staging{};
 VkImage image{};
 ms::Bytes values;
 void record(VkCommandBuffer command)const{
  constexpr auto all=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,transfer=VK_PIPELINE_STAGE_TRANSFER_BIT;
  constexpr auto queue=VK_QUEUE_FAMILY_IGNORED;
  constexpr auto sampled=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  constexpr auto destination=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  const VkBufferMemoryBarrier buffer{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_READ_BIT,
                                       VK_ACCESS_TRANSFER_WRITE_BIT,queue,queue,staging,0,values.size()};
  VkImageMemoryBarrier layout{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_READ_BIT,
   VK_ACCESS_TRANSFER_WRITE_BIT,sampled,destination,queue,queue,image,{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}};
  const auto barrier=upCmdPipelineBarrier.load();
  barrier(command,all,transfer,0,0,nullptr,1,&buffer,1,&layout);
  gpuCmdUpdateBuffer.load()(command,staging,0,values.size(),values.data());
  const VkBufferMemoryBarrier ready{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,
                                     VK_ACCESS_TRANSFER_READ_BIT,queue,queue,staging,0,values.size()};
  barrier(command,transfer,transfer,0,0,nullptr,1,&ready,0,nullptr);
  const VkBufferImageCopy copy{0,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{},{uint32_t(values.size()/16),1,1}};
  upCmdCopyBufferToImage.load()(command,staging,image,destination,1,&copy);
  layout.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;layout.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
  layout.oldLayout=destination;layout.newLayout=sampled;
  barrier(command,transfer,all,0,0,nullptr,0,nullptr,1,&layout);
 }
};
struct ShaderViewports {
 std::vector<VkViewport> original,positive;
 PFN_vkCmdSetViewportWithCount countSetter=nullptr;
 const char* prepare(const customShader::Variant& shader,const RecordedViewports& command,
                     const std::optional<std::array<uint32_t,2>>& requested={}){
  if(requested&&!(shader.viewportWithCount||shader.positiveViewports))return "set_viewport 需要可恢复的动态视口";
  const bool withCount=shader.viewportWithCount;
  countSetter=withCount?command.countSetter:nullptr;
  if(!withCount&&!shader.positiveViewports)return nullptr;
  const auto n=withCount?command.count:shader.positiveViewports;
  if(!n||n>32||(command.known&(UINT32_MAX>>(32-n)))!=(UINT32_MAX>>(32-n)))return "HLSL VS 的动态视口尚未完整记录";
  const auto end=command.values.begin()+n;
  if(requested&&(n!=1||!(*requested)[0]||!(*requested)[1]))return "set_viewport 仅支持单个已知视口";
  if(!requested&&std::none_of(command.values.begin(),end,[](const auto& v){return v.height<0;}))return nullptr;
  if(withCount?!countSetter:!tintCmdSetViewport.load()){
   return "缺少恢复 Vulkan 动态视口的命令";
  }
  original.assign(command.values.begin(),end);
  positive=original;
  if(requested){positive[0]={0,0,float((*requested)[0]),float((*requested)[1]),0,1};return nullptr;}
  for(auto& v:positive){if(v.height<0){v.y+=v.height;v.height=-v.height;}}
  return nullptr;
 }
 void apply(VkCommandBuffer command,bool mod)const{
  const auto& views=mod?positive:original;
  if(views.empty())return;
  const auto n=uint32_t(views.size());
  if(countSetter){countSetter(command,n,views.data());}
  else{tintCmdSetViewport.load()(command,0,n,views.data());}
 }
};
struct TransparencyDraw;
struct TextureDraw {
 struct Binding {
  uint32_t index;VkDescriptorSet original,replacement;TintViews views;TintSamplers samplers;TintBuffers buffers;
  VkPipelineLayout extraLayout{};
  uint32_t temporaryViews=0;
 };
 struct VertexBinding {unsigned slot;VkBuffer original,replacement;VkDeviceSize originalOffset,replacementOffset;};
 struct IndexBinding {
  VkBuffer original,replacement;VkDeviceSize originalOffset;
  VkIndexType originalType,replacementType;
  VkDeviceSize originalSize;
  BindIndexRange originalRange;
 };
 struct FirstImage {unsigned set,binding,id;};
 VkPipelineLayout layout{};
 VkPipeline pipeline{},originalPipeline{};
 std::vector<Binding> bindings;
 std::vector<VertexBinding> vertices;
 std::optional<IndexBinding> index;
 std::vector<FirstImage> firstImages;
 bool writesStorage=false;
 std::optional<ParameterUpdate> parameters{};
 ShaderViewports viewports{};
 std::shared_ptr<const TransparencyDraw> transparency{};
 unsigned profile=0,ui=0;
 bool skip=false,originalIni=false,transparencyOnly=false;
};
VkSampler iniSampler(VkDevice device,ShaderPipelines& shaders,const std::pair<VkFilter,VkSamplerAddressMode>& key){
 if(const auto at=shaders.samplers.find(key);at!=shaders.samplers.end())return at->second;
 if(!tintCreateSampler.load())return {};
 VkSamplerCreateInfo info{};
 info.sType=VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;info.minFilter=info.magFilter=key.first;
 info.mipmapMode=key.first==VK_FILTER_LINEAR?VK_SAMPLER_MIPMAP_MODE_LINEAR:VK_SAMPLER_MIPMAP_MODE_NEAREST;
 info.addressModeU=info.addressModeV=info.addressModeW=key.second;info.maxLod=VK_LOD_CLAMP_NONE;
 VkSampler sampler{};
 if(tintCreateSampler.load()(device,&info,nullptr,&sampler)!=VK_SUCCESS)return {};
 shaders.samplers.emplace(key,sampler);
 return sampler;
}
VkDescriptorSet extraShaderSet(VkDevice device,TintDevice& dev,ShaderPipelines::Cached& pipeline,
                               const ShaderPipelines::Cached::Values& values,TintCmd& command){
 if(pipeline.descriptors.size()>=tintSetLimit){pipeline.descriptors.clear();}
 auto& saved=pipeline.descriptors[values];
 if(auto at=dev.clones.find(saved.set);at!=dev.clones.end()&&at->second.valid&&at->second.serial==saved.serial){
  at->second.used=dev.upload.clock;command.pin(saved.set);return saved.set;
 }
 if(dev.allocated>=tintSetLimit||!tintPool(device,dev))return {};
 const auto& shader=pipeline.variant;
 const VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,dev.pool,1,&shader.setLayout};
 VkDescriptorSet set{};
 if(tintAllocateDescriptorSets.load()(device,&allocate,&set)!=VK_SUCCESS)return {};
 TintDevice::Clone clone{};clone.serial=++dev.cloneSerial;clone.used=dev.upload.clock;
 std::array<VkDescriptorImageInfo,customShader::maxExtraDescriptors> images{};
 std::array<VkDescriptorBufferInfo,customShader::maxExtraDescriptors> buffers{};
 std::array<VkWriteDescriptorSet,customShader::maxExtraDescriptors> writes{};
 for(unsigned i=0;i<shader.extra.size();i++){
  const auto& desc=shader.extra[i];
  const auto& [view,sampler,buffer,range,layout,texels]=values[i];
  clone.views[i]=view;clone.samplers[i]=sampler;clone.buffers[i]=buffer;
  images[i]={sampler,view,layout==VK_IMAGE_LAYOUT_UNDEFINED?VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:layout};buffers[i]={buffer,0,range};
  writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,desc.binding,desc.element,1,desc.resource.type,
             view||sampler?&images[i]:nullptr,buffer&&!texels?&buffers[i]:nullptr,texels?&texels:nullptr};
 }
 tintUpdateDescriptorSets.load()(device,uint32_t(shader.extra.size()),writes.data(),0,nullptr);
 dev.clones.emplace(set,clone);++dev.allocated;
 saved={set,0,clone.serial};command.pin(set);
 return set;
}
IniGeometryAsset shaderParameters(TintDevice& device,ms::Bytes data){
 auto& cache=device.shaders.parameters;
 auto at=cache.find(data);
 if(at==cache.end()){
  if(cache.size()>=128)return {};
  auto pending=std::make_shared<IniGeometry>();pending->bytes=data;
  at=cache.emplace(std::move(data),ShaderPipelines::Params{pending,device.upload.clock}).first;
 }
 at->second.used=device.upload.clock;
 const auto& asset=at->second.data;
 if(!device.iniBuffers.count(asset)&&std::find(device.warmIniBuffers.begin(),device.warmIniBuffers.end(),asset)==device.warmIniBuffers.end()){
  device.warmIniBuffers.push_back(asset);
 }
 return at->second.data;
}
struct RegexDraw {
 VkPipeline pipeline{};
 TextureDraw::Binding descriptor{};
 bool hdr=false,report=false;
 unsigned channels=0;
 std::shared_ptr<const TransparencyDraw> transparency{};
};
bool texFxOutline(TintDevice& device,VkPipeline pipeline){
 const auto found=device.shaders.originals.find(pipeline);
 if(found==device.shaders.originals.end())return false;
 auto& source=*found->second;
 if(!source.texFxOutline){
  source.texFxOutline=false;
  const auto& fragment=source.stages[1];
  if(fragment.module&&customShader::regexGbuffer(source.attachments.color)){
   try{
    source.texFxOutline=bool(customShader::regex::Patch(fragment.module->code,fragment.entry).outlineSite().at);
   }catch(const std::runtime_error&){}
  }
 }
 return *source.texFxOutline;
}
const customShader::ShaderPtr& regexShader(unsigned effect,bool guarded=false){
 const auto definitions=[](bool withGuard){
  std::array<customShader::ShaderPtr,customShader::regex::CompositionFallback> out{};
  for(unsigned i=0;i<out.size();i++){
   if(withGuard&&!customShader::regex::materialEffect(i+1))continue;
   auto shader=std::make_shared<customShader::Shader>();
   shader->version=nextShaderVersion.fetch_add(1,std::memory_order_relaxed);
   shader->regexEffect=i+1;
   shader->guardedCoverage=withGuard;
   out[i]=std::move(shader);
  }
  return out;
 };
 static const auto standard=definitions(false);
 if(!guarded)return standard.at(effect-1);
 static const auto guardedDefinitions=definitions(true);
 return guardedDefinitions.at(effect-1);
}
// Only a full ordinary Component draw owns the mask across its entire range.
// A paired T may describe just a subrange, or still require material confirmation.
bool coveredMaterial(const migoto::ShaderRegexInputs& input){
 return input.transparency&&!input.transparentLayer()&&input.transparencyMatches.empty()&&
        input.textures[0].kind==migoto::Ref::Mod;
}
template<class Image>
RegexDraw planShaderRegex(VkDevice device,TintDevice& dev,TintCmd& bind,const migoto::ShaderRegexInputs& input,
                         const std::string& mod,Image image,bool flippedUv=false,
                         const std::vector<customShader::ShaderPtr>& states={},
                         const std::shared_ptr<const customShader::RenderTarget>& target={},CompositionToken composition={}){
 using namespace customShader::regex;
 if(!input)return {};
 const auto* guard=composition?findCompositionUniform(bind,composition):nullptr;
 if(composition&&!guard)return {};
 const auto recipe=dev.shaders.originals.find(bind.pipeline);
 const bool layer=input.transparentLayer();
 const bool hdr=recipe!=dev.shaders.originals.end()&&customShader::regexHdr(recipe->second->attachments.color);
 if(recipe!=dev.shaders.originals.end()&&!hdr&&!customShader::regexGbuffer(recipe->second->attachments.color)){
  auto& source=*recipe->second;
  if(!source.reportedRegexAttachments){
   source.reportedRegexAttachments=true;
   std::string formats;
   for(const auto format:source.attachments.color){formats+=(formats.empty()?"":",")+std::to_string(format);}
   T().noteTextureEvent("vulkan-shader-regex",mod+" 当前通道未适配，subpass="+std::to_string(source.state.subpass)+
                        "，颜色附件=["+formats+"]");
  }
  return {};
 }
 auto note=[&](unsigned effect,const std::string& reason){
  auto& seen=dev.shaders.regexReports;
  if(seen.size()<256&&seen.emplace(bind.pipeline,effect,reason).second){
   T().noteTextureEvent("vulkan-shader-regex",mod+(outlineEffect(effect)?" 描边：":" 材质效果：")+reason);
  }
 };
 if(layer&&!target){note(Bloom,"TexFx 透明层缺少离屏附件");return {};}
 if(target&&recipe!=dev.shaders.originals.end()){
  if(const auto* error=customShader::regexTargetError(*recipe->second,target->layout,layer)){
   note(Bloom,error);return {};
  }
 }
 const bool hsv=input.hsvEnabled();
 const bool hasMask=input.textures[0].kind==migoto::Ref::Mod;
 const bool hasOutline=input.textures[1].kind==migoto::Ref::Mod;
 const bool scalar=input.params[3]!=0;
 if(!hdr&&!layer&&!target&&(hasMask||(input.params[3]>0.f&&input.params[3]<1.f))){
  requestDeferredObservation(dev,bind);
 }
 const bool scalarCoverage=input.params[3]==1.f||(guard&&scalar);
 const unsigned activeChannels=(hasMask&&input.params[1]!=0?emissiveChannel:0)|
                               (hasMask&&input.params[2]!=0?bloomChannel:0)|
                               (hasMask&&hsv?hsvChannel:0)|(hasMask||scalar||layer?cutoutChannel:0);
 unsigned outline=flippedUv?OutlineFlipped:Outline;
 if(hasMask){outline=hasOutline?(flippedUv?OutlineMaskFlipped:OutlineMask):OutlineCutout;}
 else if(scalar){outline=hasOutline?(flippedUv?OutlineScalarFlipped:OutlineScalar):OutlineScalarCutout;}
 const bool front=input.params[4]==-20.f;
 const unsigned layerShader=hasMask?(front?FrontLayer:BackLayer):(front?FrontScalarLayer:BackScalarLayer);
 const bool layerOutline=layer&&texFxOutline(dev,bind.pipeline);
 if(layerOutline&&!input.suppressLayerOutline()){
  note(OutlineLayerDiscard,"当前参数不允许在透明层裁掉描边");return {};
 }
 for(const unsigned effect:{layer?0u:outline,layer?(layerOutline?unsigned(OutlineLayerDiscard):layerShader):
                                        hasMask?unsigned(Bloom):unsigned(ScalarCutout)}){
  if(!effect)continue;
  const bool isOutline=outlineEffect(effect);
  if(guard&&isOutline)continue;
  if(!layer&&(isOutline?!hasMask&&!hasOutline&&!scalar:!hasMask&&!scalarCoverage))continue;
  if(hdr&&(isOutline||!(activeChannels&(emissiveChannel|hsvChannel|cutoutChannel))))continue;
  ShaderPipelines::Cached* shader=nullptr;
  std::string reason;
  auto combined=states;
  combined.push_back(regexShader(effect,guard!=nullptr));
  const auto pipeline=queueShaderPipeline(dev,bind.pipeline,std::move(combined),reason,shader,target);
  if(!pipeline){note(effect,reason);continue;}
  const auto& variant=shader->variant;
  if(effect==OutlineLayerDiscard){
   bind.pinPipeline(pipeline);
   note(effect,"透明层描边裁切管线就绪");
   return {pipeline};
  }
  const auto channels=variant.regexChannels&activeChannels;
  if(!isOutline&&!channels){note(effect,"当前着色器缺少请求效果的数据流");continue;}
  if(bind.graphicsSetsUsed>variant.set){note(effect,"独立描述符槽与原版绑定冲突");continue;}
  const auto samplerFor=[&](unsigned binding) -> VkSampler {
   if(isOutline||binding==outlineBinding)return iniSampler(device,dev.shaders,{VK_FILTER_LINEAR,VK_SAMPLER_ADDRESS_MODE_REPEAT});
   const auto roles=dev.textureSlots.find(bind.pipeline);
   if(roles==dev.textureSlots.end()||!roles->second[0])return {};
   const auto& role=*roles->second[0];
   if(role.set>=bind.sampledSets.size()||role.binding>=tintBindings)return {};
   const auto layout=shader->source->state.layout;
   auto set=bind.sampledLayout==layout?bind.sampledSets[role.set]:VkDescriptorSet{};
   if(role.set==0&&!set&&bind.layout==layout){set=bind.set;}
   const auto descriptors=dev.sets.find(set);
   if(descriptors==dev.sets.end()||!(imageMask(descriptors->second)&(1u<<role.binding)))return {};
   return descriptors->second.images[role.binding].sampler;
  };
  ShaderPipelines::Cached::Values values{};
  const char* pending=nullptr;
  for(size_t i=0;i<variant.extra.size();i++){
   const auto binding=variant.extra[i].binding;
   if(binding==maskBinding||binding==outlineBinding){
    const unsigned slot=binding==maskBinding?0:1;
    const auto& ref=input.textures[slot];
    const auto asset=image(slot,ref.resource);
    const auto view=asset?skinImage(dev.upload,*asset):VkImageView{};
    const auto sampler=samplerFor(binding);
    if(!view){pending=asset?"效果贴图正在上传":"转换包没有对应的效果贴图";break;}
    if(!sampler){pending="原版纹理采样器不可用";break;}
    values[i]={view,sampler,{},0,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,{}};
    continue;
   }
   if(binding==compositionBinding&&guard){
    values[i]={{},{},guard->gpu.buffer,CompositionUniform::size,VK_IMAGE_LAYOUT_UNDEFINED,{}};
    continue;
   }
   if(binding!=paramsBinding){pending="无法绑定 ShaderRegex 参数";break;}
   auto snapshot=input.params;
   // Private material uniform only. x70 selected the layer on the CPU and
   // is unused by the ordinary material shader. Keep the author's INI intact.
   if(effect==Bloom)snapshot[4]=coveredMaterial(input)?1.f:0.f;
   snapshot[0]=std::fmod(std::trunc(std::max(0.f,snapshot[0])),16.f);
   if(!hsv)std::fill(snapshot.begin()+5,snapshot.end(),0.f);
   ms::Bytes bytes(sizeof(snapshot));
   std::memcpy(bytes.data(),snapshot.data(),bytes.size());
   const auto params=shaderParameters(dev,std::move(bytes));
   const auto gpu=dev.iniBuffers.find(params);
   if(gpu==dev.iniBuffers.end()||!gpu->second.buffer){pending="INI 参数快照正在上传";break;}
   values[i]={{},{},gpu->second.buffer,gpu->second.size,VK_IMAGE_LAYOUT_UNDEFINED,{}};
   bind.pinBuffer(gpu->second.buffer);
  }
  if(pending){note(effect,pending);continue;}
  const auto set=extraShaderSet(device,dev,*shader,values,bind);
  if(!set){note(effect,"独立描述符暂不可用");continue;}
  bind.pinPipeline(pipeline);
  if(layer){
   note(effect,front?"透明正面覆盖率管线就绪":"透明反面覆盖率管线就绪");
  }else if(isOutline){
   note(effect,hasOutline?"自定义描边管线就绪":"描边裁切管线就绪");
  }else if(hsv){
   note(effect,(channels&hsvChannel)?"HSV 局部变色管线就绪":"当前着色器的 HSV 颜色输入未识别");
  }else if((channels&(emissiveChannel|bloomChannel))==0){
   note(effect,"红通道裁切管线就绪");
  }else{
   note(effect,hdr?"HDR 自发光管线就绪":"自发光／辉光管线就绪");
  }
  return {pipeline,{variant.set,{},set,{},{},{},variant.layout},hdr,false,channels};
 }
 return {};
}
struct AttachmentTransferScope {
 VkFramebuffer framebuffer{};
 VkRect2D area{};
 std::shared_ptr<const ResumedPass> resume;
 void restore(VkCommandBuffer command)const{
  const VkRenderPassBeginInfo restart{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,resume->handle,framebuffer,area,0,nullptr};
  gpuCmdBeginRenderPass.load()(command,&restart,VK_SUBPASS_CONTENTS_INLINE);
 }
};
struct RecordedOutputBinding {
 AttachmentTransferScope scope;
 void record(VkCommandBuffer command)const{
  constexpr auto access=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
  constexpr auto stages=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
  const VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,access,access};
  upCmdPipelineBarrier.load()(command,stages,stages,0,1,&barrier,0,nullptr,0,nullptr);
  scope.restore(command);
 }
};
// CopyResource preserves bytes, including for UNORM/SRGB views of the same DXGI format family.
bool attachmentCopyCompatible(VkFormat src,VkFormat dst){
 if(src==dst)return true;
 const auto family=[](VkFormat f){
  switch(f){
   case VK_FORMAT_R8G8B8A8_SRGB:return VK_FORMAT_R8G8B8A8_UNORM;
   case VK_FORMAT_B8G8R8A8_SRGB:return VK_FORMAT_B8G8R8A8_UNORM;
   default:return f;
  }
 };
 return family(src)==family(dst);
}
struct BranchImage {
 VkImageView src{},dst{};
 VkExtent2D size{};
 VkClearColorValue color{};
 bool valid()const{return dst&&size.width&&size.height&&uint64_t(size.width)*size.height<=0x7fffffff;}
};
struct RecordedAttachmentCopy {
 VkImage source{},destination{};
 VkImageSubresourceRange range{};
 VkExtent3D extent{};
 VkImageLayout sourceLayout=VK_IMAGE_LAYOUT_UNDEFINED;
 AttachmentTransferScope scope;
 std::shared_ptr<const void> lease;
 std::shared_ptr<const void> sourceLease;
 bool resolve=false;
 BranchImage storage{};
 void record(VkCommandBuffer command)const{
  const auto allAccess=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
  constexpr auto all=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,transfer=VK_PIPELINE_STAGE_TRANSFER_BIT;
  constexpr auto read=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,write=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  const std::array<VkImageMemoryBarrier,2> before{{
   {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,allAccess,VK_ACCESS_TRANSFER_READ_BIT,sourceLayout,read,
    VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,source,range},
   {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,allAccess,VK_ACCESS_TRANSFER_WRITE_BIT,VK_IMAGE_LAYOUT_UNDEFINED,write,
    VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,destination,range}
  }};
  const auto barrier=upCmdPipelineBarrier.load();
  barrier(command,all,transfer,0,0,nullptr,0,nullptr,uint32_t(before.size()),before.data());
  // Preserve subresource indices. Depth and stencil use separate copy
  // regions but share one layout transition for the complete view.
  if(resolve){
   const VkImageSubresourceLayers plane{VK_IMAGE_ASPECT_COLOR_BIT,range.baseMipLevel,range.baseArrayLayer,range.layerCount};
   const VkImageResolve region{plane,{},plane,{},extent};
   gpuCmdResolveImage.load()(command,source,read,destination,write,1,&region);
  }else{
   std::array<VkImageCopy,64> regions;
   unsigned count=0;
   for(uint32_t mip=0;mip<range.levelCount;++mip){
    const auto size=attachments::mipExtent({extent.width,extent.height},mip);
    for(const auto aspect:{VK_IMAGE_ASPECT_COLOR_BIT,VK_IMAGE_ASPECT_DEPTH_BIT,VK_IMAGE_ASPECT_STENCIL_BIT}){
     if(!(range.aspectMask&aspect))continue;
     const VkImageSubresourceLayers plane{VkImageAspectFlags(aspect),range.baseMipLevel+mip,range.baseArrayLayer,range.layerCount};
     regions[count++]={plane,{},plane,{},{size.width,size.height,1}};
    }
   }
   gpuCmdCopyImage.load()(command,source,read,destination,write,count,regions.data());
  }
  auto after=before;
  after[0].srcAccessMask=VK_ACCESS_TRANSFER_READ_BIT;after[0].dstAccessMask=allAccess;
  after[0].oldLayout=read;after[0].newLayout=sourceLayout;
  after[1].srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;after[1].dstAccessMask=allAccess;
  after[1].oldLayout=write;after[1].newLayout=VK_IMAGE_LAYOUT_GENERAL;
  barrier(command,transfer,all,0,0,nullptr,0,nullptr,uint32_t(after.size()),after.data());
 }
};
ResourceBinding capturedBuffer(const migoto::BufferRef& ref){
 return {ResourceKind::Constant,ref.handle,ref.offset,ref.size,ref.generation};
}
VkBuffer bufferHandle(const migoto::BufferRef& ref){return reinterpret_cast<VkBuffer>(uintptr_t(ref.handle));}
std::optional<VkBufferUsageFlags> iniBufferView(const TintDevice& device,const migoto::Ref& ref){
 if(!ref.buffer)return {};
 if(ref.kind==migoto::Ref::Game)return T().bufferUsage(capturedBuffer(ref.buffer));
 if(ref.kind==migoto::Ref::Buffer){
  const auto found=device.temporaryBuffersByHandle.find(bufferHandle(ref.buffer));
  if(!ref.liveOwner()||found==device.temporaryBuffersByHandle.end()||!(found->second->reference.buffer==ref.buffer)||
     found->second->reference.bufferLease!=ref.bufferLease)return {};
  return found->second->usage;
 }
 if(ref.kind==migoto::Ref::Mod&&ref.bufferLease){
  const auto asset=std::static_pointer_cast<const IniGeometry>(ref.bufferLease);
  const auto gpu=device.iniBuffers.find(asset);
  if(gpu!=device.iniBuffers.end()&&gpu->second.buffer==bufferHandle(ref.buffer)&&gpu->second.size==ref.buffer.size&&
     gpu->second.generation==ref.buffer.generation&&!ref.buffer.offset)return iniBufferUsage(*asset);
 }
 return {};
}
migoto::ResourceAllocation requestTemporaryBuffer(TintDevice& device,const TintCmd& command,uint64_t scope,
                                                   const std::string& name,uint64_t size,VkBufferUsageFlags usage,
                                                   uint32_t stride,bool initialize,uint32_t misc){
 if(!device.unprotectedPools.count(command.pool)||!graphicsRecordingQueue(device,command)){
  return {{},"临时 Buffer 需要已跟踪的非受保护 Vulkan 图形队列"};
 }
 if(!size||size>gpuBudget)return {{},"Vulkan Buffer 字节数超过设备预算"};
 usage|=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
 TemporaryBufferKey key{scope,name,size,usage,stride,initialize,misc};
 auto found=device.temporaryBuffers.find(key);
 if(found==device.temporaryBuffers.end()){
  if(device.temporaryBufferRequests.size()>=32)return {{},"等待排队创建 Vulkan 临时 Buffer"};
  found=device.temporaryBuffers.try_emplace(key).first;
 }
 auto& target=found->second;
 target.lastUse=device.upload.clock;
 if(target.gpu.buffer)return {target.reference};
 if(target.retryAt<=device.upload.clock&&device.temporaryBufferRequests.size()<32){
  device.temporaryBufferRequests.insert(std::move(key));
 }
 return {{},"Vulkan 临时 Buffer 尚未就绪"};
}
migoto::ResourceAllocation requestTemporaryBuffer(TintDevice& device,const TintCmd& command,uint64_t scope,
                                                   const std::string& name,const migoto::Ref& source){
 const auto sourceUsage=iniBufferView(device,source);
 if(!sourceUsage)return {{},"copy_desc 的 Vulkan Buffer 源范围已失效"};
 constexpr auto bindUses=VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|
                         VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_INDEX_BUFFER_BIT|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
 return requestTemporaryBuffer(device,command,scope,name,source.buffer.size,*sourceUsage&bindUses,source.buffer.stride,false,source.buffer.misc);
}
migoto::ResourceAllocation requestDeclaredBuffer(TintDevice& device,const TintCmd& command,uint64_t scope,
                                                  const std::string& name,const migoto::BufferDeclaration& declaration){
 if(!gpuCmdFillBuffer.load()||!upCmdPipelineBarrier.load())return {{},"设备缺少初始化声明式 Buffer 的 Vulkan 命令"};
 return requestTemporaryBuffer(device,command,scope,name,declaration.size,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                               declaration.stride,true,declaration.misc);
}
const char* checkBufferCopy(const TintDevice& device,uintptr_t id,const migoto::Ref& source){
 const auto usage=source.kind==migoto::Ref::Game?T().bufferUsage(capturedBuffer(source.buffer),true):iniBufferView(device,source);
 if(!usage||!(*usage&VK_BUFFER_USAGE_TRANSFER_SRC_BIT))return "copy 的源 Buffer 缺少可验证的 Vulkan TRANSFER_SRC 用途";
 if(source.kind==migoto::Ref::Game&&!T().bufferInDraw(id,capturedBuffer(source.buffer))){
  return "copy 的游戏 Buffer 必须仍在当前 Vulkan 绘制中绑定";
 }
 return nullptr;
}
// An indirect draw alone cannot suppress a transfer. Use the same resolved
// predicate for private storage writes at their original INI command positions.
struct SavedCompute {
 VkPipeline pipeline{};
 VkPipelineLayout layout{};
 std::array<VkDescriptorSet,8> sets{};
 std::array<std::vector<uint32_t>,8> offsets{};
 void restore(VkCommandBuffer command)const{
  for(uint32_t i=0;i<sets.size();++i){
   if(!sets[i])continue;
   tintCmdBindDescriptorSets.load()(command,VK_PIPELINE_BIND_POINT_COMPUTE,layout,i,1,&sets[i],
                                    uint32_t(offsets[i].size()),offsets[i].data());
  }
  if(pipeline)tintCmdBindPipeline.load()(command,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
 }
};
struct BranchKernel {
 VkPipeline pipeline{};
 VkPipelineLayout layout{};
 VkDescriptorSet set{};
 VkBuffer predicate{},arguments{};
 VkDeviceSize offset=0;
 uint32_t groups=0;
 std::shared_ptr<const SavedCompute> saved;
 void record(VkCommandBuffer command)const{
  if(arguments)recordBufferFill(command,arguments,0,sizeof(VkDispatchIndirectCommand),0);
  constexpr auto all=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
  constexpr auto stages=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;
  constexpr auto memory=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
  const VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,memory,
    VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_INDIRECT_COMMAND_READ_BIT};
  const VkMemoryBarrier done{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,memory};
  const auto barrier=upCmdPipelineBarrier.load();
  barrier(command,all,stages,0,1,&ready,0,nullptr,0,nullptr);
  tintCmdBindPipeline.load()(command,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
  tintCmdBindDescriptorSets.load()(command,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&set,0,nullptr);
  gpuCmdDispatchIndirect.load()(command,predicate,offset);
  barrier(command,stages,all,0,1,&done,0,nullptr,0,nullptr);
  saved->restore(command);
 }
};
struct RecordedBufferCopy {
 VkBuffer source{},destination{};
 ms::vkcap::Copy region{};
 AttachmentTransferScope scope;
 std::shared_ptr<const void> lease,sourceLease;
 bool storage=false;
 void record(VkCommandBuffer command)const{
  constexpr auto all=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,transfer=VK_PIPELINE_STAGE_TRANSFER_BIT;
  constexpr auto readsWrites=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
  const std::array<VkBufferMemoryBarrier,2> ready{{
   {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,nullptr,VK_ACCESS_MEMORY_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT,
    VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,source,region.srcOffset,region.size},
   {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,nullptr,readsWrites,VK_ACCESS_TRANSFER_WRITE_BIT,
    VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,destination,region.dstOffset,region.size}
  }};
  const auto barrier=upCmdPipelineBarrier.load();
  barrier(command,all,transfer,0,0,nullptr,uint32_t(ready.size()),ready.data(),0,nullptr);
  cmdCopyBuffer.load()(command,gpuHandle(source),gpuHandle(destination),1,&region);
  const VkBufferMemoryBarrier written{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,
   readsWrites,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,destination,region.dstOffset,region.size};
  barrier(command,transfer,all,0,0,nullptr,1,&written,0,nullptr);
 }
};
struct RecordedBufferClear {
 VkBuffer buffer{};
 VkDeviceSize offset=0,size=0;
 uint32_t pattern=0;
 AttachmentTransferScope scope;
 std::shared_ptr<const void> lease;
 bool storage=false;
 void record(VkCommandBuffer command)const{recordBufferFill(command,buffer,offset,size,pattern);}
};
struct RecordedTemporaryClear {
 VkImage image{};
 VkImageSubresourceRange range{};
 VkImageAspectFlags aspects{};
 VkClearValue value{};
 AttachmentTransferScope scope;
 std::shared_ptr<const void> lease;
 BranchImage storage{};
 void record(VkCommandBuffer command)const{
  constexpr auto all=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,transfer=VK_PIPELINE_STAGE_TRANSFER_BIT;
  constexpr auto allAccess=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
  constexpr auto write=VK_IMAGE_LAYOUT_GENERAL;
  VkImageMemoryBarrier layout{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,allAccess,VK_ACCESS_TRANSFER_WRITE_BIT,
                               write,write,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,image,range};
  const auto barrier=upCmdPipelineBarrier.load();
  barrier(command,all,transfer,0,0,nullptr,0,nullptr,1,&layout);
  auto clearRange=range;
  clearRange.aspectMask=aspects;
  if(aspects==VK_IMAGE_ASPECT_COLOR_BIT){gpuCmdClearColorImage.load()(command,image,write,&value.color,1,&clearRange);}
  else{gpuCmdClearDepthStencilImage.load()(command,image,write,&value.depthStencil,1,&clearRange);}
  layout.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;layout.dstAccessMask=allAccess;
  barrier(command,transfer,all,0,0,nullptr,0,nullptr,1,&layout);
 }
};
struct TimedAttachmentOperation {
 size_t beforeDraw,order;
 std::variant<attachments::Clear,RecordedAttachmentCopy,RecordedBufferCopy,RecordedBufferClear,RecordedTemporaryClear,RecordedOutputBinding> action;
 std::shared_ptr<BranchKernel> kernel{};
};
struct AttachmentOperations {
 std::vector<TimedAttachmentOperation> before,after;
 std::vector<std::shared_ptr<const customShader::RenderTarget>> independentDraws;
 bool changesOutputs=false,preservesOutputs=false;
 bool empty()const{return before.empty()&&after.empty();}
 const AttachmentTransferScope* outputAtDraw(size_t draw,size_t preDraws,bool caller=false)const{
  const auto last=[](const auto& phase,size_t index)->const AttachmentTransferScope*{
   for(auto it=phase.rbegin();it!=phase.rend();++it){
    if(it->beforeDraw>index)continue;
    if(const auto* output=std::get_if<RecordedOutputBinding>(&it->action))return &output->scope;
   }
   return nullptr;
  };
  if(!caller&&draw>=preDraws){if(const auto* scope=last(after,draw-preDraws))return scope;}
  return last(before,std::min(draw,preDraws));
 }
 void pin(TintCmd& command)const{
  for(const auto* phase:{&before,&after})for(const auto& op:*phase){
   std::visit([&](const auto& action){
    if constexpr(!std::is_same_v<std::decay_t<decltype(action)>,attachments::Clear>){
     command.attachmentPins.insert(action.scope.resume);
     if constexpr(!std::is_same_v<std::decay_t<decltype(action)>,RecordedOutputBinding>){command.attachmentPins.insert(action.lease);}
     if constexpr(std::is_same_v<std::decay_t<decltype(action)>,RecordedAttachmentCopy>||
                  std::is_same_v<std::decay_t<decltype(action)>,RecordedBufferCopy>){
      if(action.sourceLease){command.attachmentPins.insert(action.sourceLease);}
     }
    }
   },op.action);
  }
 }
};
using OutputBindings=std::array<migoto::Ref,9>;
struct OutputFramebuffer {
 std::shared_ptr<const ResumedPass> pass;
 const char* error=nullptr;
};
enum class OutputChange { Compatible, IndependentAllowed, Detached, Composite };
bool compatibleOutputViews(const attachments::Catalog& catalog,const attachments::Recording& recording,
                           const OutputBindings& original,const OutputBindings& requested,
                           attachments::Framebuffer& replacement,std::vector<uint32_t>& changed){
 for(unsigned slot=0;slot<requested.size();++slot){
  if(requested[slot]==original[slot])continue;
  const auto& ref=requested[slot];
  if(ref.kind!=migoto::Ref::Attachment||!ref.attachmentLease)return false;
  const auto color=slot<8?std::optional<unsigned>(slot):std::nullopt;
  const auto previous=catalog.target(recording,color);
  if(!previous)return false;
  replacement.views[previous->attachmentIndex]={attachmentView(ref.attachment),ref.attachment.generation};
  const auto next=catalog.target(recording,color,nullptr,&replacement);
  const auto usage=color?VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT:VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
  if(!next||!(next->usage&usage)||next->size.width!=previous->size.width||next->size.height!=previous->size.height||
     next->range.aspectMask!=previous->range.aspectMask)return false;
  changed.push_back(previous->attachmentIndex);
 }
 return true;
}
const char* independentOutputRecipe(const attachments::Catalog& catalog,const attachments::Recording& recording,
                                    const attachments::Framebuffer& frame,const OutputBindings& outputs,
                                    attachments::ResumePass& recipe,customShader::RenderTargetLayout& target){
 const auto& original=catalog.passes.at(recording.pass);
 constexpr auto color=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,depth=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
 recipe.color.fill({VK_ATTACHMENT_UNUSED,VK_IMAGE_LAYOUT_UNDEFINED});
 target.detached=true;
 for(unsigned slot=0;slot<outputs.size();++slot){
  const auto& ref=outputs[slot];
  if(ref.kind==migoto::Ref::Null)continue;
  const auto handle=attachmentView(ref.attachment);
  const auto* image=catalog.describe(handle,ref.attachment.generation);
  if(ref.kind!=migoto::Ref::Attachment||!image)return "独立离屏附件的视图已失效";
  const auto& range=catalog.views.at(handle).range;
  const bool isColor=slot<8;
  const auto aspects=attachments::imageAspects(image->format);
  const auto extent=attachments::mipExtent(image->size,range.baseMipLevel);
  if(range.aspectMask!=aspects||isColor!=(aspects==VK_IMAGE_ASPECT_COLOR_BIT)||
     !(image->usage&(isColor?VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT:VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))||
     (image->usage&VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT)||extent.width<frame.size.width||extent.height<frame.size.height){
   return "独立离屏附件的平面、用途或尺寸与 framebuffer 不兼容";
  }
  if(!recipe.definitions.empty()&&target.samples!=image->samples)return "独立离屏附件的采样数必须一致";
  target.samples=image->samples;
  const auto index=uint32_t(recipe.definitions.size());
  auto layout=isColor?color:depth;
  const bool hasStencil=bool(aspects&VK_IMAGE_ASPECT_STENCIL_BIT);
  VkAttachmentDescription description{0,image->format,image->samples,VK_ATTACHMENT_LOAD_OP_LOAD,VK_ATTACHMENT_STORE_OP_STORE,
    hasStencil?VK_ATTACHMENT_LOAD_OP_LOAD:VK_ATTACHMENT_LOAD_OP_DONT_CARE,
    hasStencil?VK_ATTACHMENT_STORE_OP_STORE:VK_ATTACHMENT_STORE_OP_DONT_CARE,VK_IMAGE_LAYOUT_GENERAL,VK_IMAGE_LAYOUT_GENERAL};
  if(!ref.attachmentLease){
   target.detached=false;
   const auto borrowed=catalog.bound(recording,handle,ref.attachment.generation);
   if(!borrowed)return "独立离屏只能借用当前游戏 framebuffer 的附件";
   layout=borrowed->second.layout;
   if(!isColor&&layout==VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL){
    target.readOnlyAspects=aspects;
   }else if(!isColor&&layout==VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL){
    target.readOnlyAspects=aspects&VK_IMAGE_ASPECT_DEPTH_BIT;
   }else if(!isColor&&layout==VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL){
    target.readOnlyAspects=aspects&VK_IMAGE_ASPECT_STENCIL_BIT;
   }else if(layout!=(isColor?color:depth)&&layout!=VK_IMAGE_LAYOUT_GENERAL){
    return "游戏附件在原子通道中的布局不可用于独立绘制";
   }
   description.initialLayout=description.finalLayout=original.attachments.at(borrowed->second.attachmentIndex).finalLayout;
  }
  recipe.definitions.push_back(description);
  if(isColor){
   recipe.color[slot]={index,layout};
   recipe.colorCount=slot+1;
   target.formats.color.resize(slot+1,VK_FORMAT_UNDEFINED);
   target.formats.color[slot]=image->format;
  }else{
   recipe.depth={index,layout};
   if(aspects&VK_IMAGE_ASPECT_DEPTH_BIT){target.formats.depth=image->format;}
   if(hasStencil){target.formats.stencil=image->format;}
  }
 }
 constexpr auto all=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
 constexpr auto framebuffer=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|
                            VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
 constexpr auto memory=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
 constexpr auto attachment=VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|
                            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
 VkPipelineStageFlags stages=framebuffer;
 VkAccessFlags access=attachment;
 if(target.readOnlyAspects){
  stages|=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  access|=VK_ACCESS_SHADER_READ_BIT;
 }
 recipe.dependencies={{VK_SUBPASS_EXTERNAL,0,all,stages,memory,access,0},
                      {0,VK_SUBPASS_EXTERNAL,stages,all,access,memory,0}};
 return nullptr;
}
OutputFramebuffer requestOutputFramebuffer(TintDevice& device,const attachments::Recording& recording,
                                           const attachments::Framebuffer& frame,
                                           const OutputBindings& original,const OutputBindings& requested,
                                           OutputChange mode,bool preserved){
 if(!gpuCreateFramebuffer.load()||!gpuDestroyFramebuffer.load())return {{},"设备缺少 Vulkan framebuffer 创建或回收接口"};
 const auto& catalog=device.targets;
 auto replacement=frame;
 std::vector<uint32_t> changed;
 std::optional<uint16_t> independentSlots;
 const bool fullscreen=mode==OutputChange::Composite;
 if(mode==OutputChange::Detached||fullscreen||!compatibleOutputViews(catalog,recording,original,requested,replacement,changed)){
  if(mode==OutputChange::Compatible)return {{},"改绑后的附件布局需要独立 Vulkan 图形管线"};
  replacement.views.clear();
  independentSlots=0;
  for(unsigned slot=0;slot<requested.size();++slot){
   const auto& ref=requested[slot];
   if(ref.kind==migoto::Ref::Null)continue;
   if(mode==OutputChange::Detached&&(ref.kind!=migoto::Ref::Attachment||!ref.attachmentLease)){
    return {{},"独立的原生重放通道不能使用游戏活动附件"};
   }
   *independentSlots|=uint16_t(1u<<slot);
   replacement.views.emplace_back(attachmentView(ref.attachment),ref.attachment.generation);
  }
 }
 const ResumeKey key{recording.pass,recording.passGeneration};
 const OutputFramebufferKey frameKey{key,recording.framebuffer,recording.framebufferGeneration,std::move(replacement.views),independentSlots,fullscreen};
 if(const auto found=device.outputFramebuffers.find(frameKey);found!=device.outputFramebuffers.end()){
  found->second->used=device.upload.clock;
  if(found->second->unavailable)return {{},"设备拒绝创建用于换绑的 Vulkan framebuffer"};
  if(!found->second->framebuffer)return {{},"Vulkan 换绑 framebuffer 正在准备"};
  return {found->second};
 }
 if(device.outputFramebufferRequests.size()>=16)return {{},"等待排队创建 Vulkan 换绑 framebuffer"};
 std::set<std::tuple<VkImage,uint32_t,uint32_t>> ranges;
 for(const auto& [view,generation]:std::get<3>(frameKey)){
  if(!catalog.describe(view,generation))return {{},"framebuffer 引用的视图已失效"};
  const auto& shape=catalog.views.at(view);
  if(!ranges.emplace(shape.image,shape.range.baseMipLevel,shape.range.baseArrayLayer).second){
   return {{},"换绑后有多个 Vulkan 附件引用相同子资源"};
  }
 }
 OutputFramebufferRequest job;
 if(independentSlots){
  if(const auto* error=independentOutputRecipe(catalog,recording,frame,requested,job.renderPass,job.independent.emplace())){
   return {{},error};
  }
  if(fullscreen){
   if(!sceneExtent(recording.area,frame.size)||job.renderPass.colorCount!=1||
      job.renderPass.depth.attachment!=VK_ATTACHMENT_UNUSED||job.renderPass.definitions.size()!=1){
    return {{},"透明合成需要完整的单颜色附件视口"};
   }
   job.independent->standaloneExtent={frame.size.width,frame.size.height};
  }
 }else{
  const bool resumable=preserved?catalog.resumePreserved(recording,job.renderPass):catalog.resume(recording,&job.renderPass);
  if(!resumable)return {{},"无法保留原 Vulkan 附件的内容"};
  for(auto i:changed){job.renderPass.definitions[i].initialLayout=job.renderPass.definitions[i].finalLayout=VK_IMAGE_LAYOUT_GENERAL;}
 }
 auto pass=std::make_shared<ResumedPass>();pass->used=device.upload.clock;
 for(const auto& ref:requested){if(ref.attachmentLease){pass->views.push_back(ref.attachmentLease);}}
 device.outputFramebuffers.emplace(frameKey,std::move(pass));
 device.outputFramebufferRequests.emplace(frameKey,std::move(job));
 return {{},"Vulkan 换绑 framebuffer 正在准备"};
}
struct TransparencyDraw {
 struct Side {
  RegexDraw shader;
  AttachmentTransferScope output;
  std::array<RecordedTemporaryClear,5> clear;
 };
 CompositionToken token,gate;
 AttachmentTransferScope original;
 std::array<Side,2> sides;
 std::shared_ptr<bool> requestRecorded;
 struct Span {
  migoto::ShaderRegexInputs::IndexSpan range;
  RegexDraw opaque;
  std::shared_ptr<const TransparencyDraw> layer;
 };
 std::vector<Span> spans;
 RegexDraw unpaired;
};
void noteTransparency(TintDevice& device,VkPipeline pipeline,const std::string& message){
 auto& reports=device.shaders.regexReports;
 if(reports.size()<256&&reports.emplace(pipeline,0,message).second){
  T().noteTextureEvent("vulkan-texfx-transparency",message);
 }
}
OutputBindings emptyOutputs(){
 OutputBindings result{};
 for(auto& value:result){value.kind=migoto::Ref::Null;}
 return result;
}
migoto::Ref sceneOutputRef(const attachments::Catalog& catalog,const attachments::Recording& recording,
                          std::optional<unsigned> slot){
 const auto output=catalog.target(recording,slot);
 return output?migoto::Ref::attached({gpuHandle(output->view),output->viewGeneration}):migoto::Ref{};
}
std::optional<RecordedTemporaryClear> clearSceneImage(const TintDevice& device,const migoto::Ref& resource){
 if(resource.kind!=migoto::Ref::Attachment||!resource.attachmentLease)return {};
 const auto handle=attachmentView(resource.attachment);
 const auto* image=device.targets.describe(handle,resource.attachment.generation);
 if(!image||!(image->usage&VK_IMAGE_USAGE_TRANSFER_DST_BIT))return {};
 const auto& view=device.targets.views.at(handle);
 const auto aspects=view.range.aspectMask;
 if(aspects==VK_IMAGE_ASPECT_COLOR_BIT){if(!gpuCmdClearColorImage.load())return {};}
 else if(!gpuCmdClearDepthStencilImage.load())return {};
 return RecordedTemporaryClear{view.image,view.range,aspects,{}, {},resource.attachmentLease};
}
bool requestTemporaryGroup(TintDevice& device,const TemporaryImageGroupKey& keys){
 const auto ready=std::all_of(keys.begin(),keys.end(),[&](const auto& key){
  const auto found=device.temporaryImages.find(key);
  return found!=device.temporaryImages.end()&&found->second.gpu.view;
 });
 const auto now=device.upload.clock;
 if(ready){
  for(const auto& key:keys){
   auto& image=device.temporaryImages.at(key);image.lastUse=now;image.retainUntil=now+120;
  }
  return true;
 }
 if(device.temporaryGroups.size()>=32&&!device.temporaryGroups.count(keys))return false;
 auto& group=device.temporaryGroups[keys];
 group.lastUse=now;
 if(!group.error&&now>=group.retryAt){group.queued=true;}
 return false;
}
bool requestTransparencyLayers(TintDevice& device,const TintCmd& command,DeferredRecording& scene,unsigned count){
 if(!count||count>scene.layers.size())return false;
 // The same graphics queue executes the clears and draws in submission order.
 constexpr uint64_t scope=UINT64_MAX;
 const auto& catalog=device.targets;
 TemporaryImageGroupKey keys;
 const auto add=[&](std::string name,std::optional<unsigned> slot,std::string_view format={}){
  const auto source=sceneOutputRef(catalog,command.targets,slot);
  if(source.kind!=migoto::Ref::Attachment)return false;
  const auto spec=temporaryImageSpec(device,command,source.attachment,format);
  if(!spec)return false;
  keys.emplace_back(scope,std::move(name),*spec);
  return true;
 };
 // Both geometry layers survive until native scene replay. The sampled depth
 // and lighting targets are cleared and consumed within each serial replay.
 if(!add("TexFx transparent sampled depth",{}))return false;
 for(unsigned j=0;j<scene.layers[0].lighting.size();++j){
  if(!add("TexFx transparent lighting "+std::to_string(j),0,"r11g11b10_float"))return false;
 }
 for(unsigned i=0;i<count;++i){
  const auto& side=scene.layers[i];
  const auto prefix="TexFx transparent layer "+std::to_string(i)+"/";
  for(unsigned j=0;j<side.material.size();++j){
   if(!add(prefix+"material "+std::to_string(j),j<3?j:0))return false;
  }
  if(!add(prefix+"depth",{}))return false;
 }
 if(!requestTemporaryGroup(device,keys))return false;
 size_t next=0;
 const auto take=[&]{return device.temporaryImages.at(keys[next++]).reference;};
 const auto sampledDepth=take();
 decltype(DeferredLayer::lighting) lighting{};
 for(auto& output:lighting){output=take();}
 for(unsigned i=0;i<count;++i){
  auto& side=scene.layers[i];
  for(auto& output:side.material){output=take();}
  side.depth=take();side.depthSample=sampledDepth;side.lighting=lighting;
 }
 return true;
}
const customShader::ShaderPtr& sceneCull(bool back){
 static const auto make=[](VkCullModeFlags mode){
  auto shader=std::make_shared<customShader::Shader>();
  shader->version=nextShaderVersion.fetch_add(1,std::memory_order_relaxed);
  shader->state.rasterTouched=shader->state.rasterMerge=true;shader->state.cull=mode;
  return customShader::ShaderPtr(shader);
 };
 static const auto front=make(VK_CULL_MODE_NONE),reverse=make(VK_CULL_MODE_FRONT_BIT);
 return back?reverse:front;
}
bool readOnlySceneShaders(customShader::Graphics& pipeline){
 if(!pipeline.readOnlySceneShaders){
  pipeline.readOnlySceneShaders=false;
  try{
   pipeline.readOnlySceneShaders=std::all_of(pipeline.stages.begin(),pipeline.stages.end(),[](const auto& stage){
    if(!stage.module)return false;
    const auto& resources=stage.bindings().resources;
    return std::none_of(resources.begin(),resources.end(),[](const auto& entry){
     const auto& resource=entry.second;
     return resource.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE||resource.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER||
            (resource.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER&&!resource.readOnly);
    });
   });
  }catch(const std::runtime_error&){}
 }
 return *pipeline.readOnlySceneShaders;
}
bool splitTransparencyDraw(const customShader::Graphics& pipeline){
 if(pipeline.assembly.topology!=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST||pipeline.assembly.primitiveRestartEnable)return false;
 for(auto state:pipeline.dynamicStates){
  if(state==VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY||state==VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE)return false;
 }
 for(const auto& stage:pipeline.stages){
  if(!stage.module)return false;
  const auto& code=stage.module->code;
  for(size_t at=5;at<code.size();){
   const auto op=code[at]&0xffffu,words=code[at]>>16;
   if(!words||words>code.size()-at)return false;
   if((op==SpvOpDecorate&&words==4&&code[at+2]==SpvDecorationBuiltIn&&code[at+3]==SpvBuiltInPrimitiveId)||
      (op==SpvOpMemberDecorate&&words==5&&code[at+3]==SpvDecorationBuiltIn&&code[at+4]==SpvBuiltInPrimitiveId))return false;
   at+=words;
  }
 }
 return true;
}
bool wantsTexFxLayers(const migoto::ShaderRegexInputs& input){
 return input.transparency&&!input.transparentLayer()&&
        (input.textures[0].kind==migoto::Ref::Mod||(input.params[3]>0.f&&input.params[3]<1.f));
}
RegexDraw planTexFxCallerFallback(VkDevice logical,TintDevice& device,TintCmd& command,
                                  const std::vector<const TransparencyDraw*>& layers,size_t expected,CompositionToken gate){
 if(!expected||layers.size()!=expected)return {};
 const auto token=layers.front()->token;
 auto* scene=findCompositionUniform(command,token);
 auto* flag=findCompositionUniform(command,gate);
 if(!scene||!flag||flag==scene||!std::all_of(layers.begin(),layers.end(),[&](const auto* layer){
  return layer->token.serial==token.serial&&layer->token.buffer==token.buffer&&
         layer->gate.serial==gate.serial&&layer->gate.buffer==gate.buffer&&layer->requestRecorded;
 }))return {};
 using namespace customShader::regex;
 ShaderPipelines::Cached* shader=nullptr;
 std::string reason;
 const auto pipeline=queueShaderPipeline(device,command.pipeline,{regexShader(CompositionFallback,true)},reason,shader);
 if(!pipeline){noteTransparency(device,command.pipeline,reason);return {};}
 const auto& variant=shader->variant;
 if(command.graphicsSetsUsed>variant.set||variant.extra.size()!=1||variant.extra.front().binding!=compositionBinding)return {};
 ShaderPipelines::Cached::Values values{};
 values[0]={{},{},flag->gpu.buffer,CompositionUniform::size,VK_IMAGE_LAYOUT_UNDEFINED,{}};
 const auto set=extraShaderSet(logical,device,*shader,values,command);
 if(!set)return {};
 flag->scene=scene;
 for(const auto* layer:layers){flag->requiredLayers.push_back(layer->requestRecorded);}
 command.pinPipeline(pipeline);
 return {pipeline,{variant.set,{},set,{},{},{},variant.layout}};
}
template<class Image>
std::shared_ptr<TransparencyDraw> planTexFxLayers(VkDevice logical,TintDevice& device,TintCmd& command,
                                                  const migoto::ShaderRegexInputs& input,const std::string& mod,
                                                  Image image,bool flipped,CompositionToken* fallbackGate=nullptr){
 if(!wantsTexFxLayers(input)||texFxOutline(device,command.pipeline))return {};
 const auto publicIni=device.publicIni;
 if(!publicIni||!publicIni->texFxComposite||!publicIni->texFxComposite->reason.empty()||
    !publicIni->texFxComposite->vertex||!publicIni->texFxComposite->vertex->positiveViewport){
  noteTransparency(device,command.pipeline,"共享库缺少可用的 TexFx 合成着色器");return {};
 }
 const auto source=device.shaders.originals.find(command.pipeline);
 if(source==device.shaders.originals.end()||!readOnlySceneShaders(*source->second))return {};
 requestDeferredObservation(device,command,true);
 if(!command.deferred||command.deferred->pass!=DeferredRecording::Pass::Geometry||
    (command.deferred->compositor&&command.deferred->compositor!=publicIni->texFxComposite))return {};
 auto& scene=*command.deferred;
 const auto count=input.backFace?2u:1u;
 if(!requestTransparencyLayers(device,command,scene,count)){
  noteTransparency(device,command.pipeline,"透明层附件正在准备或等待显存预算");return {};
 }
 if(const auto* error=requestResumePass(device,command)){
  noteTransparency(device,command.pipeline,error);return {};
 }
 const auto& recording=command.targets;
 const auto& frame=device.targets.framebuffers.at(recording.framebuffer);
 auto plan=std::make_shared<TransparencyDraw>();
 plan->original={recording.framebuffer,recording.area,device.resumedPasses.at({recording.pass,recording.passGeneration})};
 if(!scene.transparency){scene.transparency=reserveCompositionUniform(device,command);}
 if(!scene.transparency)return {};
 plan->token=scene.transparency;
 if(fallbackGate&&!*fallbackGate){*fallbackGate=reserveCompositionUniform(device,command);}
 if(fallbackGate&&!*fallbackGate)return {};
 plan->gate=fallbackGate?*fallbackGate:plan->token;
 for(unsigned i=0;i<count;++i){
  const auto& side=scene.layers[i];
  auto outputs=emptyOutputs();
  std::copy(side.material.begin(),side.material.end(),outputs.begin());outputs[8]=side.depth;
  const auto output=requestOutputFramebuffer(device,recording,frame,{},outputs,OutputChange::Detached,false);
  if(!output.pass)return {};
  auto& planned=plan->sides[i];
  planned.output={output.pass->framebuffer,recording.area,output.pass};
  for(unsigned j=0;j<planned.clear.size();++j){
   auto clear=clearSceneImage(device,j<side.material.size()?side.material[j]:side.depth);
   if(!clear)return {};
   planned.clear[j]=std::move(*clear);
  }
  auto layer=input;
  layer.params[4]=i?-10.f:-20.f;
  planned.shader=planShaderRegex(logical,device,command,layer,mod,image,flipped,{sceneCull(i!=0)},
                                 output.pass->independent,plan->gate);
  if(!planned.shader.pipeline||!(planned.shader.channels&customShader::regex::cutoutChannel))return {};
 }
 scene.compositor=publicIni->texFxComposite;
 command.attachmentPins.insert(plan->original.resume);
 for(const auto& side:plan->sides){if(side.output.resume){command.attachmentPins.insert(side.output.resume);}}
 return plan;
}
struct TexFxLayerMatch {
 std::shared_ptr<const TransparencyDraw> layer;
 size_t* recorded=nullptr;
 bool compatible=true;
};
template<class Image,class Resolve>
RegexDraw planTexFxDraw(VkDevice logical,TintDevice& device,TintCmd& command,const migoto::ShaderRegexInputs& input,
                       const std::string& mod,Image image,bool flipped,
                       const std::vector<customShader::ShaderPtr>& states,
                       const std::shared_ptr<const customShader::RenderTarget>& target,bool allowTransparency,uint32_t drawCount,
                       Resolve resolve){
 auto ordinary=planShaderRegex(logical,device,command,input,mod,image,flipped,states,target);
 if(!allowTransparency||!drawCount||!wantsTexFxLayers(input)||!states.empty()||target||texFxOutline(device,command.pipeline))return ordinary;
 const auto source=device.shaders.originals.find(command.pipeline);
 if(source==device.shaders.originals.end()||
    (!ordinary.pipeline&&(input.textures[0].kind==migoto::Ref::Mod||input.textures[1].kind==migoto::Ref::Mod)))return ordinary;
 std::vector<TransparencyDraw::Span> spans;
 const auto append=[&](migoto::ShaderRegexInputs::IndexSpan range,const migoto::ShaderRegexInputs::TransparencyMatch* match){
  if(range.offset>=drawCount)return;
  range.count=std::min(range.count,drawCount-range.offset);
  if(range.offset||range.count!=drawCount){
   auto& compatible=source->second->splitTriangleDraw;
   if(!compatible){compatible=splitTransparencyDraw(*source->second);}
   if(range.offset%3||range.count%3||!*compatible){
    noteTransparency(device,command.pipeline,"TexFx T 范围无法按完整三角形切分当前绘制");return;
   }
  }
  auto resource=match?resolve(*match):TexFxLayerMatch{};
  if(!resource.compatible)return;
  if(!resource.layer){
   const migoto::ShaderRegexInputs layerInput{input.textures,input.params,input.transparency,
                                              match?match->backFace:input.backFace};
   resource.layer=planTexFxLayers(logical,device,command,layerInput,mod,image,flipped);
  }
  if(!resource.layer)return;
  auto opaque=planShaderRegex(logical,device,command,input,mod,image,flipped,states,{},resource.layer->token);
  if(!opaque.pipeline||!(opaque.channels&customShader::regex::cutoutChannel))return;
  spans.push_back({range,std::move(opaque),std::move(resource.layer)});
  if(resource.recorded){++*resource.recorded;}
 };
 if(input.transparencyMatches.empty()){append({0,drawCount},nullptr);}
 else{for(const auto& match:input.transparencyMatches){append(match.range,&match);}}
 if(spans.empty())return ordinary;
 // Without a mask, a fractional scalar has no shader effect outside a composed span.
 if(!ordinary.pipeline){ordinary.pipeline=command.pipeline;}
 auto plan=std::make_shared<TransparencyDraw>();
 plan->spans=std::move(spans);
 plan->unpaired=ordinary;
 ordinary.transparency=std::move(plan);
 return ordinary;
}
std::string prepareAttachmentOperations(TintDevice& device,const TintCmd& bind,
                                        const std::vector<migoto::AttachmentClear>& clears,
                                        const std::vector<migoto::ResourceCopy>& copies,size_t preDraws,size_t drawCount,
                                        AttachmentOperations& result,const std::vector<migoto::AttachmentBinding>& outputs={},
                                        bool caller=true,bool allowIndependent=false){
 if(clears.empty()&&copies.empty()&&outputs.empty())return {};
 AttachmentOperations plan;
 OutputBindings original{},requested{},bound{};
 std::shared_ptr<const ResumedPass> active;
 bool independent=false;
 const auto& catalog=device.targets;
 const auto& recording=bind.targets;
 const ResumeKey key{recording.pass,recording.passGeneration};
 const auto frame=catalog.framebuffers.find(recording.framebuffer);
 if(!outputs.empty()){
  if(const char* error=transferScopeError(device,bind))return outputs.front().where+"："+error;
  if(frame==catalog.framebuffers.end())return outputs.front().where+"：无法确认原 Vulkan framebuffer";
  if(!catalog.resume(recording)){
   if(const char* error=requestResumePass(device,bind))return outputs.front().where+"："+error;
  }
  for(unsigned slot=0;slot<original.size();++slot){
   bool empty=false;
   const auto at=catalog.target(recording,slot<8?std::optional<unsigned>(slot):std::nullopt,&empty);
   if(at){original[slot]=migoto::Ref::attached({gpuHandle(at->view),at->viewGeneration});}
   else if(empty){original[slot].kind=migoto::Ref::Null;}
   else{return outputs.front().where+"：无法确认原 Vulkan 输出槽位";}
  }
  requested=bound=original;
 }
 const auto scope=[&]{
  return active?AttachmentTransferScope{active->framebuffer,recording.area,active}:
                AttachmentTransferScope{recording.framebuffer,recording.area,bind.isolatedPass?bind.isolatedPass:device.resumedPasses.at(key)};
 };
 const auto prepareTransfer=[&]()->const char*{
  if(const char* error=transferScopeError(device,bind))return error;
  return active?nullptr:requestResumePass(device,bind);
 };
 const auto flush=[&](auto& phase,size_t draw)->std::string{
  if(requested==bound)return {};
  if(requested==original){
   if(const char* error=requestResumePass(device,bind))return error;
   active.reset();
  }else{
   const auto mode=allowIndependent?OutputChange::IndependentAllowed:OutputChange::Compatible;
   const auto next=requestOutputFramebuffer(device,recording,frame->second,original,requested,mode,bool(bind.preservedPass));
   if(next.error)return next.error;
   active=next.pass;
   independent|=bool(active->independent);
  }
  bound=requested;
  plan.changesOutputs=true;
  phase.push_back({draw,0,RecordedOutputBinding{scope()}});
  return {};
 };
 const auto planClear=[&](const migoto::AttachmentClear& op,auto& phase,size_t draw)->std::string{
  if(!device.unprotectedPools.count(bind.pool)||bind.conditionalRendering||(!bind.isolatedPass&&unknownConditionalRendering(device))){
   return "命令池或条件渲染状态不支持安全清理";
  }
  if(op.buffer.buffer){
   const auto& ref=op.buffer.buffer;
   const auto usage=iniBufferView(device,op.buffer);
   if(op.buffer.kind!=migoto::Ref::Buffer||!ref.stride||ref.offset%4||!ref.size||ref.size%4||
      !usage||!(*usage&VK_BUFFER_USAGE_TRANSFER_DST_BIT)||!graphicsRecordingQueue(device,bind)||!gpuCmdFillBuffer.load()){
    return "clear 需要有效的受管理 Buffer 和可传输的 4 字节对齐范围";
   }
   if(const char* error=prepareTransfer())return error;
   phase.push_back({draw,op.order,RecordedBufferClear{bufferHandle(ref),ref.offset,ref.size,op.bufferPattern,
                                                     scope(),op.buffer.bufferLease,bool(*usage&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)}});
   return {};
  }
  auto slot=op.colorSlot;
  if(op.view){
   if(outputs.empty()){
    const auto attached=catalog.bound(recording,attachmentView(op.view),op.view.generation);
    if(attached){slot=attached->first;}
    else{slot=9;}
   }else{
    const auto current=std::find_if(requested.begin(),requested.end(),[&](const auto& ref){return ref.attachment==op.view;});
    const auto index=unsigned(current-requested.begin());
    slot=index==8?std::nullopt:std::optional<unsigned>(index);
   }
   if(slot==9){
    const auto view=attachmentView(op.view);
    const auto* image=catalog.describe(view,op.view.generation);
    if(!op.imageLease||!image||!(image->usage&VK_IMAGE_USAGE_TRANSFER_DST_BIT)||image->samples!=VK_SAMPLE_COUNT_1_BIT){
     return "引用的视图既非当前活动附件，也非可清理的 Vulkan 临时附件";
    }
    const auto& target=catalog.views.at(view);
    const auto fullAspects=target.range.aspectMask;
    auto aspects=fullAspects;
    VkClearValue clear{};
    if(aspects==VK_IMAGE_ASPECT_COLOR_BIT){
     if(!gpuCmdClearColorImage.load()||!attachments::floatClearFormat(image->format)||
        std::any_of(op.value.begin(),op.value.end(),[](float value){return !std::isfinite(value);})){
      return "Vulkan 临时颜色附件的格式或清理值不受支持";
     }
     std::copy(op.value.begin(),op.value.end(),clear.color.float32);
    }else{
     const auto depth=VK_IMAGE_ASPECT_DEPTH_BIT,stencil=VK_IMAGE_ASPECT_STENCIL_BIT;
     if(op.depthOnly){aspects&=depth;}
     if(op.stencilOnly){aspects&=stencil;}
     if(!gpuCmdClearDepthStencilImage.load()||fullAspects!=attachments::imageAspects(image->format)||!aspects||
        ((aspects&depth)&&(!(op.value[0]>=0)||op.value[0]>1))){
      return "Vulkan 临时深度模板附件的清理平面或值无效";
     }
     clear.depthStencil={(aspects&depth)?op.value[0]:0.f,op.stencil};
    }
    if(const char* error=prepareTransfer())return error;
    phase.push_back({draw,op.order,RecordedTemporaryClear{target.image,target.range,aspects,clear,scope(),op.imageLease}});
    if(image->format==VK_FORMAT_R8G8B8A8_UNORM&&(image->usage&VK_IMAGE_USAGE_STORAGE_BIT)&&
       target.type==VK_IMAGE_VIEW_TYPE_2D&&target.range.levelCount==1&&target.range.layerCount==1){
     std::get<RecordedTemporaryClear>(phase.back().action).storage={{},view,
      attachments::mipExtent(image->size,target.range.baseMipLevel),clear.color};
    }
    return {};
   }
  }
  if(!gpuCmdClearAttachments.load())return "设备缺少 vkCmdClearAttachments";
  if(auto error=flush(phase,draw);!error.empty())return error;
  auto target=recording;
  if(active){
   const VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,active->handle,active->framebuffer,recording.area,0,nullptr};
   target=catalog.begin(begin,VK_SUBPASS_CONTENTS_INLINE);
  }
  const auto resolved=catalog.clear(target,slot,op.value,op.stencil,op.depthOnly,op.stencilOnly);
  if(!resolved)return "附件、布局、格式或渲染范围不满足整视图清理条件";
  phase.push_back({draw,op.order,*resolved});
  return {};
 };
 const auto planCopy=[&](const migoto::ResourceCopy& op,auto& phase,size_t draw)->std::string{
  if(op.source.buffer){
   const auto& src=op.source.buffer;
   const auto& dst=op.destination.buffer;
   const auto source=iniBufferView(device,op.source);
   const auto destination=iniBufferView(device,op.destination);
   if(!source||!(*source&VK_BUFFER_USAGE_TRANSFER_SRC_BIT)||!destination||
      !(*destination&VK_BUFFER_USAGE_TRANSFER_DST_BIT)||op.destination.kind!=migoto::Ref::Buffer||
      src.handle==dst.handle||src.size!=dst.size||!graphicsRecordingQueue(device,bind)||!cmdCopyBuffer.load()){
    return "Vulkan Buffer 复制的来源、目标范围或传输队列已失效";
   }
   if(const char* error=prepareTransfer())return error;
   phase.push_back({draw,op.order,RecordedBufferCopy{bufferHandle(src),bufferHandle(dst),{src.offset,dst.offset,src.size},
                                                     scope(),op.destination.bufferLease,op.source.bufferLease,
                                                     bool(*source&*destination&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)}});
   return {};
  }
  const auto view=attachmentView(op.destination.attachment);
  const auto* destination=catalog.describe(view,op.destination.attachment.generation);
  const auto readView=attachmentView(op.source.attachment);
  const auto* source=catalog.describe(readView,op.source.attachment.generation);
  if(!source||!destination||!op.destination.attachmentLease)return "复制资源的视图已失效";
  VkImageLayout layout=VK_IMAGE_LAYOUT_GENERAL;
  if(!op.source.attachmentLease){
   const auto originalSource=catalog.bound(recording,readView,op.source.attachment.generation);
   if(!originalSource)return "无法验证游戏复制源离开渲染通道后的布局";
   layout=catalog.passes.at(recording.pass).attachments.at(originalSource->second.attachmentIndex).finalLayout;
  }
  const auto& read=catalog.views.at(readView);
  const auto& target=catalog.views.at(view);
  const auto subresource=[](const auto& v){
   const auto& r=v.range;
   return std::tie(r.aspectMask,r.baseMipLevel,r.levelCount,r.baseArrayLayer,r.layerCount);
  };
  const auto extent=attachments::mipExtent(source->size,read.range.baseMipLevel);
  const auto destinationExtent=attachments::mipExtent(destination->size,target.range.baseMipLevel);
  if(!read.range.levelCount||read.range.levelCount>32||read.range.aspectMask!=attachments::imageAspects(source->format)||
     read.type!=target.type)return "图像复制子资源类型或平面不一致";
  if(op.resolve){
   if(read.range.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT)return "深度或模板 resolve 需要已确认的子通道 resolve 模式";
   if(!gpuCmdResolveImage.load()||source->format!=destination->format||source->samples==VK_SAMPLE_COUNT_1_BIT||
      destination->samples!=VK_SAMPLE_COUNT_1_BIT||read.range.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT)
    return "resolve_msaa 源和目标必须为同格式的多采样和单采样颜色图像";
  }else if(!attachmentCopyCompatible(source->format,destination->format)||source->samples!=destination->samples)
   return "copy 需要兼容的图像格式及相同的采样数";
  if(read.image==target.image||!(source->usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT)||
     subresource(read)!=subresource(target)||extent.width!=destinationExtent.width||extent.height!=destinationExtent.height||
     !(destination->usage&VK_IMAGE_USAGE_TRANSFER_DST_BIT))return "复制源和目标的图像描述不兼容";
  if(const char* error=prepareTransfer())return error;
  phase.push_back({draw,op.order,RecordedAttachmentCopy{read.image,target.image,read.range,
                                                        {extent.width,extent.height,1},layout,scope(),op.destination.attachmentLease,
                                                        op.source.attachmentLease,op.resolve}});
  if(op.source.attachmentLease&&!op.resolve&&source->format==VK_FORMAT_R8G8B8A8_UNORM&&source->format==destination->format&&
     source->samples==VK_SAMPLE_COUNT_1_BIT&&(source->usage&destination->usage&VK_IMAGE_USAGE_STORAGE_BIT)&&
     read.type==VK_IMAGE_VIEW_TYPE_2D&&read.range.levelCount==1&&read.range.layerCount==1){
   std::get<RecordedAttachmentCopy>(phase.back().action).storage={readView,view,extent,{}};
  }
  return {};
 };
 using Input=std::variant<const migoto::AttachmentClear*,const migoto::ResourceCopy*,const migoto::AttachmentBinding*>;
 std::vector<Input> ordered;
 ordered.reserve(clears.size()+copies.size()+outputs.size());
 for(const auto& op:clears){ordered.push_back(&op);}
 for(const auto& op:copies){ordered.push_back(&op);}
 for(const auto& op:outputs){ordered.push_back(&op);}
 const auto order=[](const Input& a){return std::visit([](auto op){return op->order;},a);};
 std::sort(ordered.begin(),ordered.end(),[&](const Input& a,const Input& b){return order(a)<order(b);});
 bool after=false;
 size_t draw=0;
 for(const auto& input:ordered){
  auto error=std::visit([&](auto op)->std::string{
   if(op->afterCaller&&!after){
    if(draw<preDraws||caller){if(auto error=flush(plan.before,draw);!error.empty())return op->where+"："+error;}
    draw=0;after=true;
   }
   const auto start=after?preDraws:0;
   const auto end=after?drawCount:preDraws;
   if(op->afterCaller!=after||op->beforeDraw<start+draw||op->beforeDraw>end){return op->where+"：附件与绘制的命令顺序无效";}
   auto& phase=after?plan.after:plan.before;
   const auto index=op->beforeDraw-start;
   if(index>draw){if(auto error=flush(phase,draw);!error.empty())return op->where+"："+error;}
   draw=index;
   using Op=std::remove_cv_t<std::remove_pointer_t<decltype(op)>>;
   std::string failure;
   if constexpr(std::is_same_v<Op,migoto::AttachmentBinding>){
    if(op->slot>=requested.size())return op->where+"：输出槽位超出支持范围";
    requested[op->slot]=op->source;
   }
   else if constexpr(std::is_same_v<Op,migoto::AttachmentClear>){failure=planClear(*op,phase,draw);}
   else{failure=planCopy(*op,phase,draw);}
   return failure.empty()?std::string{}:op->where+"："+failure;
  },input);
  if(!error.empty())return error;
 }
 if(after){
  if(draw<drawCount-preDraws){if(auto error=flush(plan.after,draw);!error.empty())return error;}
 }else if(draw<preDraws||caller){if(auto error=flush(plan.before,draw);!error.empty())return error;}
 if(requested!=original)return "INI 结束后仍在使用换绑附件，需恢复原输出槽位";
 if(auto error=flush(plan.after,drawCount-preDraws);!error.empty())return error;
 if(independent){
  plan.independentDraws.resize(drawCount);
  std::shared_ptr<const customShader::RenderTarget> target;
  const auto identify=[&](const auto& phase,size_t first,size_t count){
   size_t next=0;
   for(size_t index=0;index<=count;++index){
    while(next<phase.size()&&phase[next].beforeDraw==index){
     if(const auto* pass=std::get_if<RecordedOutputBinding>(&phase[next].action)){target=pass->scope.resume->independent;}
     ++next;
    }
    if(index<count){plan.independentDraws[first+index]=target;}
   }
  };
  identify(plan.before,0,preDraws);
  if(caller&&target)return "原版绘制需要恢复与其管线兼容的附件布局";
  identify(plan.after,preDraws,drawCount-preDraws);
 }
 // All recipes above use LOAD/STORE, no resolve, and finish on the original outputs.
 plan.preservesOutputs=plan.changesOutputs;
 result=std::move(plan);
 return {};
}
void recordAttachmentOperations(VkCommandBuffer command,const std::vector<TimedAttachmentOperation>& operations,size_t& next,size_t beforeDraw){
 const AttachmentTransferScope* transfer=nullptr;
 while(next<operations.size()&&operations[next].beforeDraw==beforeDraw){
  const auto& timed=operations[next++];
  const auto& action=timed.action;
  if(const auto* clear=std::get_if<attachments::Clear>(&action)){
   if(transfer){transfer->restore(command);transfer=nullptr;}
   clear->record(gpuCmdClearAttachments.load(),command);
  }else if(const auto* change=std::get_if<RecordedOutputBinding>(&action)){
   if(!transfer){gpuCmdEndRenderPass.load()(command);}
   change->record(command);transfer=nullptr;
  }else{
   if(!transfer){gpuCmdEndRenderPass.load()(command);}
   std::visit([&](const auto& operation){
    if constexpr(!std::is_same_v<std::decay_t<decltype(operation)>,attachments::Clear>&&
                 !std::is_same_v<std::decay_t<decltype(operation)>,RecordedOutputBinding>){
     if(timed.kernel){timed.kernel->record(command);}else{operation.record(command);}
     transfer=&operation.scope;
    }
   },action);
  }
 }
 if(transfer){transfer->restore(command);}
}
struct IndirectCommand {VkBuffer buffer{};VkDeviceSize offset=0;};
std::optional<IndirectCommand> indirectCommand(const TintDevice& device,const migoto::IssuedDraw& draw,unsigned words){
 if(!draw.indirect)return {};
 const auto& indirect=*draw.indirect;
 const auto& ref=indirect.buffer.buffer;
 const auto usage=iniBufferView(device,indirect.buffer);
 if(!usage||!(*usage&VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT)||indirect.offset%4||ref.offset%4||
    indirect.offset>ref.size||words*sizeof(uint32_t)>ref.size-indirect.offset||indirect.offset>UINT64_MAX-ref.offset)return {};
 return IndirectCommand{bufferHandle(ref),ref.offset+indirect.offset};
}
std::optional<IndirectCommand> indirectGraphics(const TintDevice& device,const migoto::IssuedDraw& issued){
 if(!issued.indirect)return {};
 const bool indexed=issued.kind=="drawindexedinstanced";
 if(indexed?!gpuCmdDrawIndexedIndirect.load():!gpuCmdDrawIndirect.load())return {};
 const auto& words=issued.indirect->words;
 if(!device.shaders.indirectFirstInstance&&(!words||(*words)[indexed?4:3]))return {};
 return indirectCommand(device,issued,indexed?5u:4u);
}
struct TextureExecution : TextureDraw {
 using ComputeRestore=SavedCompute;
 struct Dispatch {
  VkPipeline pipeline{};
  VkPipelineLayout layout{};
  VkDescriptorSet descriptors{};
  std::array<uint32_t,3> groups{};
  AttachmentTransferScope scope;
  std::optional<ParameterUpdate> parameters{};
  std::optional<IndirectCommand> indirect{};
  std::vector<migoto::BufferRef> writes{};
  bool immutableArguments=false,dynamicStorage=false;
  std::shared_ptr<BranchKernel> argumentKernel{};
 };
 struct Graphics {
  ms::vkcap::RenderDraw draw;
  TextureDraw bindings;
  std::optional<AttachmentTransferScope> parameterScope;
  std::optional<IndirectCommand> indirect{};
 };
 using Pass=std::variant<Graphics,Dispatch>;
 std::vector<Pass> before,after;
 AttachmentOperations attachments;
 std::optional<ComputeRestore> restoreCompute;
 bool passthrough=false,callerFallback=false;
};
struct TextureLayerPass {size_t beforeDraw,request;TextureExecution::Graphics pass;};
using TextureLayerPasses=std::vector<TextureLayerPass>;
void insertTextureLayers(std::vector<TextureExecution::Pass>& draws,TextureLayerPasses& layers){
 if(layers.empty())return;
 std::vector<TextureExecution::Pass> ordered;ordered.reserve(draws.size()+layers.size());
 size_t next=0;
 for(size_t i=0;i<=draws.size();++i){
  while(next<layers.size()&&layers[next].beforeDraw==i){ordered.emplace_back(std::move(layers[next++].pass));}
  if(i<draws.size()){ordered.push_back(std::move(draws[i]));}
 }
 draws.swap(ordered);
}
const char* transferScopeAtDraw(TintDevice& device,const TintCmd& command,const AttachmentOperations& operations,
                                size_t index,size_t preDraws,AttachmentTransferScope& target){
 if(const char* error=transferScopeError(device,command))return error;
 if(const auto* changed=operations.outputAtDraw(index,preDraws)){target=*changed;return nullptr;}
 if(const char* error=requestResumePass(device,command))return error;
 const auto& rec=command.targets;
 const auto pass=command.isolatedPass?command.isolatedPass:device.resumedPasses.at({rec.pass,rec.passGeneration});
 target={rec.framebuffer,rec.area,pass};
 return nullptr;
}
VkFormat computeImageFormat(unsigned format){
 switch(format){
  case SpvImageFormatRgba32f:return VK_FORMAT_R32G32B32A32_SFLOAT;
  case SpvImageFormatRgba16f:return VK_FORMAT_R16G16B16A16_SFLOAT;
  case SpvImageFormatR32f:return VK_FORMAT_R32_SFLOAT;
  case SpvImageFormatRgba8:return VK_FORMAT_R8G8B8A8_UNORM;
  case SpvImageFormatRgba8Snorm:return VK_FORMAT_R8G8B8A8_SNORM;
  case SpvImageFormatRgba32i:return VK_FORMAT_R32G32B32A32_SINT;
  case SpvImageFormatRgba16i:return VK_FORMAT_R16G16B16A16_SINT;
  case SpvImageFormatRgba8i:return VK_FORMAT_R8G8B8A8_SINT;
  case SpvImageFormatR32i:return VK_FORMAT_R32_SINT;
  case SpvImageFormatRgba32ui:return VK_FORMAT_R32G32B32A32_UINT;
  case SpvImageFormatRgba16ui:return VK_FORMAT_R16G16B16A16_UINT;
  case SpvImageFormatRgba8ui:return VK_FORMAT_R8G8B8A8_UINT;
  case SpvImageFormatR32ui:return VK_FORMAT_R32_UINT;
  default:return VK_FORMAT_UNDEFINED;
 }
}
void observeTextureMatch(TextureUpload& upload,unsigned id,unsigned set,unsigned binding,
                         std::vector<TextureDraw::FirstImage>& firstImages){
 if(id>=upload.assets.size()||id>=upload.imageKeys.size()||upload.assets[id].raw.empty())return;
 auto& timing=upload.textureTiming[upload.imageKeys[id]];
 if(!timing.firstMatch){timing.firstMatch=textureNow();}
 if(!timing.firstBound){firstImages.push_back({set,binding,id});}
}
void noteUnsupportedIni(TintDevice::TextureLogic& logic,unsigned profile,const std::string& reason){
 if(logic.reported.size()<64&&logic.reported.insert(reason).second){
  T().noteTextureEvent("vulkan-ini-unsupported",T().renderMods.at(profile)+" "+reason);
 }
}
bool withinCallerGeometry(const ms::vkcap::RenderDraw& draw,const ms::vkcap::RenderDraw& caller){
 if(draw.opaque()||caller.opaque())return false;
 const auto fits=[](auto at,auto length,auto first,auto total){
  return at>=first&&uint64_t(at)+length<=uint64_t(first)+total;
 };
 return draw.indexed==caller.indexed&&draw.baseVertex==caller.baseVertex&&
        fits(draw.first,draw.count,caller.first,caller.count)&&
        fits(draw.firstInstance,draw.instances,caller.firstInstance,caller.instances);
}
std::optional<ms::vkcap::RenderDraw> replayDraw(const migoto::IssuedDraw& call,const ms::vkcap::RenderDraw& caller,bool independent=false){
 using ms::vkcap::RenderDraw;
 if(call.fromCaller)return caller;
 const auto args=call.explicitArguments();
 if(!args)return {};
 const RenderDraw result{args->indexed,args->count,args->instances,args->first,args->firstInstance,args->baseVertex};
 if(independent){return result;}
 if(!withinCallerGeometry(result,caller))return {};
 return result;
}
std::optional<ms::vkcap::RenderDraw> replayAutomaticIndices(const migoto::IssuedDraw& call,const ms::vkcap::RenderDraw& caller,
                                                          const TextureProgram::Original& program){
 const bool instanced=call.kind=="drawindexedinstanced";
 if(!instanced&&call.kind!="drawindexed")return {};
 const auto ref=call.bindings.find("ib");
 if(ref==call.bindings.end()||ref->second.kind!=migoto::Ref::Mod)return {};
 const auto asset=program.buffers.find(ref->second.resource);
 if(asset==program.buffers.end())return {};
 const auto stride=asset->second->indexWidth;
 if(!stride)return {};
 return ms::vkcap::RenderDraw{true,uint32_t(asset->second->bytes.size()/stride),
  instanced?caller.instances:1,0,instanced?caller.firstInstance:0,0};
}
std::optional<ms::vkcap::RenderDraw> replayNativeTexFxAuto(const migoto::IssuedDraw& call,const ms::vkcap::RenderDraw& caller,
                                                          VkCommandBuffer command,const TintCmd& bind){
 if(caller.opaque()||(call.kind!="drawindexedinstanced"&&call.kind!="drawindexed"))return {};
 const auto index=T().boundDrawIndex(gpuHandle(command));
 if(!index||index->handle!=gpuHandle(bind.index)||index->offset!=bind.indexOffset)return {};
 const auto bytes=bind.indexSize==VK_WHOLE_SIZE?index->size:bind.indexSize;
 const unsigned width=bind.indexType==VK_INDEX_TYPE_UINT16?2:bind.indexType==VK_INDEX_TYPE_UINT32?4:0;
 if(!width||bytes>index->size||bytes/width>UINT32_MAX)return {};
 const bool instanced=call.kind=="drawindexedinstanced";
 const ms::vkcap::RenderDraw range{true,uint32_t(bytes/width),instanced?caller.instances:1,
                                  0,instanced?caller.firstInstance:0,0};
 // No CPU shadow is required when the caller already proves all the referenced indices and vertices.
 return withinCallerGeometry(range,caller)?std::optional(range):std::nullopt;
}
std::optional<ms::vkcap::RenderDraw> replayTexFxLayer(const migoto::IssuedDraw& call,const ms::vkcap::RenderDraw& caller,
                                                     const TextureProgram::Original& program,VkCommandBuffer command,
                                                     const TintCmd& bind,bool ownGeometry){
 if(!call.automatic)return replayDraw(call,caller,ownGeometry);
 if(call.bindings.count("ib"))return replayAutomaticIndices(call,caller,program);
 return replayNativeTexFxAuto(call,caller,command,bind);
}
using TextureTargets=std::map<std::string,std::pair<unsigned,unsigned>>;
struct DescriptorSource {unsigned set,binding;uint64_t range;};
using DescriptorSources=std::map<std::string,DescriptorSource>;
struct VertexSource {unsigned slot;ms::vkcap::ResourceBinding buffer;std::string identity;};
using VertexSources=std::map<std::string,VertexSource>;
VertexSources vertexSources(VkCommandBuffer command,const TintDevice& device,const TintCmd& bind){
 VertexSources sources;
 const auto formats=device.vertexFormats.find(bind.pipeline);
 if(formats==device.vertexFormats.end())return sources;
 for(const auto& entry:formats->second){
  const auto slot=entry.first;
  const auto captured=T().boundDrawVertex(gpuHandle(command),slot);
  if(!captured)continue;
  const auto key="vb"+std::to_string(slot);
  const auto identity=key+"/"+std::to_string(captured->generation)+"/"+std::to_string(captured->offset)+"/"+std::to_string(captured->size);
  sources.emplace(key,VertexSource{slot,*captured,identity});
 }
 return sources;
}
unsigned vertexFormatBytes(VkFormat format){
 constexpr std::array<std::tuple<VkFormat,VkFormat,unsigned>,16> widths{{
  {VK_FORMAT_R8_UNORM,VK_FORMAT_R8_SRGB,1},{VK_FORMAT_R8G8_UNORM,VK_FORMAT_R8G8_SRGB,2},
  {VK_FORMAT_R8G8B8_UNORM,VK_FORMAT_B8G8R8_SRGB,3},{VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_A8B8G8R8_SRGB_PACK32,4},
  {VK_FORMAT_A2R10G10B10_UNORM_PACK32,VK_FORMAT_A2B10G10R10_SINT_PACK32,4},
  {VK_FORMAT_R16_UNORM,VK_FORMAT_R16_SFLOAT,2},{VK_FORMAT_R16G16_UNORM,VK_FORMAT_R16G16_SFLOAT,4},
  {VK_FORMAT_R16G16B16_UNORM,VK_FORMAT_R16G16B16_SFLOAT,6},{VK_FORMAT_R16G16B16A16_UNORM,VK_FORMAT_R16G16B16A16_SFLOAT,8},
  {VK_FORMAT_R32_UINT,VK_FORMAT_R32_SFLOAT,4},{VK_FORMAT_R32G32_UINT,VK_FORMAT_R32G32_SFLOAT,8},
  {VK_FORMAT_R32G32B32_UINT,VK_FORMAT_R32G32B32_SFLOAT,12},{VK_FORMAT_R32G32B32A32_UINT,VK_FORMAT_R32G32B32A32_SFLOAT,16},
  {VK_FORMAT_R64_UINT,VK_FORMAT_R64_SFLOAT,8},{VK_FORMAT_R64G64_UINT,VK_FORMAT_R64G64_SFLOAT,16},
  {VK_FORMAT_R64G64B64_UINT,VK_FORMAT_R64G64B64_SFLOAT,24}
 }};
 for(const auto& [first,last,size]:widths){if(format>=first&&format<=last)return size;}
 return 0;
}
VkFormat iniTypedFormat(std::string_view format){
 static const std::map<std::string_view,VkFormat> formats{
  {"r8_unorm",VK_FORMAT_R8_UNORM},{"r8_uint",VK_FORMAT_R8_UINT},{"r8_snorm",VK_FORMAT_R8_SNORM},{"r8_sint",VK_FORMAT_R8_SINT},
  {"61",VK_FORMAT_R8_UNORM},{"62",VK_FORMAT_R8_UINT},{"63",VK_FORMAT_R8_SNORM},{"64",VK_FORMAT_R8_SINT},
  {"r16_unorm",VK_FORMAT_R16_UNORM},{"r16_snorm",VK_FORMAT_R16_SNORM},{"r16_sint",VK_FORMAT_R16_SINT},{"r32_sint",VK_FORMAT_R32_SINT},
  {"r16_uint",VK_FORMAT_R16_UINT},{"r32_uint",VK_FORMAT_R32_UINT},{"57",VK_FORMAT_R16_UINT},{"42",VK_FORMAT_R32_UINT},
  {"r16_float",VK_FORMAT_R16_SFLOAT},{"r16g16_float",VK_FORMAT_R16G16_SFLOAT},{"r16g16b16a16_float",VK_FORMAT_R16G16B16A16_SFLOAT},
  {"r32_float",VK_FORMAT_R32_SFLOAT},{"r32g32_float",VK_FORMAT_R32G32_SFLOAT},
  {"r32g32b32_float",VK_FORMAT_R32G32B32_SFLOAT},{"r32g32b32a32_float",VK_FORMAT_R32G32B32A32_SFLOAT},
  {"r8g8b8a8_unorm",VK_FORMAT_R8G8B8A8_UNORM},{"r8g8b8a8_uint",VK_FORMAT_R8G8B8A8_UINT},
  {"r8g8b8a8_unorm_srgb",VK_FORMAT_R8G8B8A8_SRGB},{"b8g8r8a8_unorm",VK_FORMAT_B8G8R8A8_UNORM},
  {"b8g8r8a8_unorm_srgb",VK_FORMAT_B8G8R8A8_SRGB},{"r11g11b10_float",VK_FORMAT_B10G11R11_UFLOAT_PACK32},
  {"r8g8b8a8_snorm",VK_FORMAT_R8G8B8A8_SNORM},{"r8g8b8a8_sint",VK_FORMAT_R8G8B8A8_SINT},
  {"r16g16_unorm",VK_FORMAT_R16G16_UNORM},{"r16g16_snorm",VK_FORMAT_R16G16_SNORM},
  {"r16g16b16a16_unorm",VK_FORMAT_R16G16B16A16_UNORM},{"r16g16b16a16_snorm",VK_FORMAT_R16G16B16A16_SNORM},
  {"r32g32_uint",VK_FORMAT_R32G32_UINT},{"r32g32b32_uint",VK_FORMAT_R32G32B32_UINT},
  {"r32g32b32a32_uint",VK_FORMAT_R32G32B32A32_UINT},{"r10g10b10a2_unorm",VK_FORMAT_A2B10G10R10_UNORM_PACK32}
 };
 const auto at=formats.find(format);
 return at==formats.end()?VK_FORMAT_UNDEFINED:at->second;
}
bool bindTexelBuffer(TintDevice& device,TintCmd& command,const ShaderResourceAssets& program,
                     const migoto::Ref& ref,const customShader::Resource& shader,
                     VkBuffer& buffer,VkBufferView& view,std::string& reason){
 const auto found=program.buffers.find(ref.resource);
 if(ref.kind!=migoto::Ref::Mod||found==program.buffers.end()||!found->second->texels){
  reason="纹素槽需要指定 format 的只读 INI Buffer";return false;
 }
 const auto& asset=found->second;
 const auto native=customShader::attachmentColor(asset->typedFormat).kind;
 const auto expected=customShader::attachmentColor(shader.sampledScalar).kind;
 if(shader.dimension!=SpvDimBuffer||expected==customShader::ColorOutput::Unknown||native!=expected){
  reason="Buffer 的格式与 SPIR-V 纹素数值类型不符";return false;
 }
 const auto ready=device.iniBuffers.find(asset);
 if(ready==device.iniBuffers.end()||!ready->second.buffer){reason="类型化 Buffer 尚未就绪";return false;}
 if(ready->second.texelError){reason=ready->second.texelError;return false;}
 if(!ready->second.texelView){
  device.pendingTexelViews.insert(asset);reason="Vulkan BufferView 正在准备";return false;
 }
 buffer=ready->second.buffer;view=ready->second.texelView;
 command.pinBuffer(buffer);
 return true;
}
bool bindIniParams(TintDevice& device,TintCmd& command,const migoto::IssuedDraw& issued,
                   VkImageView& view,std::optional<ParameterUpdate>& update,std::string& reason,bool immutable=false){
 auto& shader=device.shaders;
 if(shader.parameterImagesUnsupported||(!immutable&&!gpuCmdUpdateBuffer.load())||!upCmdCopyBufferToImage.load()||
    !graphicsRecordingQueue(device,command)){
  reason="当前 Vulkan 队列无法更新一维 IniParams";return false;
 }
 const auto& params=issued.shaderParams;
 const int last=params.empty()?0:std::max(0,params.rbegin()->first.first);
 if(last>=512){reason="IniParams 索引超过 512 行的支持范围";return false;}
 const auto width=unsigned(last)+1;
 ms::Bytes data(size_t(width)*16);
 constexpr std::string_view components="xyzw";
 for(const auto& [param,value]:params){
  const auto [index,component]=param;
  const auto lane=components.find(component);
  if(index>=0&&lane<4){std::memcpy(data.data()+index*16+lane*4,&value,sizeof value);}
 }
 if(immutable){
  const auto found=shader.parameterSnapshots.lower_bound(data);
  if((found==shader.parameterSnapshots.end()||found->first!=data)&&shader.parameterSnapshots.size()>=16){
   reason="Vulkan IniParams 只读快照缓存暂满";return false;
  }
  const auto row=shader.parameterSnapshots.try_emplace(found,std::move(data));
  auto& image=row->second;
  image.usedFrame=device.renderFrame;
  if(!image.gpu.view||device.upload.initializingResource==image.lease){
   if(!image.gpu.view&&image.retryAt<=device.upload.clock){shader.parameterSnapshotRequests.insert(&row->first);}
   reason="Vulkan IniParams 只读快照正在准备";return false;
  }
  view=image.gpu.view;
  command.attachmentPins.insert(image.lease);
  return true;
 }
 if(!shader.parameterImages.count(width)&&shader.parameterImages.size()>=32){
  reason="Vulkan IniParams 图像缓存暂满";return false;
 }
 auto& image=shader.parameterImages[width];
 image.usedFrame=device.renderFrame;
 if(!image.gpu.view){
  if(image.retryAt<=device.upload.clock){shader.parameterImageRequests.insert(width);}
  reason="Vulkan IniParams 图像正在准备";return false;
 }
 view=image.gpu.view;
 update=ParameterUpdate{image.staging.buffer,image.gpu.image,std::move(data)};
 command.attachmentPins.insert(image.lease);
 return true;
}
bool validateIniGeometry(const ms::vkcap::RenderDraw& draw,const IniGeometry* index,
                         const std::map<unsigned,VertexFormat>& formats,
                         const std::array<uint64_t,maxSkinVertexBindings>& lengths){
 if(formats.empty()||!draw.count||!draw.instances)return false;
 uint64_t last=uint64_t(draw.first)+draw.count-1;
 const auto lastInstance=uint64_t(draw.firstInstance)+draw.instances-1;
 if(draw.indexed){
  const auto range=index?index->range(draw.first,draw.count):std::nullopt;
  if(!range||int64_t(range->first)+draw.baseVertex<0)return false;
  last=uint64_t(int64_t(range->second)+draw.baseVertex);
 }
 if(last>UINT32_MAX||lastInstance>UINT32_MAX)return false;
 for(const auto& [slot,format]:formats){
  if(format.attributes.empty())continue;
  uint64_t end=0;
  for(const auto& [offset,kind]:format.attributes){
   const auto width=vertexFormatBytes(kind);
   if(!width)return false;
   end=std::max(end,uint64_t(offset)+width);
  }
  if(format.stride&&end>format.stride)return false;
  const auto bytes=lengths.at(slot);
  const auto element=format.rate==VK_VERTEX_INPUT_RATE_INSTANCE?lastInstance:last;
  if(end>bytes||(format.stride&&element>(bytes-end)/format.stride))return false;
 }
 return true;
}
bool restorableVertex(const TintCmd& bind,const VertexSource& source){
 return gpuHandle(bind.vertex[source.slot])==source.buffer.handle&&bind.vertexOffset[source.slot]==source.buffer.offset;
}
// Draw = auto uses the range in VB0 at this command. The other vertex bindings still need to fit that draw.
std::optional<ms::vkcap::RenderDraw> planAutomaticVertices(
 const std::map<std::string,migoto::Ref>& bindings,const VertexSources& sources,const ShaderResourceAssets* assets,
 bool vertexless,TintDevice& device,TintCmd& command,std::vector<TextureDraw::VertexBinding>& replacements,std::string& reason){
 using migoto::Ref;
 struct Stream {
  uint64_t bytes=0;uint32_t stride=0;VkBuffer buffer{};VkDeviceSize offset=0;
  IniGeometryAsset asset{};
  const VertexFormat* format=nullptr;
 };
 const auto formats=device.vertexFormats.find(command.pipeline);
 const auto sourceFor=[&](const std::string& slot)->std::optional<Stream>{
  const auto changed=bindings.find(slot);
  const auto* ref=changed==bindings.end()?nullptr:&changed->second;
  if(ref&&ref->kind==Ref::Null)return Stream{};
  if(ref&&ref->kind==Ref::Mod&&assets){
   if(const auto asset=assets->buffers.find(ref->resource);asset!=assets->buffers.end()){
    return Stream{asset->second->bytes.size(),asset->second->stride,{},0,asset->second};
   }
  }
  if(ref&&ref->kind==Ref::Buffer){
   const auto usage=iniBufferView(device,*ref);
   if(usage&&(vertexless||(*usage&VK_BUFFER_USAGE_VERTEX_BUFFER_BIT))){
    return Stream{ref->buffer.size,ref->buffer.stride,bufferHandle(ref->buffer),ref->buffer.offset};
   }
  }
  if((ref&&ref->kind!=Ref::Game)||formats==device.vertexFormats.end())return {};
  const auto at=ref?std::find_if(sources.begin(),sources.end(),[&](const auto& entry){return entry.second.identity==ref->resource;}):
                    sources.find(slot);
  if(at==sources.end())return {};
  const auto& source=at->second;
  const auto& format=formats->second.at(source.slot);
  return Stream{source.buffer.size,format.stride,reinterpret_cast<VkBuffer>(uintptr_t(source.buffer.handle)),
                source.buffer.offset,{},&format};
 };
 const auto first=sourceFor("vb0");
 if(!first||(first->bytes&&(!first->stride||first->bytes/first->stride>UINT32_MAX))){
  reason="draw = auto 无法确认 VB0 的绑定范围或 stride";return {};
 }
 const auto count=first->stride?uint32_t(first->bytes/first->stride):0;
 const ms::vkcap::RenderDraw draw{false,count,1,0,0,0};
 if(!count||vertexless)return draw;
 if(formats==device.vertexFormats.end()){
  reason="draw = auto 缺少可验证的 Vulkan 顶点布局";return {};
 }
 std::array<uint64_t,maxSkinVertexBindings> lengths{};
 for(const auto& [slot,format]:formats->second){
  if(format.attributes.empty())continue;
  const auto name="vb"+std::to_string(slot);
  auto stream=slot==0?first:sourceFor(name);
  if(!stream||!stream->bytes||stream->stride!=format.stride||(stream->format&&!(*stream->format==format))||
     (stream->asset&&stream->asset->typedFormat!=VK_FORMAT_UNDEFINED&&
      (format.attributes.size()!=1||format.attributes.front()!=std::make_pair(0u,stream->asset->typedFormat)))){
   reason=name+"：draw = auto 的顶点布局或范围不兼容";return {};
  }
  lengths[slot]=stream->bytes;
  if(stream->asset){
   const auto ready=device.iniBuffers.find(stream->asset);
   if(ready==device.iniBuffers.end()||!ready->second.buffer){
    reason=name+"：draw = auto 的独立顶点缓冲区尚未就绪";return {};
   }
   stream->buffer=ready->second.buffer;
  }
  const auto original=sources.find(name);
  if(original!=sources.end()&&original->second.buffer.handle==gpuHandle(stream->buffer)&&
     original->second.buffer.offset==stream->offset&&original->second.buffer.size>=stream->bytes)continue;
  if(original==sources.end()||!restorableVertex(command,original->second)){
   reason=name+"：draw = auto 无法完整恢复原顶点绑定";return {};
  }
  replacements.push_back({slot,command.vertex[slot],stream->buffer,original->second.buffer.offset,stream->offset});
  command.pinBuffer(stream->buffer);
 }
 if(!validateIniGeometry(draw,nullptr,formats->second,lengths)){
  reason="draw = auto 的顶点或实例范围超出实际绑定";return {};
 }
 return draw;
}
VkShaderStageFlags descriptorStages(const TintSet& set,unsigned binding){
 return set.mixed?set.mixed->bindings[binding].second:tintSlotStages(set.shape,binding);
}
migoto::BufferRef storeBufferRef(const ResourceBinding& binding){
 return {binding.handle,binding.generation,binding.offset,binding.size};
}
const char* sampleTemporaryAttachment(const TintDevice& device,TintCmd& command,const migoto::IssuedDraw& draw,
                                      const migoto::Ref& ref,const customShader::Resource& shader,VkImageView& view){
 const auto handle=attachmentView(ref.attachment);
 const auto* layout=device.targets.describe(handle,ref.attachment.generation);
 if(!ref.attachmentLease||!layout||!(layout->usage&VK_IMAGE_USAGE_SAMPLED_BIT)||
    layout->samples!=VK_SAMPLE_COUNT_1_BIT||!graphicsRecordingQueue(device,command)||
    !device.filterableTemporaryAttachments.count(layout->format)){
  return "临时图像缺少当前图形队列可采样的 Vulkan 视图或格式";
 }
 const auto& sampled=device.targets.views.at(handle);
 VkImageView selected=handle;
 const bool cube=sampled.type==VK_IMAGE_VIEW_TYPE_CUBE;
 if(shader.dimension!=(cube?SpvDimCube:SpvDim2D)||shader.depth||shader.multisampled||
    shader.arrayed!=(sampled.type==VK_IMAGE_VIEW_TYPE_2D_ARRAY)){
  return "临时附件与 Shader 的维度或数组类型不一致";
 }
 if(sampled.range.aspectMask&VK_IMAGE_ASPECT_DEPTH_BIT){
  if(shader.sampledScalar!=VK_FORMAT_R32_SFLOAT)return "临时深度附件需要浮点采样接口";
  if(sampled.range.aspectMask&VK_IMAGE_ASPECT_STENCIL_BIT){
   const auto depth=device.temporaryDepthViews.find(handle);
   if(depth==device.temporaryDepthViews.end())return "临时深度模板附件缺少独立深度采样视图";
   selected=depth->second;
  }
 }else if(sampled.range.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT){return "临时附件采样尚不支持模板视图";}
 for(const auto& [slot,output]:draw.outputs){
  if(output.kind!=migoto::Ref::Attachment)continue;
  const auto target=device.targets.views.find(attachmentView(output.attachment));
  if(target!=device.targets.views.end()&&sampled.image==target->second.image){
   return "同一图像不能同时作为 CustomShader 采样输入和活动附件";
  }
 }
 view=selected;
 command.attachmentPins.insert(ref.attachmentLease);
 return nullptr;
}
std::optional<VkImageView> nativeTemporaryView(const TintDevice& device,TintCmd& command,
                                               const migoto::Ref& ref,const VkDescriptorImageInfo& original,
                                               VkFramebuffer active){
 const auto& catalog=device.targets;
 const auto originalView=catalog.views.find(original.imageView);
 const auto sampler=device.samplers.find(original.sampler);
 const auto frame=catalog.framebuffers.find(active);
 if(!ref.attachmentLease||originalView==catalog.views.end()||sampler==device.samplers.end()||
    frame==catalog.framebuffers.end()||!graphicsRecordingQueue(device,command))return {};
 const auto originalImage=catalog.describe(original.imageView,originalView->second.generation);
 const auto handle=attachmentView(ref.attachment);
 const auto image=catalog.describe(handle,ref.attachment.generation);
 if(!originalImage||!image||originalImage->format!=image->format||originalImage->samples!=image->samples||
    image->samples!=VK_SAMPLE_COUNT_1_BIT||!(image->usage&VK_IMAGE_USAGE_SAMPLED_BIT))return {};
 const auto& view=catalog.views.at(handle);
 const auto& old=originalView->second;
 if(view.type!=old.type||view.range.levelCount!=old.range.levelCount||view.range.layerCount!=old.range.layerCount)return {};
 const auto area=attachments::mipExtent(image->size,view.range.baseMipLevel);
 const auto oldArea=attachments::mipExtent(originalImage->size,old.range.baseMipLevel);
 if(area.width!=oldArea.width||area.height!=oldArea.height)return {};
 for(const auto& [output,generation]:frame->second.views){
  if(!output)continue;
  if(!catalog.describe(output,generation)||catalog.views.at(output).image==view.image)return {};
 }
 const auto& sampling=sampler->second;
 if(sampling.magFilter==VK_FILTER_LINEAR||sampling.minFilter==VK_FILTER_LINEAR||
    sampling.mipmapMode==VK_SAMPLER_MIPMAP_MODE_LINEAR||sampling.anisotropyEnable){
  if(!device.filterableTemporaryAttachments.count(image->format))return {};
 }
 VkImageView selected=handle;
 const auto aspect=old.range.aspectMask;
 if(aspect==VK_IMAGE_ASPECT_DEPTH_BIT&&view.range.aspectMask==(VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT)){
  const auto depth=device.temporaryDepthViews.find(handle);
  if(depth==device.temporaryDepthViews.end())return {};
  selected=depth->second;
 }else if((aspect!=VK_IMAGE_ASPECT_COLOR_BIT&&aspect!=VK_IMAGE_ASPECT_DEPTH_BIT)||aspect!=view.range.aspectMask){
  return {};
 }
 command.attachmentPins.insert(ref.attachmentLease);
 return selected;
}
struct NativeScenePass {
 AttachmentTransferScope scope;
 std::vector<NativeSceneDraw> draws;
};
using SceneTextures=std::array<migoto::Ref,SceneInputCount>;
std::optional<NativeSceneDraw> planNativeSceneDraw(VkDevice logical,TintDevice& device,TintCmd& command,
                                                  const NativeSceneDraw& source,const AttachmentTransferScope& target,
                                                  const SceneTextures& inputs,std::string& reason){
 const auto found=device.shaders.originals.find(source.pipeline);
 if(found==device.shaders.originals.end()||found->second!=source.recipe||
    !source.recipe->alive.load(std::memory_order_acquire)||!readOnlySceneShaders(*found->second)){
  reason="原生绘制管线已失效";return {};
 }
 const auto& pass=target.resume->independent;
 const auto& outputs=source.recipe->attachments;
 if(pass->layout.formats.color!=outputs.color||pass->layout.formats.depth!=outputs.depth||
    pass->layout.formats.stencil!=outputs.stencil||pass->layout.samples!=source.recipe->samples.rasterizationSamples){
  reason="原生光照离屏附件接口不兼容";return {};
 }
 if((source.draw.indexed&&!cmdDrawIndexed.load())||(!source.draw.indexed&&!gpuCmdDraw.load())||
    (source.viewport&&!tintCmdSetViewport.load())||(source.scissor&&!gpuCmdSetScissor.load())||
    (source.stencil&&!gpuCmdSetStencilReference.load())||(source.rate&&!source.rate->command)||
    (source.index&&!source.indexRange&&!cmdBindIndexBuffer.load())){
  reason="缺少重放原生绘制状态的 Vulkan 入口";return {};
 }
 std::array<TintViews,8> views{};
 std::array<uint32_t,8> masks{};
 for(unsigned role=0;role<source.shader.inputs.size();++role){
  if(!source.shader.inputs[role])continue;
  const auto [set,binding]=*source.shader.inputs[role];
  const auto at=device.sets.find(source.descriptors.sets[set]);
  if(at==device.sets.end()||at->second.written!=writtenMask(at->second)||
     !(imageMask(at->second)&(1u<<binding))||!source.descriptors.offsets[set].empty()){
   reason="原生采样描述符不完整或与动态 Buffer 混合";return {};
  }
  const auto& old=at->second.images[binding];
  const auto& saved=source.samples[role];
  const auto orig=device.targets.views.find(old.imageView);
  const auto aspect=role==SceneDepth?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT;
  if(std::tie(saved.imageView,saved.sampler,saved.imageLayout)!=std::tie(old.imageView,old.sampler,old.imageLayout)||
     orig==device.targets.views.end()||sceneImage(device.targets,orig->first,orig->second.generation,aspect)!=source.images[role]){
   reason="原生绘制的附件采样绑定已变化";return {};
  }
  const auto output=nativeTemporaryView(device,command,inputs[role],old,target.framebuffer);
  if(!output||(views[set][binding]&&views[set][binding]!=*output)){
   reason="离屏采样槽的格式、深度视图或读写范围不兼容";return {};
  }
  views[set][binding]=*output;masks[set]|=1u<<binding;
 }
 ShaderPipelines::Cached* pipeline=nullptr;
 const auto replacement=queueShaderPipeline(device,source.pipeline,{},reason,pipeline,pass);
 if(!replacement)return {};
 auto result=source;
 result.pipeline=replacement;
 for(unsigned set=0;set<views.size();++set){
  if(!masks[set])continue;
  auto& current=device.sets.at(result.descriptors.sets[set]);
  const auto descriptors=tintClone(logical,device,current,nullptr,0,views[set],{},&command,{},masks[set]);
  if(!descriptors){reason="原生光照离屏描述符暂不可用";return {};}
  result.descriptors.sets[set]=descriptors;
 }
 command.pinPipeline(replacement);
 return result;
}
std::optional<NativeScenePass> planNativeScenePass(
 VkDevice logical,TintDevice& device,TintCmd& command,const std::vector<NativeSceneDraw>& source,
 const AttachmentTransferScope& target,const SceneTextures& inputs,std::string& reason){
 if(source.empty()||!target.resume||!target.resume->independent||!target.resume->independent->layout.detached||
    !target.framebuffer||target.framebuffer!=target.resume->framebuffer||
    !tintCmdBindPipeline.load()||!tintCmdBindDescriptorSets.load()||!upCmdBindVertexBuffers.load()||
    !device.targets.framebuffers.count(target.framebuffer)||transferScopeError(device,command)){
  reason="原生光照缺少独立的离屏通道";return {};
 }
 NativeScenePass result{target,{}};
 result.draws.reserve(source.size());
 for(const auto& draw:source){
  auto planned=planNativeSceneDraw(logical,device,command,draw,target,inputs,reason);
  if(!planned)return {};
  result.draws.push_back(std::move(*planned));
 }
 command.attachmentPins.insert(target.resume);
 return result;
}
std::optional<NativeScenePass> planNativeScenePass(
 VkDevice logical,TintDevice& device,TintCmd& command,const std::vector<NativeSceneDraw>& source,
 const OutputBindings& outputs,const SceneTextures& inputs,std::string& reason){
 if(source.empty()){reason="原生光照没有捕获可执行的绘制";return {};}
 const auto& recording=source.front().targets;
 const auto frame=device.targets.framebuffers.find(recording.framebuffer);
 const auto pass=device.targets.passes.find(recording.pass);
 if(frame==device.targets.framebuffers.end()||pass==device.targets.passes.end()||
    frame->second.generation!=recording.framebufferGeneration||pass->second.generation!=recording.passGeneration||
    std::any_of(source.begin(),source.end(),[&](const auto& draw){
     return draw.targets.pass!=recording.pass||draw.targets.passGeneration!=recording.passGeneration||
            draw.targets.framebuffer!=recording.framebuffer||draw.targets.framebufferGeneration!=recording.framebufferGeneration;
    })){
  reason="原生光照的附件录制已失效或跨越多个通道";return {};
 }
 const auto output=requestOutputFramebuffer(device,recording,frame->second,{},outputs,OutputChange::Detached,false);
 if(!output.pass){reason=output.error;return {};}
 return planNativeScenePass(logical,device,command,source,{output.pass->framebuffer,recording.area,output.pass},inputs,reason);
}
bool hasBoundedText(const ms::Bytes& bytes){
 // The stock layout shader reads through a terminator and can emit one record per glyph,
 // plus its header and final chunk. Its font table only covers the printable ASCII range.
 constexpr size_t maxGlyphs=4094;
 const auto limit=bytes.begin()+std::min(bytes.size(),maxGlyphs+1);
 const auto end=std::find(bytes.begin(),limit,0);
 return end!=bytes.begin()&&end!=limit&&std::all_of(bytes.begin(),end,[](uint8_t c){return c>=32&&c<=127;});
}
template<class Image>
bool bindComputeResources(VkDevice logical,TintDevice& device,TintCmd& command,const ShaderResourceAssets& data,Image imageAsset,
                          const migoto::IssuedDraw& issued,ShaderPipelines::Cached& pipeline,VkDescriptorSet& descriptors,
                          std::optional<ParameterUpdate>& parameters,std::vector<migoto::BufferRef>& writes,
                          bool boundedTextLayout,std::string& reason){
 if(pipeline.variant.extra.empty())return true;
 constexpr auto UBO=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,SSBO=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
 constexpr auto sampled=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,combined=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
 constexpr auto storage=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,samplerType=VK_DESCRIPTOR_TYPE_SAMPLER;
 ShaderPipelines::Cached::Values values{};
 for(size_t i=0;i<pipeline.variant.extra.size();++i){
  const auto& row=pipeline.variant.extra[i];
  const auto type=row.resource.type;
  const bool write=type==storage||(type==SSBO&&!row.resource.readOnly);
  const auto resource=[&](const char* prefix,unsigned base){
   if(row.binding>=256&&(row.binding<base||row.binding>=base+256)){
    reason="Compute 描述符不在对应的 HLSL 寄存器范围";return migoto::Ref{};
   }
   const auto slot=std::string("cs-")+prefix+std::to_string(row.binding%256+row.element);
   reason=slot+" 缺少兼容的 INI 资源绑定";
   const auto at=issued.bindings.find(slot);
   return at==issued.bindings.end()?migoto::Ref{}:at->second;
  };
  auto& [view,sampler,buffer,range,layout,texels]=values[i];
  if(type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER){
   const auto ref=resource("t",0);
   if(boundedTextLayout&&row.binding==113){
    const auto text=data.buffers.find(ref.resource);
    if(ref.kind!=migoto::Ref::Mod||text==data.buffers.end()||text->second->typedFormat!=VK_FORMAT_R8_UINT||
       !hasBoundedText(text->second->bytes)){
     reason="原版 GIMI 排版需要有结束符的有界字体文本，当前资源等待 Android 文字适配";return false;
    }
   }
   if(!bindTexelBuffer(device,command,data,ref,row.resource,buffer,texels,reason))return false;
   continue;
  }
  if(type==UBO||type==SSBO){
   const auto ref=type==UBO?resource("cb",512):write?resource("u",256):resource("t",0);
   const auto needed=type==UBO?VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT:VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
   const uint64_t maxRange=type==UBO?16384u:1u<<27;
   if(ref.kind==migoto::Ref::Buffer){
    const auto usage=iniBufferView(device,ref);
    if(!usage||!(*usage&needed)||ref.buffer.offset)return false;
    if(ref.buffer.stride&&row.resource.structureStride&&ref.buffer.stride!=row.resource.structureStride){
     reason="Compute StructuredBuffer 的 stride 与 SPIR-V ArrayStride 不符";return false;
    }
    buffer=bufferHandle(ref.buffer);range=ref.buffer.size;
    if(write){writes.push_back(ref.buffer);}
   }else if(!write&&ref.kind==migoto::Ref::Mod){
    const auto asset=data.buffers.find(ref.resource);
    if(asset==data.buffers.end())return false;
    const auto ready=device.iniBuffers.find(asset->second);
    if(ready==device.iniBuffers.end()||!ready->second.buffer){reason="Compute 输入 Buffer 尚未就绪";return false;}
    buffer=ready->second.buffer;range=ready->second.size;
   }else{return false;}
   if(range<std::max(4u,row.resource.bytes)||range>maxRange){reason="Compute Buffer 范围超出已验证限制";return false;}
   if(boundedTextLayout&&((row.binding==114&&range<72)||(row.binding==256&&range<65536))){
    reason="GIMI 排版 Buffer 范围小于上游字节布局";return false;
   }
   command.pinBuffer(buffer);
   continue;
  }
  if(type==storage){
   const auto ref=resource("u",256);
   if(ref.kind!=migoto::Ref::Attachment||!ref.attachmentLease)return false;
   view=attachmentView(ref.attachment);
   const auto* image=device.targets.describe(view,ref.attachment.generation);
   const auto format=computeImageFormat(row.resource.format);
   if(!image||format==VK_FORMAT_UNDEFINED||image->format!=format||!(image->usage&VK_IMAGE_USAGE_STORAGE_BIT)||
      row.resource.dimension!=SpvDim2D||row.resource.multisampled||image->samples!=VK_SAMPLE_COUNT_1_BIT){
    reason="Compute 可写图像需要与 SPIR-V 格式相符的单采样 STORAGE 视图";return false;
   }
   const auto& imageView=device.targets.views.at(view);
   if(imageView.range.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT||imageView.range.levelCount!=1||
      imageView.type!=(row.resource.arrayed?VK_IMAGE_VIEW_TYPE_2D_ARRAY:VK_IMAGE_VIEW_TYPE_2D))return false;
   for(const auto& [slot,output]:issued.outputs){
    if(output.kind!=migoto::Ref::Attachment)continue;
    const auto active=device.targets.views.find(attachmentView(output.attachment));
    if(active!=device.targets.views.end()&&active->second.image==imageView.image){
     reason="Compute 可写图像仍被绑定为渲染输出";return false;
    }
   }
   layout=VK_IMAGE_LAYOUT_GENERAL;
   command.attachmentPins.insert(ref.attachmentLease);
   continue;
  }
  if(type==sampled||type==combined){
   const auto ref=resource("t",0);
   if(boundedTextLayout&&row.binding==100&&ref.kind!=migoto::Ref::Mod){
    reason="GIMI 排版需要包含字宽数据的共享字体";return false;
   }
   if(customShader::iniParamsBinding(row.binding,row.resource)&&
      (ref.kind==migoto::Ref::None||(ref.kind==migoto::Ref::Mod&&data.parameterBuffers.count(ref.resource)))){
    if(!bindIniParams(device,command,issued,view,parameters,reason))return false;
    continue;
   }
   if(row.resource.dimension!=SpvDim2D||row.resource.depth||row.resource.arrayed||row.resource.multisampled){
    reason="Compute 采样目前需要普通 2D 纹理";return false;
   }
   if(ref.kind==migoto::Ref::Attachment){
    if(const auto* error=sampleTemporaryAttachment(device,command,issued,ref,row.resource,view)){reason=error;return false;}
    layout=VK_IMAGE_LAYOUT_GENERAL;
   }else{
    if(ref.kind!=migoto::Ref::Mod)return false;
    const auto image=imageAsset(ref.resource);
    if(!image)return false;
    if(boundedTextLayout&&row.binding==100){
     if(*image>=device.upload.assets.size())return false;
     const auto& font=device.upload.assets[*image];
     if(!font.decodedPublic||font.ref.w!=256||font.ref.h!=96||!font.ref.linear(font.linear)){
      reason="GIMI 排版字体的度量布局或采样色彩空间不符";return false;
     }
    }
    view=skinImage(device.upload,*image);
    if(!view){reason="Compute 输入贴图尚未就绪";return false;}
   }
  }
  if(type==combined||type==samplerType){
   const auto ref=resource("s",768);
   const auto asset=data.shaderSamplers.find(ref.resource);
   if(ref.kind!=migoto::Ref::Mod||asset==data.shaderSamplers.end())return false;
   sampler=iniSampler(logical,device.shaders,asset->second);
   if(!sampler)return false;
  }
  if(!view&&!sampler){reason="Compute 描述符类型尚未接入 "+std::to_string(type);return false;}
 }
 descriptors=extraShaderSet(logical,device,pipeline,values,command);
 if(!descriptors){reason="Compute 描述符池暂满";return false;}
 return true;
}
// Only package geometry is immutable for the lifetime of a recording. Never
// replace GPU-produced arguments or a mapped game buffer with a CPU snapshot.
bool immutableDispatchGroups(const migoto::IssuedDraw::Indirect& args,std::array<uint32_t,3>& groups){
 const auto& source=args.buffer;
 if(source.kind!=migoto::Ref::Mod||!source.bufferLease||source.buffer.offset||args.offset%4)return false;
 const auto asset=std::static_pointer_cast<const IniGeometry>(source.bufferLease);
 constexpr size_t bytes=3*sizeof(uint32_t);
 if(source.buffer.size!=asset->bytes.size()||args.offset>asset->bytes.size()||bytes>asset->bytes.size()-args.offset)return false;
 std::memcpy(groups.data(),asset->bytes.data()+args.offset,bytes);
 return true;
}
template<class Resolve,class Image>
std::optional<TextureExecution::Dispatch> planComputeDispatch(
 VkDevice logical,TintDevice& device,TintCmd& bind,const ShaderResourceAssets& assets,
 Resolve shader,Image image,const migoto::IssuedDraw& issued,const AttachmentOperations& attachments,
 size_t index,size_t preDraws,std::optional<TextureExecution::ComputeRestore>& restore,std::string& reason){
 if(device.shaders.descriptorGuard){reason=device.shaders.descriptorGuard;return {};}
 if(!restore){
  const auto recipe=device.shaders.layouts.find(bind.computeRestoreLayout);
  if(bind.computeRestoreUnknown||(bind.computeRestoreLayout&&
     (recipe==device.shaders.layouts.end()||recipe->second!=bind.computeRestoreRecipe))){
   reason="游戏 Compute 描述符绑定无法完整恢复";return {};
  }
  restore=TextureExecution::ComputeRestore{bind.compute,bind.computeRestoreLayout,
                                            bind.computeRestoreSets,bind.computeRestoreOffsets};
 }
 TextureExecution::Dispatch dispatch;
 if(issued.indirect){
  dispatch.indirect=indirectCommand(device,issued,3);
  if(!gpuCmdDispatchIndirect.load()||!dispatch.indirect){reason="dispatchindirect 需要有效的 Vulkan INDIRECT_BUFFER 范围";return {};}
  dispatch.immutableArguments=immutableDispatchGroups(*issued.indirect,dispatch.groups);
  dispatch.dynamicStorage=issued.indirect->buffer.kind==migoto::Ref::Buffer&&
   (iniBufferView(device,issued.indirect->buffer).value_or(0)&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
  if(dispatch.immutableArguments||issued.indirect->words){
   for(size_t axis=0;axis<3;++axis){
    const auto groups=dispatch.immutableArguments?dispatch.groups[axis]:(*issued.indirect->words)[axis];
    if(groups>device.shaders.computeGroupLimit[axis]){
     reason="dispatchindirect 工作组数量超出设备限制";return {};
    }
   }
  }else if(issued.indirect->buffer.kind!=migoto::Ref::Buffer||
            std::any_of(device.shaders.computeGroupLimit.begin(),device.shaders.computeGroupLimit.end(),[](auto limit){return limit<65535;})){
   reason="无法验证游戏间接参数或设备的工作组上限";return {};
  }
 }else{
  if(issued.args.size()!=dispatch.groups.size()){reason="dispatch 需要三个整数参数";return {};}
  for(size_t axis=0;axis<dispatch.groups.size();++axis){
   const double value=issued.args[axis];
   if(!std::isfinite(value)||value<0||value>device.shaders.computeGroupLimit[axis]||value!=std::floor(value)){
    reason="dispatch 工作组数量超出设备限制";return {};
   }
   dispatch.groups[axis]=uint32_t(value);
  }
 }
 const auto pool=device.families.find(bind.pool);
 if(!upCmdDispatch.load()||pool==device.families.end()||!device.shaders.computeFamilies.count(pool->second)){
  reason="当前 Vulkan 图形队列不支持 Compute 调度";return {};
 }
 bool boundedTextLayout=false;
 auto* pipeline=queueComputePipeline(device,shader,issued.shaderStack,boundedTextLayout,reason);
 if(!pipeline)return {};
 if(boundedTextLayout&&(dispatch.indirect||dispatch.groups!=std::array<uint32_t,3>{1,1,1})){
  reason="GIMI 排版着色器需要单个 Compute 工作组";return {};
 }
 if(const auto* error=transferScopeAtDraw(device,bind,attachments,index,preDraws,dispatch.scope)){
  reason=error;return {};
 }
 dispatch.pipeline=pipeline->variant.handle;dispatch.layout=pipeline->variant.layout;
 if(!bindComputeResources(logical,device,bind,assets,image,issued,*pipeline,dispatch.descriptors,
                          dispatch.parameters,dispatch.writes,boundedTextLayout,reason))return {};
 if(dispatch.indirect){bind.pinBuffer(dispatch.indirect->buffer);}
 return dispatch;
}
void describeDrawBuffers(migoto::DrawInfo& draw,TintDevice& device,const TintCmd& bind,VkCommandBuffer command,
                         const migoto::Engine& logic,const std::map<std::string,IniGeometryAsset>* packed,
                         bool compute,bool observation){
 const auto usesBuffers=[](const auto& engine){return engine.hasStoreCommands||engine.hasRuntimeResources;};
 if(!observation&&!usesBuffers(logic)&&!(logic.publicScope&&usesBuffers(*logic.publicScope)))return;
 draw.validBuffer=[&device](const migoto::Ref& ref){return bool(iniBufferView(device,ref));};
 draw.allocateBuffer=[&device,&bind](uint64_t scope,const std::string& name,const migoto::Ref& source){
  return requestTemporaryBuffer(device,bind,scope,name,source);
 };
 draw.declaredBuffer=[&device,&bind](uint64_t scope,const std::string& name,const migoto::BufferDeclaration& spec){
  return requestDeclaredBuffer(device,bind,scope,name,spec);
 };
 draw.checkBufferCopy=[&device,command](const migoto::Ref& source){
  return checkBufferCopy(device,gpuHandle(command),source);
 };
 if(packed)draw.resolveBuffer=[&device,packed](const migoto::Ref& ref)->migoto::ResourceAllocation{
  if(ref.kind!=migoto::Ref::Mod)return {};
  const auto asset=packed->find(ref.resource);
  if(asset==packed->end())return {};
  const auto gpu=device.iniBuffers.find(asset->second);
  if(gpu==device.iniBuffers.end()||!gpu->second.buffer)return {{},"转换包中的 Vulkan Buffer 尚未就绪"};
  auto source=ref;
  source.buffer={gpuHandle(gpu->second.buffer),gpu->second.generation,0,gpu->second.size};
  source.bufferLease=asset->second;
  return {source};
 };
 const auto id=device.shaders.descriptorGuard?0:gpuHandle(command);
 draw.readCpuBuffer=[id,packed](const migoto::Ref& ref,uint64_t offset)->std::optional<float>{
  if(ref.kind==migoto::Ref::Mod&&packed){
   const auto asset=packed->find(ref.resource);
   if(asset!=packed->end())return migoto::storedFloat(asset->second->bytes,offset);
  }
  if(ref.kind!=migoto::Ref::Game||!id||!ref.buffer)return {};
  const auto& buffer=ref.buffer;
  return T().recordedBufferValue(id,{ResourceKind::Constant,buffer.handle,buffer.offset,buffer.size,buffer.generation},offset);
 };
 if(!id)return;
 const auto layout=device.shaders.layouts.find(compute?bind.computeRestoreLayout:(bind.sampledLayout?bind.sampledLayout:bind.layout));
 if(layout==device.shaders.layouts.end())return;
 const auto descriptor=[compute,layout=layout->second.get()](const std::string& slot,std::string_view suffix,
                                                              ResourceKind kind)->std::optional<ms::vkcap::ResourceSlot>{
  const auto stage=compute?(slot.compare(0,3,"cs-")==0?VK_SHADER_STAGE_COMPUTE_BIT:VkShaderStageFlagBits(0)):
                           slot.compare(0,3,"ps-")==0?VK_SHADER_STAGE_FRAGMENT_BIT:
                           slot.compare(0,3,"vs-")==0?VK_SHADER_STAGE_VERTEX_BIT:VkShaderStageFlagBits(0);
  const auto prefix=3+suffix.size();
  if(!stage||slot.size()<=prefix||slot.compare(3,suffix.size(),suffix)!=0)return {};
  unsigned ordinal=0;
  const auto end=slot.data()+slot.size();
  const auto number=std::from_chars(slot.data()+prefix,end,ordinal);
  if(number.ec!=std::errc{}||number.ptr!=end)return {};
  const auto set=ordinal>=32?(ordinal-32)/tintBindings:0;
  const auto binding=ordinal>=32?(ordinal-32)%tintBindings:ordinal;
  if((ordinal>=32&&!set)||set>=layout->sets.size())return {};
  const auto& bindings=layout->sets[set]->bindings;
  const auto slotInfo=std::find_if(bindings.begin(),bindings.end(),[&](const auto& item){return item.binding==binding;});
  if(slotInfo==bindings.end()||slotInfo->descriptorCount!=1||!(slotInfo->stageFlags&stage))return {};
  const auto type=slotInfo->descriptorType;
  if(kind==ResourceKind::Constant&&type!=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER&&type!=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC)return {};
  if(kind==ResourceKind::Texture&&type!=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER&&type!=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE)return {};
  return ms::vkcap::ResourceSlot{kind,unsigned(set),unsigned(binding)};
 };
 draw.bufferAt=[id,compute,descriptor](const std::string& name)->migoto::Ref{
  const auto slot=descriptor(name,"cb",ResourceKind::Constant);
  const auto resolved=slot?T().boundDrawDescriptor(id,*slot,compute):std::nullopt;
  if(!resolved)return {};
  auto ref=migoto::Ref::game(0);ref.hashKnown=false;ref.buffer=storeBufferRef(*resolved);
  return ref;
 };
 if(observation){draw.sampledAt=[id,compute,descriptor](const std::string& name)->migoto::Ref{
  const auto slot=descriptor(name,"t",ResourceKind::Texture);
  const auto hash=slot?T().observedResource(id,compute,*slot):std::nullopt;
  return hash?migoto::Ref::game(*hash):migoto::Ref{};
 };}
}
PresentImage* presentImage(VkDevice device,TintDevice& dev,uint32_t family,const VkPresentInfoKHR& info){
 const auto swapchain=info.pSwapchains[0];
 const auto index=info.pImageIndices[0];
 auto& cached=dev.presentImages[swapchain];
 if(const auto found=cached.find(index);found!=cached.end())return &found->second;
 if(!gpuCreateRenderPass.load()||!gpuDestroyRenderPass.load()||!gpuCreateFramebuffer.load()||!gpuDestroyFramebuffer.load()||
    !gpuCmdBeginRenderPass.load()||!gpuCmdEndRenderPass.load()||!upCmdPipelineBarrier.load()||
    !tintCreateImageView.load()||!tintDestroyImageView.load()||!tintResetCommandPool.load()||
    !gpuCreateSemaphore.load()||!gpuDestroySemaphore.load())return nullptr;
 const auto& swap=dev.targets.swapchains.at(swapchain);
 PresentImage target;
 auto pass=std::make_shared<ResumedPass>();
 target.state.isolatedPass=pass;
 const VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,nullptr,0,swap.images[index],VK_IMAGE_VIEW_TYPE_2D,
                                 swap.format,{}, {VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}};
 constexpr auto color=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
 constexpr auto stage=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
 constexpr auto colorAccess=VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
 constexpr auto memory=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
 constexpr auto present=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
 const VkAttachmentDescription description{0,swap.format,VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_LOAD,VK_ATTACHMENT_STORE_OP_STORE,
                                           VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,present,present};
 const VkAttachmentReference output{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
 const VkSubpassDescription subpass{0,VK_PIPELINE_BIND_POINT_GRAPHICS,0,nullptr,1,&output,nullptr,nullptr,0,nullptr};
 constexpr std::array<VkSubpassDependency,2> dependencies{{
  {VK_SUBPASS_EXTERNAL,0,stage,color,memory,colorAccess,0},
  {0,VK_SUBPASS_EXTERNAL,color,stage,colorAccess,memory,0}
 }};
 const VkRenderPassCreateInfo renderPass{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,nullptr,0,1,&description,1,&subpass,
                                        uint32_t(dependencies.size()),dependencies.data()};
 const VkFramebufferCreateInfo frame{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,nullptr,0,{},1,&target.view,swap.size.width,swap.size.height,1};
 const VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,nullptr,VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,family};
 const VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,nullptr,0};
 const VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,nullptr,0};
 const auto fail=[&]()->PresentImage*{releasePresentImage(device,dev,target);return nullptr;};
 if(tintCreateImageView.load()(device,&view,nullptr,&target.view)!=VK_SUCCESS){target.view={};return fail();}
 if(gpuCreateRenderPass.load()(device,&renderPass,nullptr,&pass->handle)!=VK_SUCCESS){pass->handle={};return fail();}
 auto renderTarget=std::make_shared<OwnedRenderTarget>();
 renderTarget->device=device;renderTarget->destroy=gpuDestroyRenderPass.load();renderTarget->pass=pass->handle;
 renderTarget->layout.formats.color={swap.format};
 renderTarget->layout.standaloneExtent={swap.size.width,swap.size.height};
 pass->independent=std::move(renderTarget);
 auto framebuffer=frame;framebuffer.renderPass=pass->handle;
 if(gpuCreateFramebuffer.load()(device,&framebuffer,nullptr,&pass->framebuffer)!=VK_SUCCESS){pass->framebuffer={};return fail();}
 if(upCreateCommandPool.load()(device,&pool,nullptr,&target.state.pool)!=VK_SUCCESS){target.state.pool={};return fail();}
 const VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,target.state.pool,
                                             VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
 if(tintAllocateCommandBuffers.load()(device,&allocate,&target.command)!=VK_SUCCESS)return fail();
 if(upCreateFence.load()(device,&fence,nullptr,&target.fence)!=VK_SUCCESS){target.fence={};return fail();}
 if(gpuCreateSemaphore.load()(device,&semaphore,nullptr,&target.rendered)!=VK_SUCCESS){target.rendered={};return fail();}
 dev.targets.view(target.view,view);
 dev.targets.pass(pass->handle,renderPass);
 dev.targets.framebuffer(pass->framebuffer,framebuffer);
 const VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,pass->handle,pass->framebuffer,{{0,0},swap.size},0,nullptr};
 target.state.targets=dev.targets.begin(begin,VK_SUBPASS_CONTENTS_INLINE);
 if(!target.state.targets.pass)return fail();
 dev.unprotectedPools.insert(target.state.pool);
 dev.families.emplace(target.state.pool,family);
 return &cached.emplace(index,std::move(target)).first->second;
}
void retirePresentCommands(VkDevice device,TintDevice& dev){
 for(auto& swap:dev.presentImages)for(auto& [index,image]:swap.second){
  if(image.pending&&upGetFenceStatus.load()(device,image.fence)==VK_SUCCESS){
   image.pending=false;
   image.state.forgetPins();
   image.state.gpuSets.clear();image.state.gpuBuffers.clear();image.state.gpuPipelines.clear();
   image.state.attachmentPins.clear();
  }
 }
}
struct PresentBatch {
 AttachmentOperations attachments;
 std::vector<TextureExecution::Pass> draws;
 std::vector<ms::UiRect> inputRegions;
 std::vector<ms::UiAction> textControls;
 std::optional<TextureExecution::ComputeRestore> compute;
 TintCmd pins;
};
struct PresentAssets {
 const ShaderResourceAssets* resources=nullptr;
 std::function<customShader::ShaderPtr(const std::string&)> shader{};
 std::function<std::optional<unsigned>(const std::string&)> image{};
};
using PresentBufferLookup=std::function<IniGeometryAsset(const migoto::Ref&)>;
struct PresentTextSurface {
 ms::gimiText::Viewport viewport;
 migoto::Ref legacyHelp{},legacyNotification{};
 bool bundledGuide=false;
};
struct PresentText {
 IniGeometryAsset geometry;
 std::vector<ms::UiAction> controls;
};
constexpr std::string_view legacyHelp="resource\\shaderfixes\\help.ini\\help";
constexpr std::string_view legacyNotification="resource\\shaderfixes\\help.ini\\notification";
const char* bundledGuideVariable(const migoto::Ref& ref){
 if(ref.owner)return nullptr;
 if(ref.resource=="resource\\gimiv8\\userguide")return "$show_user_guide";
 if(ref.resource=="resource\\gimiv8\\huntingmodeguide")return "$show_hunting_mode_guide";
 return nullptr;
}
void applyTextAction(TintDevice& dev,migoto::Engine* shared,bool bundledGuide,const ms::UiAction& event){
 const auto found=dev.textPagers.find(event.target);
 if(found==dev.textPagers.end())return;
 auto& pager=found->second;
 switch(static_cast<ms::gimiText::Control>(event.action)){
  case ms::gimiText::Control::Previous:if(pager.page){--pager.page;}break;
  case ms::gimiText::Control::Next:if(pager.page<pager.pages-1){++pager.page;}break;
  case ms::gimiText::Control::Close:
   pager.closed=true;
   if(shared&&bundledGuide){
    if(const auto* name=bundledGuideVariable(pager.text)){
     if(auto* var=shared->privateGlobal(name,"gimiv8")){var->value=0.f;dev.textPagers.erase(found);}
    }
   }
   break;
 }
}
std::optional<PresentText> presentText(TintDevice& dev,const PresentAssets& source,const migoto::IssuedDraw& call,
                                      const PresentBufferLookup& lookup,const PresentTextSurface& surface,std::string& reason){
 const auto resource=[&](const char* slot)->std::string{
  const auto it=call.bindings.find(slot);
  return it!=call.bindings.end()&&it->second.kind==migoto::Ref::Mod?it->second.resource:std::string{};
 };
 const auto textName=resource("gs-t113");
 if(textName.empty())return PresentText{};
 const auto& textRef=call.bindings.at("gs-t113");
 const auto read=[&](const char* slot)->IniGeometryAsset{
  const auto it=call.bindings.find(slot);
  return it==call.bindings.end()?nullptr:lookup(it->second);
 };
 const auto text=read("gs-t113"),params=read("gs-t114");
 const auto fontId=source.image?source.image(resource("ps-t100")):std::nullopt;
 if(!text){reason="GIMIv8 文字 Buffer 不可读取："+textName;return {};}
 if(!params){reason="GIMIv8 TextParams Buffer 不可读取："+resource("gs-t114");return {};}
 if(!fontId||*fontId>=dev.upload.assets.size()){reason="GIMIv8 字体尚未登记";return {};}
 const auto font=dev.upload.assets[*fontId].decodedPublic;
 if(!font){reason="GIMIv8 字体缺少 CPU 度量";return {};}
 using Mode=ms::gimiText::Mode;
 const auto mode=textRef==surface.legacyNotification||(!textRef.owner&&textName=="resource\\gimiv8\\versionnotification")?
  Mode::Notification:textRef==surface.legacyHelp||(surface.bundledGuide&&bundledGuideVariable(textRef))?Mode::Guide:Mode::Automatic;
 const auto activation=textRef==surface.legacyHelp?surface.legacyHelp.bindingVersion:0;
 auto pager=std::find_if(dev.textPagers.begin(),dev.textPagers.end(),[&](const auto& item){
  const auto& page=item.second;
  return page.text==textRef&&page.content==text&&page.params==params&&page.activation==activation;
 });
 if(pager!=dev.textPagers.end()){pager->second.seen=dev.renderFrame;if(pager->second.closed)return PresentText{};}
 const auto page=pager==dev.textPagers.end()?0: pager->second.page;
 auto& cache=dev.textLayouts;
 const TintDevice::TextLayoutKey key{text,params,font,surface.viewport,mode,page};
 const auto found=std::find_if(cache.begin(),cache.end(),[&](const auto& row){return row.key==key;});
 if(found!=cache.end()){
  found->used=dev.renderFrame;
  std::rotate(found,std::next(found),cache.end());
 }
 else{
  ms::gimiText::Page layout;
  if(!ms::gimiText::layout(text->bytes,params->bytes,font->pixels,font->w,font->h,surface.viewport,mode,page,layout)){
   reason="GIMIv8 文字排版参数或字体度量无效";return {};
  }
  if(layout.quads.empty())return PresentText{};
  auto geometry=std::make_shared<IniGeometry>();
  geometry->stride=sizeof(ms::gimiText::Quad);
  geometry->bytes.resize(layout.quads.size()*geometry->stride);
  std::memcpy(geometry->bytes.data(),layout.quads.data(),geometry->bytes.size());
  if(cache.size()>=8){cache.erase(cache.begin());}
  cache.push_back({key,geometry,dev.renderFrame,std::move(layout.buttons),layout.count});
 }
 const auto& entry=cache.back();
 PresentText result{entry.geometry,{}};
 if(!entry.buttons.empty()){
  if(pager==dev.textPagers.end()){
   pager=dev.textPagers.emplace(++dev.nextTextPager,TintDevice::TextPager{textRef,text,params,activation,dev.renderFrame}).first;
  }
  pager->second.pages=entry.pages;
  pager->second.page=std::min(page,entry.pages-1);
  for(const auto& button:entry.buttons){
   const auto& r=button.rect;
   result.controls.push_back({{(r[0]+1)*.5f,(1-r[1])*.5f,(r[2]+1)*.5f,(1-r[3])*.5f},
                              pager->first,unsigned(button.action)});
  }
 }
 return result;
}
std::optional<ms::UiRect> presentUiRect(const migoto::IssuedDraw& call,VkExtent2D extent){
 const auto param=[&](int row,char lane){
  const auto at=call.shaderParams.find({row,lane});
  return at==call.shaderParams.end()?0.f:at->second;
 };
 // NuraThings Public Draw's UIElement uses normalized offset and size in row 87.
 const auto x=param(87,'z'),y=param(87,'w'),w=param(87,'x'),h=param(87,'y');
 if(!std::isfinite(x)||!std::isfinite(y)||!std::isfinite(x+w)||!std::isfinite(y+h))return {};
 ms::UiRect rect{std::max(0.f,std::min(x,x+w)),std::max(0.f,std::min(y,y+h)),
                 std::min(1.f,std::max(x,x+w)),std::min(1.f,std::max(y,y+h))};
 if(param(136,'x')==69.f&&extent.width&&extent.height){
  rect.left=std::max(rect.left,param(88,'x')/float(extent.width));
  rect.top=std::max(rect.top,param(88,'y')/float(extent.height));
  rect.right=std::min(rect.right,param(88,'z')/float(extent.width));
  rect.bottom=std::min(rect.bottom,param(88,'w')/float(extent.height));
 }
 if(rect.left>=rect.right||rect.top>=rect.bottom)return {};
 return rect;
}
std::optional<ms::UiRect> explicitUiRect(const std::array<float,4>& rect){
 const auto [x,y,w,h]=rect;
 ms::UiRect clipped{std::clamp(x,0.f,1.f),std::clamp(y,0.f,1.f),
                    std::clamp(x+w,0.f,1.f),std::clamp(y+h,0.f,1.f)};
 if(clipped.left>=clipped.right||clipped.top>=clipped.bottom)return {};
 return clipped;
}
template<class Image>
bool bindGraphicsResources(VkDevice logical,TintDevice& device,TintCmd& bind,const ShaderResourceAssets& assets,Image image,
                           ShaderPipelines::Cached& pipe,std::map<std::string,migoto::Ref>& remaining,
                           TextureDraw& extra,const migoto::IssuedDraw& draw,std::set<std::string>& injectedDescriptorSlots,
                           std::string& reason,bool preferSnapshot=false);
void recordTexturePasses(VkCommandBuffer command,const std::vector<TextureExecution::Pass>& passes,
                         const std::vector<TimedAttachmentOperation>& operations,
                         const std::optional<TextureExecution::ComputeRestore>& native,bool standalone=false);
std::string planPresentGraphics(VkDevice device,TintDevice& dev,const PresentImage& target,const PresentAssets& assets,
                                const migoto::DrawResult& planned,PresentBatch& batch,const customShader::Shader* uiElement,
                                uint64_t owner,const PresentBufferLookup& lookup,const PresentTextSurface& textSurface){
 if(!gpuCmdDraw.load()||!tintCmdBindPipeline.load()||!assets.shader)return "Present 缺少独立图形绘制接口";
 const auto& state=target.state;
 batch.pins.pool=state.pool;
 batch.pins.isolatedPass=state.isolatedPass;
 batch.pins.targets=state.targets;
 const auto& pass=state.isolatedPass;
 const auto backbuffer=dev.targets.target(state.targets,0);
 if(!backbuffer||!pass->independent)return "Present 交换链附件已失效";
 const migoto::AttachmentRef output{gpuHandle(backbuffer->view),backbuffer->viewGeneration};
 for(const auto& original:planned.draws){
  bool cpuText=false;
  for(auto it=original.shaderStack.rbegin();it!=original.shaderStack.rend();++it){
   const auto shader=assets.shader(*it);
   if(shader&&shader->vertex){cpuText=shader->cpuText;break;}
   if(shader&&(shader->disabledStages&VK_SHADER_STAGE_VERTEX_BIT))break;
  }
  const auto omitText=[&](const std::string& reason={}){
   if(!reason.empty()&&dev.presentWarnings.size()<32&&dev.presentWarnings.insert(reason).second){
    T().noteTextureEvent("vulkan-present-text",reason);
   }
   // Preserve Clear/Copy ordinals in a mixed Present command list.
   batch.draws.emplace_back(TextureExecution::Graphics{});
  };
  std::optional<migoto::IssuedDraw> adjusted;
  std::optional<ShaderResourceAssets> scoped;
  for(const auto& [slot,ref]:original.bindings){
   if(!ref.owner||ref.owner==owner||ref.kind!=migoto::Ref::Mod)continue;
   if(cpuText)continue;
   const auto buffer=lookup(ref);
   if(!adjusted){
    adjusted=original;
    scoped=assets.resources?*assets.resources:ShaderResourceAssets{};
   }
   const auto name="#public:"+std::to_string(ref.owner)+":"+ref.resource;
   if(buffer){scoped->buffers.insert_or_assign(name,buffer);}
   adjusted->bindings.at(slot).resource=name;
  }
  const auto& call=adjusted?*adjusted:original;
  const auto* resources=scoped?&*scoped:assets.resources;
  const auto where=call.where+" "+call.line+"：";
  if(call.kind=="dispatch"){
   if(!resources)return where+"Present 缺少 Compute 资源";
   const auto image=[&](const std::string& name){return assets.image?assets.image(name):std::optional<unsigned>{};};
   std::string reason;
   auto compute=planComputeDispatch(device,dev,batch.pins,*resources,assets.shader,image,call,
                                    batch.attachments,batch.draws.size(),planned.preDraws,batch.compute,reason);
   if(!compute)return where+reason;
   batch.pins.pinPipeline(compute->pipeline);
   batch.draws.emplace_back(std::move(*compute));
   continue;
  }
  auto args=call.explicitArguments();
  const auto indirect=indirectGraphics(dev,call);
  if(!args&&indirect&&call.kind=="drawinstanced"&&hasProceduralVertexStage(call.shaderStack,assets.shader)){
   args=migoto::DrawArguments{false,1};
  }
  if(!args||args->indexed){return where+"Present 需要独立 VS 的非索引绘制及有效参数";}
  const auto color=call.outputs.find(0);
  if(color==call.outputs.end()||color->second.kind!=migoto::Ref::Attachment||!(color->second.attachment==output)||
     std::any_of(call.outputs.begin(),call.outputs.end(),[](const auto& item){return item.first&&item.second.kind!=migoto::Ref::Null;})){
   return where+"Present 只可绘制到当前交换链颜色附件";
  }
  std::vector<customShader::ShaderPtr> stack;
  customShader::StagePtr vertex,fragment;
  bool text=false;
  VkShaderStageFlags disabled=0;
  for(const auto& name:call.shaderStack){
   const auto shader=assets.shader(name);
   if(!shader)return where+"找不到 "+name;
   disabled|=shader->disabledStages;
   if(shader->vertex){disabled&=~VK_SHADER_STAGE_VERTEX_BIT;vertex=shader->vertex;text=shader->cpuText;}
   if(shader->fragment){disabled&=~VK_SHADER_STAGE_FRAGMENT_BIT;fragment=shader->fragment;}
   stack.push_back(shader);
  }
  if(stack.empty()||(disabled&(VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT))){
   return where+"Present 缺少有效的 CustomShader VS 或 PS";
  }
  std::string reason;
  IniGeometryAsset textGeometry;
  std::vector<ms::UiAction> controls;
  ShaderResourceAssets textAssets;
  if(text){
   if(indirect)return where+"公共文字排版需要自己的实例参数";
   auto geometry=presentText(dev,assets,call,lookup,textSurface,reason);
   if(!geometry){omitText(reason);continue;}
   textGeometry=geometry->geometry;
   controls=std::move(geometry->controls);
   if(!textGeometry){omitText();continue;}
   if(!dev.iniBuffers.count(textGeometry)){
    auto& pending=dev.warmIniBuffers;
    if(std::find(pending.begin(),pending.end(),textGeometry)==pending.end()){pending.push_back(textGeometry);}
    omitText();continue;
   }
   args->count=6;args->instances=uint32_t(textGeometry->bytes.size()/textGeometry->stride);args->first=args->firstInstance=0;
   textAssets.buffers.emplace("#glyphs",textGeometry);
   resources=&textAssets;
  }
  ShaderPipelines::Cached* shader=nullptr;
  TextureDraw bindings;
  bindings.pipeline=queueGraphicsPipeline(dev,{},{},std::move(stack),reason,shader,pass->independent);
  if(!bindings.pipeline){if(text){omitText();continue;}return where+reason;}
  if(!shader->variant.extra.empty()){
   if(!resources||!tintCmdBindDescriptorSets.load())return where+"Present 缺少 Shader 资源或绑定接口";
   auto remaining=call.bindings;
   if(textGeometry){remaining["vs-t112"]=migoto::Ref::mod("#glyphs");}
   std::set<std::string> consumed;
   const auto image=[&](const std::string& name){return assets.image?assets.image(name):std::optional<unsigned>{};};
   if(!bindGraphicsResources(device,dev,batch.pins,*resources,image,*shader,remaining,bindings,call,consumed,reason)){
    if(text){omitText();continue;}
    return where+reason;
   }
  }
  batch.pins.pinPipeline(bindings.pipeline);
  if(indirect){batch.pins.pinBuffer(indirect->buffer);}
  std::optional<AttachmentTransferScope> params;
  if(bindings.parameters){params=AttachmentTransferScope{state.targets.framebuffer,state.targets.area,pass};}
  if(uiElement&&vertex&&fragment&&vertex==uiElement->vertex&&fragment==uiElement->fragment&&args->first==0&&args->count==4){
   if(const auto region=presentUiRect(call,state.targets.area.extent)){batch.inputRegions.push_back(*region);}
  }
  batch.textControls.insert(batch.textControls.end(),controls.begin(),controls.end());
  batch.draws.emplace_back(TextureExecution::Graphics{
   {false,args->count,args->instances,args->first,args->firstInstance,0},std::move(bindings),std::move(params),indirect});
 }
 return {};
}
::VkResult submitPresent(VkQueue queue,VkDevice device,const VkPresentInfoKHR& info,PresentImage& target,
                          std::vector<PresentBatch>& batches){
 if(target.pending)return VK_NOT_READY;
 if(const auto status=tintResetCommandPool.load()(device,target.state.pool,0);status!=VK_SUCCESS)return status;
 if(const auto status=upResetFences.load()(device,1,&target.fence);status!=VK_SUCCESS)return status;
 const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,nullptr};
 if(const auto status=upBeginCommandBuffer.load()(target.command,&begin);status!=VK_SUCCESS)return status;
 const auto& recording=target.state.targets;
 const AttachmentTransferScope scope{recording.framebuffer,recording.area,target.state.isolatedPass};
 scope.restore(target.command);
 for(const auto& batch:batches){
  recordTexturePasses(target.command,batch.draws,batch.attachments.before,batch.compute,true);
  size_t after=0;
  recordAttachmentOperations(target.command,batch.attachments.after,after,0);
 }
 gpuCmdEndRenderPass.load()(target.command);
 if(const auto status=upEndCommandBuffer.load()(target.command);status!=VK_SUCCESS)return status;
 const std::vector<VkPipelineStageFlags> waitStages(info.waitSemaphoreCount,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
 // The acquired image's next render orders reuse of its signal after the preceding presentation wait.
 // No game semaphore is re-signalled by GIBox.
 const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO,nullptr,info.waitSemaphoreCount,info.pWaitSemaphores,
                           waitStages.data(),1,&target.command,1,&target.rendered};
 const auto status=upQueueSubmit.load()(queue,1,&submit,target.fence);
 target.pending=status==VK_SUCCESS;
 target.submitted|=target.pending;
 if(target.pending)for(auto& batch:batches){
  batch.attachments.pin(target.state);
  target.state.attachmentPins.merge(batch.pins.attachmentPins);
  target.state.gpuSets.merge(batch.pins.gpuSets);
  target.state.gpuBuffers.merge(batch.pins.gpuBuffers);
  target.state.gpuPipelines.merge(batch.pins.gpuPipelines);
 }
 return status;
}
VkStructureType unsupportedPresentExtension(const void* next){
 for(auto node=static_cast<const VkBaseInStructure*>(next);node;node=node->pNext){
  if(node->sType!=VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE&&node->sType!=VK_STRUCTURE_TYPE_PRESENT_ID_KHR){
   return node->sType;
  }
 }
 return VK_STRUCTURE_TYPE_MAX_ENUM;
}
PresentFrame runPresentPre(VkQueue queue,const VkPresentInfoKHR* info){
 PresentFrame frame;
 const auto pointer=ms::uiInput().position(frame.inputLayout);
 if(!T().routesReady.load(std::memory_order_acquire))return frame;
 std::shared_lock<std::shared_mutex> registry(T().registryMutex);
 tintObserve([&](auto& state){
  const auto found=state.queues.find(queue);if(found==state.queues.end())return;
  const auto device=found->second.first;
  const auto family=found->second.second;
  auto& dev=state.devices.at(device);
  if(!dev.upload.queued||dev.upload.usedFamily!=family||(T().hotReload&&dev.catalogVersion!=T().registryVersion))return;
  retirePresentCommands(device,dev);
  if(!info||info->swapchainCount!=1||!info->pSwapchains||!info->pImageIndices){frame.result=PresentResult::Swapchain;return;}
  frame.rejectedExtension=unsupportedPresentExtension(info->pNext);
  if(frame.rejectedExtension!=VK_STRUCTURE_TYPE_MAX_ENUM||(info->waitSemaphoreCount&&!info->pWaitSemaphores)){
   frame.result=PresentResult::Sync;return;
  }
  frame.waitCount=info->waitSemaphoreCount;
  const auto swap=dev.targets.swapchains.find(info->pSwapchains[0]);
  if(swap==dev.targets.swapchains.end()||info->pImageIndices[0]>=swap->second.images.size()||
     swap->second.mode==VK_PRESENT_MODE_SHARED_DEMAND_REFRESH_KHR||swap->second.mode==VK_PRESENT_MODE_SHARED_CONTINUOUS_REFRESH_KHR){
   frame.result=PresentResult::Swapchain;return;
  }
  frame.device=device;
  frame.version=T().registryVersion;
  frame.seconds=std::chrono::duration<double>(std::chrono::steady_clock::now()-dev.logicEpoch).count();
  const auto render=std::atomic_load(&T().activeRenderMods);
  const auto active=std::atomic_load(&T().activeSkins);
  const auto sharedProgram=presentPublicProgram(*render,*active);
  const auto shared=publicLogic(dev,sharedProgram);
  if(std::exchange(dev.publicTextActive,bool(shared))&&!shared){
   dev.textPagers.clear();
   if(dev.publicIni&&dev.publicIni->bundledGuide){
    for(const auto* name:{"$show_user_guide","$show_hunting_mode_guide"}){
     if(auto* guide=dev.publicLogic->privateGlobal(name,"gimiv8")){guide->value=0.f;}
    }
   }
  }
  if(const auto action=ms::uiInput().takeAction()){
   applyTextAction(dev,shared.get(),sharedProgram&&sharedProgram->bundledGuide,*action);
  }
  for(auto it=dev.textPagers.begin();it!=dev.textPagers.end();){
   if(dev.renderFrame-it->second.seen>1){it=dev.textPagers.erase(it);}
   else{++it;}
  }
  PresentTextSurface textSurface{{swap->second.size.width,swap->second.size.height,
                                  pointer.width,pointer.height,pointer.dpi,pointer.insets}};
  const auto publicText=[&](std::string_view name){
   if(!shared)return migoto::Ref{};
   const auto it=shared->customResources.find(std::string(name));
   return it==shared->customResources.end()?migoto::Ref{}:it->second;
  };
  if(shared){
   if(sharedProgram->bundledGuide&&T().openGimiGuide.exchange(false,std::memory_order_relaxed)){
    if(auto* guide=shared->privateGlobal("$show_user_guide","gimiv8")){guide->value=1.f;}
   }
   textSurface.bundledGuide=sharedProgram->bundledGuide;
  }
  const customShader::Shader* uiElement=nullptr;
  if(sharedProgram){
   const auto found=sharedProgram->modelStates.find("customshader\\nurathings\\public\\draw\\draw");
   if(found!=sharedProgram->modelStates.end()){uiElement=found->second.get();}
  }
  const auto foreignBuffer=[&](const migoto::Ref& ref)->IniGeometryAsset{
   if(!ref.owner||ref.kind!=migoto::Ref::Mod)return {};
   for(auto profile:*active){
    const auto& skin=sharedSkins[profile];
    if(!skin.shaderAssets)continue;
    const auto live=dev.logic.find(skin.logic.get());
    if(live==dev.logic.end()||live->second.driver.core().resourceOwner!=ref.owner)continue;
    const auto data=skin.shaderAssets->buffers.find(ref.resource);
    if(data!=skin.shaderAssets->buffers.end())return data->second;
   }
   for(auto profile:*render){
    const auto& program=texturePrograms[profile];
    if(!program.original)continue;
    const auto live=dev.textureLogic.find({textureKey(profile),true});
    if(live==dev.textureLogic.end()||live->second.engine().resourceOwner!=ref.owner)continue;
    const auto data=program.original->buffers.find(ref.resource);
    if(data!=program.original->buffers.end())return data->second;
   }
   return {};
  };
  const auto warn=[&](std::string why){
   if(dev.presentWarnings.size()<32&&dev.presentWarnings.insert(why).second){
    T().noteTextureEvent("vulkan-present-unsupported",std::move(why));
   }
  };
  PresentImage* target=nullptr;
  bool tried=false;
  const auto surface=[&]()->PresentImage*{
   if(!tried){
    target=presentImage(device,dev,family,*info);tried=true;
    if(target&&(target->pending||target->rejected)){frame.result=PresentResult::Busy;target=nullptr;}
   }
   return target;
  };
  struct PendingPre {
   std::vector<std::unique_ptr<migoto::DrawUndo>> undos;
   std::vector<PresentBatch> batches;
   bool publicPointer=false;
   ~PendingPre(){while(!undos.empty()){undos.pop_back();}}
  } pending;
  const auto plan=[&](migoto::Engine& engine,const PresentAssets& assets={}){
   if(frame.ran(engine))return;
   engine.setFrameTime(frame.seconds);
   pointer.apply(engine,swap->second.size.width,swap->second.size.height);
   frame.handled.push_back(&engine);
   if(!engine.hasPresentPre())return;
   const PresentBufferLookup lookup=[&](const migoto::Ref& ref)->IniGeometryAsset{
    if(ref.kind!=migoto::Ref::Mod)return {};
    if(ref.owner&&ref.owner!=engine.resourceOwner)return foreignBuffer(ref);
    if(assets.resources){
     const auto it=assets.resources->buffers.find(ref.resource);
     if(it!=assets.resources->buffers.end())return it->second;
    }
    if(!ref.owner&&sharedProgram&&shared&&
       &engine.resourceBindings(ref.resource)==&shared->customResources){
     const auto it=sharedProgram->graphicsAssets.buffers.find(ref.resource);
     if(it!=sharedProgram->graphicsAssets.buffers.end())return it->second;
    }
    return {};
   };
   migoto::DrawInfo input;
   input.live=true;input.presentGraphics=true;input.shaderParams=true;
   input.validAttachment=[&dev](const migoto::Ref& r){return managedAttachment(dev,r);};
   input.foreignBuffer=[&](const auto& ref){return bool(foreignBuffer(ref));};
   if(assets.resources&&assets.image){
    input.hasModAsset=[&](const auto& ref){
     return bool(lookup(ref))||((!ref.owner||ref.owner==engine.resourceOwner)&&assets.image(ref.resource).has_value());
    };
   }
   input.attachmentClears=true;
   input.attachmentAt=[](const std::string&){return migoto::Ref{migoto::Ref::Null,0,{}};};
   input.backBufferAt=[&]{
    const auto* image=surface();
    const auto view=image?dev.targets.target(image->state.targets,0):std::nullopt;
    return view?migoto::Ref::attached({gpuHandle(view->view),view->viewGeneration}):migoto::Ref{};
   };
   input.renderTargetSize=[extent=swap->second.size]()->std::optional<std::array<uint32_t,2>>{
    return std::array<uint32_t,2>{extent.width,extent.height};
   };
   input.describeAttachment=[&](migoto::AttachmentRef ref)->std::optional<migoto::ImageDimensions>{
    if(const auto* image=dev.targets.describe(attachmentView(ref),ref.generation)){
     return migoto::ImageDimensions{image->size.width,image->size.height,image->layers,image->mips};
    }
    return {};
   };
   input.allocateAttachment=[&](uint64_t scope,const std::string& name,migoto::AttachmentRef ref,std::string_view format,bool resolve){
    if(const auto* image=surface())return requestTemporaryImage(dev,image->state,scope,name,ref,format,false,resolve);
    return migoto::AttachmentAllocation{{},"交换链渲染资源尚未就绪"};
   };
   input.checkAttachmentCopy=[&](const migoto::Ref& ref){
    if(const auto* image=surface())return checkAttachmentCopy(dev,image->state,ref);
    return "交换链渲染资源尚未就绪";
   };
   const TintCmd outsidePass;
   describeDrawBuffers(input,dev,outsidePass,{},engine,assets.resources?&assets.resources->buffers:nullptr);
   const auto readLocal=input.readCpuBuffer;
   input.readCpuBuffer=[&,readLocal](const migoto::Ref& ref,uint64_t offset)->std::optional<float>{
    if(ref.owner&&ref.owner!=engine.resourceOwner){
     const auto buffer=foreignBuffer(ref);
     return buffer?std::optional<float>(migoto::storedFloat(buffer->bytes,offset)):std::nullopt;
    }
    return readLocal?readLocal(ref,offset):std::nullopt;
   };
   if(input.allocateBuffer){input.allocateBuffer=[&](uint64_t scope,const std::string& name,const migoto::Ref& ref){
    if(const auto* image=surface())return requestTemporaryBuffer(dev,image->state,scope,name,ref);
    return migoto::ResourceAllocation{{},"交换链渲染资源尚未就绪"};
   };}
   if(input.declaredBuffer){input.declaredBuffer=[&](uint64_t scope,const std::string& name,const migoto::BufferDeclaration& spec){
    if(const auto* image=surface())return requestDeclaredBuffer(dev,image->state,scope,name,spec);
    return migoto::ResourceAllocation{{},"交换链渲染资源尚未就绪"};
   };}
   auto undo=std::make_unique<migoto::DrawUndo>();
   const auto planned=engine.planPresentPre(input,*undo);
   const auto reject=[&](std::string reason){
    frame.planRejected=true;
    if(frame.result==PresentResult::Empty){frame.result=PresentResult::Plan;}
    warn(std::move(reason));
    if(shared.get()!=&engine||engine.publicCpuPresent.empty())return;
    undo.reset();
    undo=std::make_unique<migoto::DrawUndo>();
    const auto recovered=engine.planPublicCpuPresent(input,*undo);
    if(recovered.unsupported)return;
    pending.publicPointer=recovered.pointerRead;
    pending.undos.push_back(std::move(undo));
   };
   if(planned.unsupported){reject(planned.unsupportedCommands.empty()?"[Present] 命令缺少 Vulkan 资源":planned.unsupportedCommands.front());return;}
   if(planned.skip||!planned.customShaders.empty()){reject("[Present] 没有调用方绘制或可用的 CustomShader 管线");return;}
   std::array<bool,9> activeOutputs{};
   for(const auto& op:planned.outputs){activeOutputs.at(op.slot)=op.source.kind!=migoto::Ref::Null;}
   if(planned.draws.empty()&&std::any_of(activeOutputs.begin(),activeOutputs.end(),[](bool bound){return bound;})){
    reject("[Present] 必须恢复临时改绑的输出槽位");return;
   }
   // The virtual output bindings are already resolved in clear/copy and each draw.
   // All graphics here use the owned swapchain pass.
   if(!planned.clears.empty()||!planned.copies.empty()||!planned.draws.empty()){
    const auto* image=surface();
    if(!image){reject("[Present] 无法准备交换链颜色附件");return;}
    PresentBatch batch;
    if(auto error=prepareAttachmentOperations(dev,image->state,planned.clears,planned.copies,planned.preDraws,
                                              planned.draws.size(),batch.attachments,{},false);!error.empty()){
     reject(std::move(error));return;
    }
    if(!planned.draws.empty()){
     textSurface.legacyHelp=publicText(legacyHelp);
     textSurface.legacyNotification=publicText(legacyNotification);
     const bool usesPublicPointer=engine.publicScope&&pending.publicPointer;
     const bool pointerMenu=uiElement&&(planned.pointerRead||usesPublicPointer)&&engine.usesPointerButtons();
     if(auto error=planPresentGraphics(device,dev,*image,assets,planned,batch,pointerMenu?uiElement:nullptr,
                                       engine.resourceOwner,lookup,textSurface);!error.empty()){
      reject(std::move(error));return;
     }
     if(engine.usesPointerButtons()&&std::any_of(batch.draws.begin(),batch.draws.end(),[](const auto& pass){
      const auto* graphics=std::get_if<TextureExecution::Graphics>(&pass);
      return graphics&&(graphics->draw.hasWork()||graphics->indirect);
     }))for(const auto& declared:planned.pointerRegions){
      if(const auto area=explicitUiRect(declared)){batch.inputRegions.push_back(*area);}
     }
    }
    const bool work=std::any_of(batch.draws.begin(),batch.draws.end(),[](const auto& pass){
     const auto* graphics=std::get_if<TextureExecution::Graphics>(&pass);
     return !graphics||graphics->draw.hasWork()||graphics->indirect;
    });
    if(work||!batch.attachments.empty())pending.batches.push_back(std::move(batch));
   }
   if(shared.get()==&engine){pending.publicPointer=planned.pointerRead;}
   pending.undos.push_back(std::move(undo));
  };
  const auto renderImage=[](const TextureProgram& program,const std::string& name)->std::optional<unsigned>{
   if(!program.original)return {};
   const auto at=program.original->images.find(name);
   if(at==program.original->images.end())return {};
   const auto entry=program.images.find(at->second);
   return entry==program.images.end()||entry->second.empty()?std::nullopt:std::optional<unsigned>(entry->second.front()[0]);
  };
  if(shared){
   plan(*shared,{&sharedProgram->graphicsAssets,[&](const auto& name){
    const auto at=sharedProgram->modelStates.find(name);
    return at==sharedProgram->modelStates.end()?nullptr:at->second;
   },[&](const auto& name)->std::optional<unsigned>{
    const auto source=sharedProgram->images.find(name);
    if(source==sharedProgram->images.end())return {};
    const auto key=imageKey(source->second.asset);
    const auto valid=[&](unsigned id){return id<sharedImages.size()&&imageKey(sharedImages[id])==key;};
    for(const auto profile:*render){
     if(const auto id=renderImage(texturePrograms[profile],name);id&&valid(*id))return id;
    }
    for(const auto profile:*active){
     const auto& images=sharedSkins[profile].shaderImages;
     if(const auto it=images.find(name);it!=images.end()&&valid(it->second))return it->second;
    }
    return {};
   }});
  }
  for(const auto profile:*render){
   const auto& program=texturePrograms[profile];
   const auto key=textureKey(profile);
   if(program.original&&program.original->presentPre){dev.textureLogic.try_emplace({key,true});}
   for(bool original:{true,false}){
    const auto running=dev.textureLogic.find({key,original});
    if(running==dev.textureLogic.end())continue;
    if(original&&program.original){syncTextureLogic(dev,running->second,program,profile,true);}
    if(original&&program.original){
     plan(running->second.engine(),{&*program.original,[&](const auto& name){
      const auto at=program.original->customShaders.find(name);
      return at==program.original->customShaders.end()?nullptr:at->second;
     },[&](const auto& name){return renderImage(program,name);}});
    }else{plan(running->second.engine());}
   }
  }
  for(const auto profile:*active){
   const auto& skin=sharedSkins[profile];
   const auto running=dev.logic.find(skin.logic.get());
   if(running!=dev.logic.end()){
    syncSkinLogic(running->second,skin,profile);
    plan(running->second.driver.core(),{skin.shaderAssets.get(),[&](const auto& name){return skin.modelShader(name);},
     [&](const auto& name)->std::optional<unsigned>{
      const auto it=skin.shaderImages.find(name);
      return it==skin.shaderImages.end()?std::nullopt:std::optional<unsigned>(it->second);
     }});
   }
  }
  if(!pending.batches.empty()){
   const auto status=submitPresent(queue,device,*info,*target,pending.batches);
   if(status!=VK_SUCCESS){
    frame.result=PresentResult::Submit;
    if(status==VK_ERROR_DEVICE_LOST){frame.error=status;}
    else if(status!=VK_NOT_READY){warn("[Present] Vulkan 提交失败 "+std::to_string(status));}
    return;
   }
   frame.submitted=target->fence;
   frame.signal=target->rendered;
   frame.result=PresentResult::Drawn;
   for(const auto& batch:pending.batches){
    frame.inputRegions.insert(frame.inputRegions.end(),batch.inputRegions.begin(),batch.inputRegions.end());
    frame.textControls.insert(frame.textControls.end(),batch.textControls.begin(),batch.textControls.end());
   }
  }
  for(auto& undo:pending.undos){undo->commit();}
 });
 return frame;
}
std::optional<migoto::DrawResult> runOriginalTextureIni(VkCommandBuffer command,const ms::vkcap::RenderDraw& draw,
        TintDevice& device,const TintCmd& bind,unsigned profile,const std::array<TintSet*,8>& sets,TextureTargets& targets,
        DescriptorSources& sources,VertexSources& vertices,migoto::DrawUndo& undo,
        const std::vector<ms::vkcap::ResourceMatch>& resources,const ms::vkcap::MaterialTextureSlots* material){
 const auto& program=texturePrograms[profile];
 const auto& original=*program.original;
 migoto::DrawInfo observed;observed.live=true;
 const auto imageCandidate=[&](const auto& shape){
  return original.sampledWidths.count(shape.width)||original.sampledHeights.count(shape.height)||original.sampledFormats.count(dxgiImageFormat(VkFormat(shape.format)));
 };
 const auto bufferCandidate=[&](const auto& shape){return shape.bytes<=UINT32_MAX&&
  (original.bufferSizes.count(uint32_t(shape.bytes))||(shape.knownBindFlags==0x8f&&original.bufferBindings.count(shape.bindFlags)));};
 const bool sampleShapes=(!original.sampledWidths.empty()||!original.sampledHeights.empty()||!original.sampledFormats.empty())&&
  std::any_of(device.drawShapes.begin(),device.drawShapes.end(),[&](const auto& row){return imageCandidate(row.second);});
 const bool bufferShapes=(!original.bufferSizes.empty()||!original.bufferBindings.empty())&&
  std::any_of(device.drawBufferShapes.begin(),device.drawBufferShapes.end(),[&](const auto& row){return bufferCandidate(row.second);});
 const auto describeBuffer=[&](const std::string& key,const ms::vkcap::ResourceSlot& slot,bool check=true){
  if(!bufferShapes)return;
  const auto shape=std::find_if(device.drawBufferShapes.begin(),device.drawBufferShapes.end(),[&](const auto& row){
   return row.first==slot&&bufferCandidate(row.second);
  });
  if(shape==device.drawBufferShapes.end())return;
  if(!observed.bindings.count(key)){
   auto ref=migoto::Ref::game(0);ref.hashKnown=false;observed.bindings.emplace(key,std::move(ref));
  }
  observed.bufferShapes.emplace(key,shape->second);
  if(check&&std::find(observed.checks.begin(),observed.checks.end(),key)==observed.checks.end()){observed.checks.push_back(key);}
 };
 observed.shaderParams=!original.parameterBuffers.empty()||original.iniParamTexture;
 observed.shaderRegex=original.shaderRegex;
 std::map<std::string,std::optional<float>> shaderFilters;
 for(const auto& shader:original.shaders){
  if(!textureRouteStart(command,draw,shader.second))continue;
  if(!original.filterOnlyShaders.count(shader.first)){observed.shaderLists.push_back(shader.first);}
  const auto filter=original.shaderFilters.find(shader.first);
  if(filter==original.shaderFilters.end())continue;
  for(const auto& term:shader.second.terms){
   if(term.slot.kind!=ResourceKind::Shader)continue;
   const auto [at,inserted]=shaderFilters.try_emplace(ms::vkcap::resourceSlotName(term.slot),filter->second);
   if(!inserted&&at->second!=filter->second){at->second.reset();}
  }
 }
 const auto textureHashBound=[&](uint32_t hash){
  return std::any_of(resources.begin(),resources.end(),[&](const auto& resource){
   return resource.slot.kind==ResourceKind::Texture&&resource.hash==hash;
  });
 };
 std::vector<const TextureProgram::Original::Override*> explicitMatches;
 for(const auto& rule:original.overrides){
  if(rule.textureHash&&!textureHashBound(rule.hash)&&!textureHashBound(*rule.textureHash))continue;
  if(textureRouteStart(command,draw,rule.route)){explicitMatches.push_back(&rule);}
 }
 const auto nativeIndex=draw.opaque()&&draw.indexed?T().boundResource(gpuHandle(command),{ResourceKind::Index},false):std::nullopt;
 if(!sampleShapes&&!bufferShapes&&observed.shaderLists.empty()&&explicitMatches.empty()&&(!nativeIndex||!original.hashes.count(*nativeIndex))&&
    std::none_of(draw.indices.begin(),draw.indices.end(),[&](const auto& index){return original.hashes.count(index.hash)!=0;})&&
    std::none_of(resources.begin(),resources.end(),[&](const auto& resource){return original.hashes.count(resource.hash)!=0;}))return {};
 auto add=[&](const std::string& key,std::optional<uint32_t> hash,std::string identity={},bool check=true){
  auto ref=migoto::Ref::game(hash.value_or(0));ref.hashKnown=bool(hash);ref.resource=std::move(identity);
  observed.bindings.emplace(key,std::move(ref));
  if(check&&hash&&original.hashes.count(*hash)){observed.checks.push_back(key);}
 };
 uint32_t first=draw.first;
 for(const auto& index:draw.indices){
  if(original.hashes.count(index.hash)){first=index.first;add("ib",index.hash);break;}
 }
 if(!observed.bindings.count("ib")&&draw.indexed){
  if(const auto hash=T().boundResource(gpuHandle(command),{ResourceKind::Index},!draw.opaque())){add("ib",*hash);}
 }
 if(!original.buffers.empty()&&bind.index&&!observed.bindings.count("ib")){add("ib",std::nullopt);}
 if(draw.indexed){describeBuffer("ib",{ResourceKind::Index});}
 auto descriptorSlots=[&](unsigned set,unsigned binding,ResourceKind kind,auto emit){
  const auto stages=descriptorStages(*sets[set],binding);
  const auto slot=(kind==ResourceKind::Texture?std::string("-t"):std::string("-cb"))+
                  std::to_string(set?32+set*tintBindings+binding:binding);
  if(stages&VK_SHADER_STAGE_FRAGMENT_BIT){emit("ps"+slot,true);}
  if(stages&VK_SHADER_STAGE_VERTEX_BIT){emit("vs"+slot,!(stages&VK_SHADER_STAGE_FRAGMENT_BIT));}
 };
 for(unsigned set=0;set<sets.size();set++){
  if(!sets[set])continue;
  for(unsigned binding=0;binding<tintSlotCount(sets[set]->shape);binding++){
   if(!(writtenMask(*sets[set])&(1u<<binding)))continue;
   const bool sampled=imageMask(*sets[set])&(1u<<binding);
   if(!sampled&&sets[set]->mixed->bindings[binding].first!=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)continue;
   const auto kind=sampled?ResourceKind::Texture:ResourceKind::Constant;
   const ms::vkcap::ResourceSlot slot{kind,set,binding};
   const auto captured=T().boundDrawDescriptor(gpuHandle(command),slot);
   std::string identity;
   if(captured){
    const auto& ref=*captured;
    identity=std::to_string(set)+"."+std::to_string(binding)+"/"+std::to_string(ref.generation)+"/"+
             std::to_string(ref.offset)+"/"+std::to_string(ref.size);
    sources.emplace(identity,DescriptorSource{set,binding,ref.size});
   }
   const auto found=std::find_if(resources.begin(),resources.end(),[&](const auto& resource){return resource.slot==slot;});
   const auto shape=sampled&&sampleShapes?std::find_if(device.drawShapes.begin(),device.drawShapes.end(),[&](const auto& row){
    return row.first==slot&&imageCandidate(row.second)&&captured&&captured->generation==row.second.generation;
   }):device.drawShapes.end();
   descriptorSlots(set,binding,kind,[&](const auto& key,bool check){
    targets.emplace(key,std::make_pair(set,binding));
    if(captured||found!=resources.end()){
     add(key,found==resources.end()?std::nullopt:std::optional<uint32_t>(found->hash),identity,check);
     if(!sampled&&captured){observed.bindings.at(key).buffer=storeBufferRef(*captured);}
     if(shape!=device.drawShapes.end()){
      if(const auto live=T().sampledShape(captured->handle);live&&live->generation==shape->second.generation){
       observed.sampledShapes.emplace(key,imageDescription(*live));
       if(check&&(found==resources.end()||!original.hashes.count(found->hash))){observed.checks.push_back(key);}
      }
     }
    }
    if(!sampled&&captured){describeBuffer(key,slot,check);}
   });
  }
 }
 if(material)for(size_t role=0;role<gimiTextures.size();role++){
  const auto& slot=(*material)[role];
  if(slot&&slot->set<sets.size()&&sets[slot->set]&&slot->binding<tintBindings&&
     (imageMask(*sets[slot->set])&(1u<<slot->binding))){
   targets.emplace(gimiTextureSlot(role),std::make_pair(slot->set,slot->binding));
  }
 }
 vertices=vertexSources(command,device,bind);
 for(const auto& [key,source]:vertices){
  const auto hash=std::find_if(resources.begin(),resources.end(),[binding=source.slot](const auto& resource){
   return resource.slot.kind==ResourceKind::Vertex&&resource.slot.binding==binding;
  });
  add(key,hash==resources.end()?std::nullopt:std::optional<uint32_t>(hash->hash),source.identity);
  observed.bindings.at(key).buffer=storeBufferRef(source.buffer);
 }
 for(const auto& resource:resources){
  const auto& slot=resource.slot;
  if(slot.kind!=ResourceKind::Vertex)continue;
  const auto key="vb"+std::to_string(slot.binding);
  if(!observed.bindings.count(key)){add(key,resource.hash);}
 }
 if(bufferShapes){
  for(const auto& [slot,desc]:device.drawBufferShapes){
   if(slot.kind==ResourceKind::Vertex&&bufferCandidate(desc)){
    describeBuffer("vb"+std::to_string(slot.binding),slot);
   }
  }
 }
 for(const auto* matched:explicitMatches){
  const auto& rule=*matched;
  auto track=[&](const std::string& slot,bool check){
   if(!observed.bindings.count(slot))return;
   auto& matches=observed.vulkanSlotMatches[slot];
   if(check&&matches.empty()&&std::find(observed.checks.begin(),observed.checks.end(),slot)==observed.checks.end()){
    observed.checks.push_back(slot);
   }
   matches.emplace_back(rule.hash,rule.name);
  };
  if(rule.primary.kind==ResourceKind::Constant){
   const auto [kind,set,binding,element]=rule.primary;
   if(set<sets.size()&&sets[set]&&sets[set]->buffers.count(binding)){descriptorSlots(set,binding,kind,track);}
   continue;
  }
  if(rule.primary.kind!=ResourceKind::Texture){track(ms::vkcap::resourceSlotName(rule.primary),true);continue;}
  for(const auto& resource:resources){
   const auto& slot=resource.slot;
   if(slot.kind!=ResourceKind::Texture||slot.set>=sets.size()||slot.binding>=tintBindings||!sets[slot.set]||
      !(imageMask(*sets[slot.set])&(1u<<slot.binding)))continue;
   if(rule.textureHash?(resource.hash!=rule.hash&&resource.hash!=*rule.textureHash):!(slot==rule.primary))continue;
   descriptorSlots(slot.set,slot.binding,ResourceKind::Texture,track);
  }
 }
 if(observed.checks.empty()&&observed.shaderLists.empty())return {};
 // A matching ShaderOverride controls its own checktextureoverride order.
 if(!observed.shaderLists.empty()){observed.checks.clear();}
 if(draw.indirectCall()){
  observed.call={{"draw_type",draw.indexed?6.f:5.f},{"indirect_offset",float(draw.indirect.offset)}};
 }else if(draw.multi.active){
  observed.call={{"instance_count",float(draw.instances)},{"first_instance",float(draw.firstInstance)}};
 }else{
  observed.call={{draw.indexed?"index_count":"vertex_count",float(draw.count)},
                 {draw.indexed?"first_index":"first_vertex",float(first)},
                 {"instance_count",float(draw.instances)},{"first_instance",float(draw.firstInstance)}};
  observed.callerGeometry=migoto::DrawArguments{draw.indexed,draw.count,draw.instances,draw.first,draw.firstInstance,draw.baseVertex};
 }
 for(const auto& [stage,filter]:shaderFilters){if(filter){observed.call.emplace(stage,*filter);}}
 auto& logic=device.textureLogic[{textureKey(profile),true}];
 syncTextureLogic(device,logic,program,profile,true);
 describeRenderTarget(observed,device,bind,original.computeImages);
 if(observed.shaderRegex){observed.shaderRegexOutline=texFxOutline(device,bind.pipeline);}
 describeDrawBuffers(observed,device,bind,command,logic.engine(),&original.buffers);
 observed.hasModAsset=[&original](const auto& ref){
  return original.buffers.count(ref.resource)||original.images.count(ref.resource);
 };
 observed.describeSampled=[&](const auto& ref)->std::optional<migoto::ImageDimensions>{
  const auto from=sources.find(ref.resource);
  if(from==sources.end())return {};
  const auto [set,binding,range]=from->second;
  if(!sets[set]||!(imageMask(*sets[set])&(1u<<binding)))return {};
  if(const auto shape=T().sampledShape(gpuHandle(sets[set]->images[binding].imageView))){return imageDescription(*shape);}
  return {};
 };
 RenderPerf::Scope timing(T().perf,RenderPerf::Ini);
 auto selected=logic.engine().draw(observed,&undo);
 if(selected.unsupported){
  for(const auto& reason:selected.unsupportedCommands){noteUnsupportedIni(logic,profile,reason);}
  return selected;
 }
 if(observed.shaderLists.empty()&&selected.matched.empty())return {};
 auto changed=[&](auto& bindings){
  for(auto it=bindings.begin();it!=bindings.end();){
   const auto prior=observed.bindings.find(it->first);
   if(prior!=observed.bindings.end()&&prior->second==it->second){it=bindings.erase(it);}else{++it;}
  }
 };
 changed(selected.bindings);
 for(auto& replay:selected.draws){changed(replay.bindings);}
 for(auto& request:selected.texFxRequests){changed(request.draw.bindings);}
 return selected;
}
template<class Image>
bool bindGraphicsResources(VkDevice logical,TintDevice& device,TintCmd& bind,const ShaderResourceAssets& assets,Image image,
                           ShaderPipelines::Cached& pipe,std::map<std::string,migoto::Ref>& remaining,
                           TextureDraw& extra,const migoto::IssuedDraw& draw,std::set<std::string>& injectedDescriptorSlots,
                           std::string& reason,bool preferSnapshot){
 const auto& variant=pipe.variant;
 if(bind.graphicsSetsUsed>variant.set){
  reason="新增描述符槽已被原版命令使用";return false;
 }
 ShaderPipelines::Cached::Values values{};
 for(unsigned i=0;i<variant.extra.size();i++){
  const auto& row=variant.extra[i];
  const auto type=row.resource.type;
  const auto number=std::to_string(row.binding%256+row.element);
  bool conflict=false;
  auto resource=[&](const char* suffix){
   migoto::Ref selected;
   for(const auto& [stage,prefix]:std::array<std::pair<VkShaderStageFlagBits,const char*>,2>{{
        {VK_SHADER_STAGE_VERTEX_BIT,"vs-"},{VK_SHADER_STAGE_FRAGMENT_BIT,"ps-"}}}){
    if(!(row.stages&stage))continue;
    const auto slot=std::string(prefix)+suffix+number;
    const auto at=remaining.find(slot);
    if(at==remaining.end())continue;
    if(at->second.kind==migoto::Ref::None||(selected.kind!=migoto::Ref::None&&selected!=at->second)){
     conflict=true;reason="CustomShader 不同阶段的 "+slot+" 绑定无法共用描述符";return migoto::Ref{};
    }
    selected=at->second;remaining.erase(at);
    injectedDescriptorSlots.insert(slot);
   }
   return selected;
  };
  auto& [view,sampler,buffer,range,layout,texels]=values[i];
  reason="CustomShader set="+std::to_string(variant.set)+" binding="+number+" 未找到兼容的 INI 资源";
  const bool writable=type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE||(type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER&&!row.resource.readOnly);
  if(writable){
   if(!bind.targets.pass||!graphicsRecordingQueue(device,bind)||!upCmdPipelineBarrier.load()){
    reason="图形 UAV 需要可中断和恢复的已跟踪通道";return false;
   }
   extra.writesStorage=true;
  }
  if(type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE){
   const auto ref=resource("u");
   if(conflict||!managedAttachment(device,ref))return false;
   view=attachmentView(ref.attachment);
   const auto& captured=device.targets.views.at(view);
   const auto& image=device.targets.images.at(captured.image);
   if(!(image.usage&VK_IMAGE_USAGE_STORAGE_BIT)||image.samples!=VK_SAMPLE_COUNT_1_BIT||
      image.format!=computeImageFormat(row.resource.format)||captured.range.levelCount!=1||
      captured.range.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT||row.resource.dimension!=SpvDim2D||row.resource.multisampled||
      captured.type!=(row.resource.arrayed?VK_IMAGE_VIEW_TYPE_2D_ARRAY:VK_IMAGE_VIEW_TYPE_2D))return false;
   for(const auto& entry:draw.outputs){
    const auto& output=entry.second;
    if(output.kind!=migoto::Ref::Attachment)continue;
    const auto active=device.targets.views.find(attachmentView(output.attachment));
    if(active==device.targets.views.end()||active->second.image==captured.image){
     reason="图形 UAV 与活动附件重叠或引用过期";return false;
    }
   }
   bind.attachmentPins.insert(ref.attachmentLease);
   layout=VK_IMAGE_LAYOUT_GENERAL;continue;
  }
  if(type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER){
   const auto ref=resource("t");
   if(conflict)return false;
   if(!bindTexelBuffer(device,bind,assets,ref,row.resource,buffer,texels,reason))return false;
   continue;
  }
  if(type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER||type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE){
   const auto ref=resource("t");
   if(conflict)return false;
   if(customShader::iniParamsBinding(row.binding,row.resource)&&
      (ref.kind==migoto::Ref::None||(ref.kind==migoto::Ref::Mod&&assets.parameterBuffers.count(ref.resource)))){
    if(preferSnapshot&&bindIniParams(device,bind,draw,view,extra.parameters,reason,true))continue;
    if(!bindIniParams(device,bind,draw,view,extra.parameters,reason))return false;
    continue;
   }
   if(ref.kind==migoto::Ref::Attachment){
    if(const auto* failure=sampleTemporaryAttachment(device,bind,draw,ref,row.resource,view)){reason=failure;return false;}
    layout=VK_IMAGE_LAYOUT_GENERAL;
   }else{
    if(ref.kind!=migoto::Ref::Mod||row.resource.arrayed||row.resource.dimension!=SpvDim2D)return false;
    const auto id=image(ref.resource);
    if(!id)return false;
    observeTextureMatch(device.upload,*id,variant.set,row.binding,extra.firstImages);
    view=skinImage(device.upload,*id);
    if(!view){reason="CustomShader 贴图尚未就绪";return false;}
   }
  }
  if(type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER||type==VK_DESCRIPTOR_TYPE_SAMPLER){
   const auto ref=resource("s");
   if(conflict)return false;
   const auto imported=assets.shaderSamplers.find(ref.resource);
   if(ref.kind!=migoto::Ref::Mod||imported==assets.shaderSamplers.end())return false;
   sampler=iniSampler(logical,device.shaders,imported->second);
   if(!sampler)return false;
  }
  if(type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER||type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER){
   auto ref=resource(type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER?"cb":writable?"u":"t");
   if(writable&&ref.kind!=migoto::Ref::Buffer)return false;
   if(ref.kind==migoto::Ref::None&&type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER){ref=resource("u");}
   if(conflict)return false;
   if(ref.kind==migoto::Ref::Buffer){
    const auto usage=iniBufferView(device,ref);
    const auto needed=type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER?VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT:VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    if(!usage||!(*usage&needed)||ref.buffer.offset||ref.buffer.size<std::max(4u,row.resource.bytes)||
       ref.buffer.size>(type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER?16384u:device.shaders.storageLimit))return false;
    if(ref.buffer.stride&&row.resource.structureStride&&ref.buffer.stride!=row.resource.structureStride){
     reason="CustomShader StructuredBuffer 的 stride 与 SPIR-V ArrayStride 不符";return false;
    }
    buffer=bufferHandle(ref.buffer);range=ref.buffer.size;bind.pinBuffer(buffer);
    continue;
   }
   const auto& name=ref.resource;
   if(ref.kind!=migoto::Ref::Mod)return false;
   IniGeometryAsset asset;
   if(type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER&&assets.parameterBuffers.count(name)){
    const auto size=row.resource.bytes;
    if(!size||size%16||size>8192){reason="IniParams 需要已知大小的 float4 数组";return false;}
    ms::Bytes data(size);
    const std::string_view components="xyzw";
    for(const auto& [param,value]:draw.shaderParams){
     const auto [index,component]=param;
     const auto lane=components.find(component);
     if(index<0||unsigned(index)>=size/16||lane>=4)continue;
     std::memcpy(data.data()+index*16+lane*4,&value,sizeof value);
    }
    asset=shaderParameters(device,std::move(data));
    if(!asset){reason="IniParams 快照缓存暂满";return false;}
   }else{
    const auto imported=assets.buffers.find(name);
    if(imported==assets.buffers.end())return false;
    asset=imported->second;
   }
   const auto gpu=device.iniBuffers.find(asset);
   if(gpu==device.iniBuffers.end()||!gpu->second.buffer){reason="CustomShader Buffer 尚未就绪";return false;}
   // Vulkan's minimum required ranges. Larger blocks can stay on the inherited descriptor route.
   if(gpu->second.size<row.resource.bytes||gpu->second.size>(type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER?16384u:1u<<27))return false;
   buffer=gpu->second.buffer;range=gpu->second.size;bind.pinBuffer(buffer);
  }
 }
 const auto set=extraShaderSet(logical,device,pipe,values,bind);
 if(!set){reason="CustomShader 描述符池暂满";return false;}
 extra.bindings.push_back({variant.set,{},set,{},{},{},variant.layout});
 return true;
}
std::optional<TextureExecution> planTextureDraw(VkCommandBuffer command,const ms::vkcap::RenderDraw& draw){
 RenderPerf::Scope timing(T().perf,RenderPerf::Plan);
 if(!draw.hasWork()||!T().routesReady.load(std::memory_order_acquire))return {};
 const auto enabled=std::atomic_load(&T().activeRenderMods);
 const bool descriptors=!textureWidthPrograms.empty()||!textureHeightPrograms.empty()||!textureFormatPrograms.empty()||!textureBufferPrograms.empty()||!textureBufferBindPrograms.empty();
 if(enabled->empty()||(draw.indices.empty()&&(!draw.opaque()||!draw.indexed||textureIBPrograms.empty())&&
                       explicitTexturePrograms.empty()&&textureHashPrograms.empty()&&!descriptors))return {};
 std::optional<TextureExecution> planned;
 tintObserve([&](auto& state){
  auto cmd=state.commands.find(command);if(cmd==state.commands.end())return;
  auto& bind=cmd->second.second;auto& device=state.devices.at(cmd->second.first);
  if(T().hotReload&&device.upload.queued){synchronizeCatalog(device);}
  const auto family=device.families.find(bind.pool);
  if(!device.upload.queued||family==device.families.end()||family->second!=device.upload.usedFamily)return;
  auto pipeline=device.pipelines.find(bind.pipeline);if(pipeline==device.pipelines.end())return;
  auto& candidates=device.textureCandidates;candidates.clear();
  auto add=[&](const Profiles& profiles){
   for(auto profile:profiles){
    if(enabled->count(profile)&&!device.oversizedTextures.count(profile)){candidates.push_back(profile);}
   }
  };
  add(explicitTexturePrograms);
  for(const auto& index:draw.indices){
   if(auto it=textureIBPrograms.find(index.hash);it!=textureIBPrograms.end()){add(it->second);}
  }
  if(draw.opaque()&&draw.indexed&&!textureIBPrograms.empty()){
   if(const auto hash=T().boundResource(gpuHandle(command),{ResourceKind::Index},false)){
    if(auto it=textureIBPrograms.find(*hash);it!=textureIBPrograms.end()){add(it->second);}
   }
  }
  bool observedResources=!textureHashPrograms.empty();
  if(observedResources){
   T().boundDrawResources(gpuHandle(command),device.drawResources);
   for(const auto& bound:device.drawResources){
    if(auto it=textureHashPrograms.find(bound.hash);it!=textureHashPrograms.end()){add(it->second);}
   }
  }
  if(descriptors&&device.shapeSelection!=enabled){
   device.shapeSelection=enabled;
   device.shapeMatchingActive=std::any_of(enabled->begin(),enabled->end(),[](unsigned id){
    return id<texturePrograms.size()&&texturePrograms[id].original&&
     (!texturePrograms[id].original->sampledWidths.empty()||!texturePrograms[id].original->sampledHeights.empty()||!texturePrograms[id].original->sampledFormats.empty());
   });
   device.bufferMatchingActive=std::any_of(enabled->begin(),enabled->end(),[](unsigned id){
    return id<texturePrograms.size()&&texturePrograms[id].original&&
     (!texturePrograms[id].original->bufferSizes.empty()||!texturePrograms[id].original->bufferBindings.empty());
   });
  }
  const bool sampleShapes=descriptors&&device.shapeMatchingActive,bufferShapes=descriptors&&device.bufferMatchingActive;
  if(candidates.empty()&&!sampleShapes&&!bufferShapes)return;
  const auto layout=pipeline->second;
  const auto known=device.pipelineLayouts.find(layout);
  auto available=bind.sampledLayout==layout?bind.sampledSets:decltype(bind.sampledSets){};
  if(!available[0]&&bind.layout==layout){available[0]=bind.set;}
  std::array<TintSet*,8> sets{};
  for(unsigned i=0;known!=device.pipelineLayouts.end()&&i<sets.size();i++){
   auto set=device.sets.find(available[i]);
   const auto shape=i?known->second.sets[i]:known->second.shape;
   if(shape&&set!=device.sets.end()&&set->second.shape==shape&&set->second.written==writtenMask(set->second)){
    sets[i]=&set->second;
   }
  }
  device.drawShapes.clear();
  if(sampleShapes)for(unsigned set=0;set<sets.size();++set){
   if(!sets[set])continue;
   auto sampled=imageMask(*sets[set])&writtenMask(*sets[set]);
   while(sampled){
    const auto binding=unsigned(__builtin_ctz(sampled));sampled&=sampled-1;
    const auto shape=device.sampledShapes.find(sets[set]->images[binding].imageView);
    if(shape==device.sampledShapes.end())continue;
    const auto widths=textureWidthPrograms.find(shape->second.width);
    const auto formats=textureFormatPrograms.find(dxgiImageFormat(VkFormat(shape->second.format)));
    const auto heights=textureHeightPrograms.find(shape->second.height);
    if(widths==textureWidthPrograms.end()&&formats==textureFormatPrograms.end()&&heights==textureHeightPrograms.end())continue;
    if(heights!=textureHeightPrograms.end()){add(heights->second);}
    if(widths!=textureWidthPrograms.end()){add(widths->second);}
    if(formats!=textureFormatPrograms.end()){add(formats->second);}
    device.drawShapes.push_back({{ResourceKind::Texture,set,binding},shape->second});
   }
  }
  device.drawBufferShapes.clear();
  if(bufferShapes){
   const auto id=gpuHandle(command);
   const auto collect=[&](ms::vkcap::ResourceSlot slot,const std::optional<ResourceBinding>& bound){
    if(!bound)return;
    const auto shape=T().bufferShape(*bound);
    if(!shape||shape->bytes>UINT32_MAX)return;
    const auto desc=bufferDescription(*shape);
    const auto at=textureBufferPrograms.find(uint32_t(shape->bytes));
    const auto flags=desc.knownBindFlags==0x8f?textureBufferBindPrograms.find(desc.bindFlags):textureBufferBindPrograms.end();
    if(at==textureBufferPrograms.end()&&flags==textureBufferBindPrograms.end())return;
    if(at!=textureBufferPrograms.end())add(at->second);
    if(flags!=textureBufferBindPrograms.end())add(flags->second);
    device.drawBufferShapes.emplace_back(slot,desc);
   };
   if(draw.indexed&&bind.index){collect({ResourceKind::Index},T().boundDrawIndex(id));}
   for(unsigned i=0;i<bind.vertex.size();++i){
    if(bind.vertex[i]){collect({ResourceKind::Vertex,0,i},T().boundDrawVertex(id,i));}
   }
   for(unsigned set=0;set<sets.size();++set)if(sets[set])for(const auto& [binding,buffer]:sets[set]->buffers){
    if(!buffer.buffer||!sets[set]->mixed||sets[set]->mixed->bindings[binding].first!=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)continue;
    const ms::vkcap::ResourceSlot slot{ResourceKind::Constant,set,binding};
    collect(slot,T().boundDrawDescriptor(id,slot));
   }
  }
  if(candidates.empty())return;
  auto& result=planned.emplace();
  std::sort(candidates.begin(),candidates.end());
  candidates.erase(std::unique(candidates.begin(),candidates.end()),candidates.end());
  const auto roles=device.textureSlots.find(bind.pipeline);
  for(unsigned profile:candidates){
   const auto& program=texturePrograms[profile];
   if(program.original&&!program.original->shaderRegex&&!program.original->descriptorMatches()&&!program.original->staticTextures.empty()&&!program.loading&&program.linearAlternative.empty()&&observedResources){
    const auto& rules=program.original->staticTextures;
    const bool general=std::any_of(draw.indices.begin(),draw.indices.end(),[&](const auto& index){return rules.count(index.hash);})||
     std::any_of(device.drawResources.begin(),device.drawResources.end(),[&](const auto& resource){
      return (resource.slot.kind==ResourceKind::Vertex||resource.slot.kind==ResourceKind::Constant)&&rules.count(resource.hash);
     })||(draw.indexed&&[&]{
      const auto hash=T().boundResource(gpuHandle(command),{ResourceKind::Index},!draw.opaque());
      return hash&&rules.count(*hash);
     }());
    if(!general){
     TextureExecution plan;plan.layout=layout;plan.profile=profile;plan.originalIni=true;
     std::array<TintViews,8> views{};
     unsigned changedSets=0;bool matched=false;
     for(const auto& observed:device.drawResources){
      const auto& slot=observed.slot;
      if(slot.kind!=ResourceKind::Texture||slot.set>=sets.size()||slot.binding>=tintBindings||
         !sets[slot.set]||!(imageMask(*sets[slot.set])&(1u<<slot.binding))||
         !(descriptorStages(*sets[slot.set],slot.binding)&(VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT)))continue;
      const auto rule=rules.find(observed.hash);if(rule==rules.end())continue;
      matched=true;
      observeTextureMatch(device.upload,rule->second,slot.set,slot.binding,plan.firstImages);
      if(auto view=skinImage(device.upload,rule->second)){
       views[slot.set][slot.binding]=view;changedSets|=1u<<slot.set;
      }
     }
     if(matched){
      for(unsigned set=0;set<sets.size();set++)if(changedSets&(1u<<set)){
       const auto clone=tintClone(cmd->second.first,device,*sets[set],nullptr,0,views[set],{},&bind);
       if(!clone)return;
       plan.bindings.push_back({set,available[set],clone,views[set],{},{}});
      }
      if(changedSets){result=std::move(plan);return;}
     }
     if(matched)continue;
    }
   }
   TextureTargets targets;
   DescriptorSources sources;
   VertexSources vertices;
   migoto::DrawUndo undo;
   std::optional<migoto::DrawResult> resultFromIni;
   if(program.original){
    if(!observedResources){
     T().boundDrawResources(gpuHandle(command),device.drawResources);observedResources=true;
    }
    resultFromIni=runOriginalTextureIni(command,draw,device,bind,profile,sets,targets,sources,vertices,undo,device.drawResources,
                                      roles==device.textureSlots.end()?nullptr:&roles->second);
   }
   const bool original=bool(resultFromIni);
   migoto::DrawInfo observed;observed.live=true;
   std::map<std::string,unsigned> uiTargets;
   uint32_t first=draw.first;
   if(!original)targets.clear();
   if(draw.opaque()&&!original)continue;
   if(!original)for(const auto& route:program.rules){
    const auto start=textureRouteStart(command,draw,route);
    if(!start)continue;
    first=*start;
    const auto key=textureCheck(route.check);
    observed.checks.push_back(key);observed.bindings[key]=migoto::Ref::game(route.check);
    if(route.thisBinding!=~0u){targets[key]={route.thisSet,route.thisBinding};}
    if(route.ui){uiTargets.emplace(key,route.ui);}
   }
   if(!original&&observed.checks.empty())continue;
   if(!original&&sets[0]){
    for(unsigned b=0;b<tintSlotCount(sets[0]->shape);b++){
     if(imageMask(*sets[0])&(1u<<b)){targets["ps-t"+std::to_string(b)]={0,b};}
    }
   }
   if(!original&&roles!=device.textureSlots.end()){
    for(size_t role=0;role<roles->second.size();role++){
     const auto& slot=roles->second[role];
     if(slot&&slot->set<sets.size()&&sets[slot->set]&&slot->binding<tintBindings&&
        (imageMask(*sets[slot->set])&(1u<<slot->binding))){
      targets["ps-t"+std::to_string(20+role)]={slot->set,slot->binding};
     }
    }
   }
   auto& logic=device.textureLogic[{textureKey(profile),original}];
   if(!original){
    observed.call={{draw.indexed?"index_count":"vertex_count",float(draw.count)},
                   {draw.indexed?"first_index":"first_vertex",float(first)},
                   {"instance_count",float(draw.instances)},{"first_instance",float(draw.firstInstance)}};
    observed.callerGeometry=migoto::DrawArguments{draw.indexed,draw.count,draw.instances,draw.first,draw.firstInstance,draw.baseVertex};
    syncTextureLogic(device,logic,program,profile,false);
    if(program.loading&&logic.lastSeen+1<device.renderFrame){++logic.slide;}
    logic.lastSeen=device.renderFrame;
    RenderPerf::Scope timing(T().perf,RenderPerf::Ini);
    resultFromIni=logic.engine().draw(observed,&undo);
   }
   const auto& selected=*resultFromIni;
   if(selected.unsupported||!selected.customShaders.empty()){
    if(!original)for(const auto& reason:selected.unsupportedCommands){noteUnsupportedIni(logic,profile,reason);}
    for(const auto& shader:selected.customShaders){noteUnsupportedIni(logic,profile,"run = "+shader+"：找不到 CustomShader 段");}
    result.passthrough=original;return;
   }
   if(original)for(const auto& name:selected.shaderCalls){
    const auto at=program.original->customShaders.find(name);
    if(at==program.original->customShaders.end()||!at->second->reason.empty()){
     const auto reason=at==program.original->customShaders.end()?"缺少着色器定义":at->second->reason;
     noteUnsupportedIni(logic,profile,name+"："+reason);result.passthrough=true;return;
    }
   }
   const bool strict=selected.skip||!selected.draws.empty()||!selected.clears.empty()||!selected.copies.empty()||!selected.outputs.empty()||
                     std::any_of(selected.bindings.begin(),selected.bindings.end(),[](const auto& binding){
                      return binding.second.kind==migoto::Ref::Attachment;
                     });
   auto independent=[&](const auto& bindings){
    return original&&!program.original->buffers.empty()&&std::any_of(bindings.begin(),bindings.end(),[&](const auto& entry){
     return (entry.first=="ib"||migoto::startsWith(entry.first,"vb"))&&entry.second.kind==migoto::Ref::Mod&&
            program.original->buffers.count(entry.second.resource);
    });
   };
   std::set<std::string> injectedDescriptorSlots;
   TextureExecution execution;
   auto resolveBindings=[&](const std::map<std::string,migoto::Ref>& bindings,const ms::vkcap::RenderDraw& pass,
                            bool ownGeometry,std::string& reason,size_t drawIndex,bool caller=false,
                            bool autoGeometry=false,bool layerOnly=false)->std::optional<TextureDraw>{
    const bool completeBindings=strict||layerOnly;
    std::array<TintViews,8> replacements{};
    std::array<TintSamplers,8> samplers{};
    std::array<TintBuffers,8> buffers{};
    std::array<uint32_t,8> temporaryViews{};
    std::vector<TextureDraw::VertexBinding> vertexBindings;
    std::vector<TextureDraw::FirstImage> firstImages;
    std::optional<TextureDraw::IndexBinding> indexBinding;
    const IniGeometry* indexAsset=nullptr;
    std::array<uint64_t,maxSkinVertexBindings> lengths{};
    if(pass.opaque()&&std::any_of(bindings.begin(),bindings.end(),[](const auto& entry){
     return entry.first=="ib"||(migoto::startsWith(entry.first,"vb")&&migoto::slotName(entry.first));
    })){
     reason="当前批量绘制缺少逐项几何范围，无法验证几何换绑";return {};
    }
    if(ownGeometry)for(const auto& entry:vertices){lengths.at(entry.second.slot)=entry.second.buffer.size;}
    bool waiting=false;
    unsigned ui=0;
    for(const auto& [slot,ref]:bindings){
     if(!original&&ref.kind!=migoto::Ref::Mod)continue;
     if(original&&migoto::startsWith(slot,"cs-"))continue;
     if(autoGeometry&&(slot=="ib"||(migoto::startsWith(slot,"vb")&&migoto::slotName(slot))))continue;
     if(original&&program.original->shaderRegex&&(slot=="ps-t69"||slot=="ps-t70"))continue;
     const auto target=targets.find(slot);
     if(target==targets.end()&&ref.kind==migoto::Ref::Null&&injectedDescriptorSlots.count(slot))continue;
     if(original&&gimiTextureSlot(slot)){
      if(!completeBindings&&target==targets.end())continue;
      if(target!=targets.end()&&std::any_of(bindings.begin(),bindings.end(),[&](const auto& entry){
       if(gimiTextureSlot(entry.first))return false;
       const auto other=targets.find(entry.first);
       return other!=targets.end()&&other->second==target->second;
      }))continue;
     }
     if(!completeBindings&&original&&target==targets.end()&&(slot.rfind("ps-t",0)==0||slot.rfind("vs-t",0)==0))continue;
     if(!original&&target==targets.end()&&(slot=="ps-t20"||slot=="ps-t21"||slot=="ps-t22"||slot=="ps-t23"))continue;
     reason=slot+"：没有可换绑的 Vulkan 槽位或资源";
     if(ownGeometry&&ref.kind==migoto::Ref::Mod){
      const auto asset=program.original->buffers.find(ref.resource);
      if(asset!=program.original->buffers.end()){
       const auto gpu=device.iniBuffers.find(asset->second);
       if(gpu==device.iniBuffers.end()||!gpu->second.buffer){
        reason=slot+"：独立缓冲区尚未就绪";return {};
       }
       const auto& geometry=*asset->second;
       if(slot=="ib"){
        if(!geometry.indexWidth||!bind.index||bind.indexType==VK_INDEX_TYPE_MAX_ENUM){
         reason=slot+"：索引格式或原始绑定无法验证";return {};
        }
        indexBinding=TextureDraw::IndexBinding{bind.index,gpu->second.buffer,bind.indexOffset,bind.indexType,
         geometry.indexWidth==2?VK_INDEX_TYPE_UINT16:VK_INDEX_TYPE_UINT32,bind.indexSize,bind.indexRange};
        indexAsset=&geometry;
       }else{
        const auto dst=vertices.find(slot);
        if(dst==vertices.end())return {};
        const auto& old=dst->second;
        if(!restorableVertex(bind,old))return {};
        const auto& format=device.vertexFormats.at(bind.pipeline).at(old.slot);
        if(format.stride!=geometry.stride||(geometry.typedFormat!=VK_FORMAT_UNDEFINED&&
           (format.attributes.size()!=1||format.attributes.front()!=std::make_pair(0u,geometry.typedFormat)))){
         reason=slot+"：独立顶点缓冲区与当前管线的 stride 或属性格式不符";return {};
        }
        lengths.at(old.slot)=geometry.bytes.size();
        vertexBindings.push_back({old.slot,bind.vertex[old.slot],gpu->second.buffer,old.buffer.offset,0});
       }
       continue;
      }
     }
     if(const auto dst=vertices.find(slot);dst!=vertices.end()&&ref.kind==migoto::Ref::Game){
      const auto src=std::find_if(vertices.begin(),vertices.end(),[&identity=ref.resource](const auto& entry){return entry.second.identity==identity;});
      const auto& old=dst->second;
      const auto& formats=device.vertexFormats.at(bind.pipeline);
      if(src==vertices.end()||!restorableVertex(bind,old)||!restorableVertex(bind,src->second))return {};
      if(src->second.buffer.size<old.buffer.size||!(formats.at(src->second.slot)==formats.at(old.slot))){
       reason=slot+"：源顶点缓冲区的格式或容量不兼容";return {};
      }
      const auto& replacement=src->second.buffer;
      vertexBindings.push_back({old.slot,bind.vertex[old.slot],bind.vertex[src->second.slot],old.buffer.offset,replacement.offset});
      if(ownGeometry){lengths.at(old.slot)=replacement.size;}
      continue;
     }
     if(target==targets.end())return {};
     const auto [set,binding]=target->second;
     if(!sets[set])return {};
     const bool sampled=imageMask(*sets[set])&(1u<<binding);
     if(ref.kind==migoto::Ref::Attachment){
      const auto* output=execution.attachments.outputAtDraw(drawIndex,selected.preDraws,caller);
      const auto active=output?output->framebuffer:bind.targets.framebuffer;
      const auto view=sampled?nativeTemporaryView(device,bind,ref,sets[set]->images[binding],active):std::nullopt;
      auto& out=replacements[set][binding];
      if(!view||(out&&out!=*view)){
       reason=slot+"：临时附件与原始采样视图、采样器或当前 framebuffer 不兼容";return {};
      }
      out=*view;temporaryViews[set]|=1u<<binding;
      continue;
     }
     if(original&&ref.kind==migoto::Ref::Buffer){
      const auto usage=iniBufferView(device,ref);
      const auto destination=T().boundDrawDescriptor(gpuHandle(command),{ResourceKind::Constant,set,binding});
      if(sampled||!usage||!(*usage&VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)||!destination||destination->size>ref.buffer.size){
       reason=slot+"：临时 Buffer 与目标常量槽不兼容";return {};
      }
      const auto replacement=std::make_tuple(bufferHandle(ref.buffer),ref.buffer.offset,destination->size);
      auto& out=buffers[set][binding];
      if(std::get<0>(out)&&out!=replacement)return {};
      out=replacement;
      bind.pinBuffer(bufferHandle(ref.buffer));
      continue;
     }
     if(original&&ref.kind==migoto::Ref::Game){
      const auto from=sources.find(ref.resource);if(from==sources.end())return {};
      const auto [sourceSet,sourceBinding,range]=from->second;
      const auto& source=*sets[sourceSet];
      if(sampled!=bool(imageMask(source)&(1u<<sourceBinding)))return {};
      if(descriptorStages(*sets[set],binding)&~descriptorStages(source,sourceBinding)){
       reason=slot+"：源描述符与目标使用的着色器阶段不兼容";return {};
      }
      if(sampled){
       const auto& image=source.images[sourceBinding];
       auto& out=replacements[set][binding];
       if(!image.imageView||image.imageLayout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL||(out&&out!=image.imageView))return {};
       out=image.imageView;
      }else{
       const auto destination=T().boundDrawDescriptor(gpuHandle(command),{ResourceKind::Constant,set,binding});
       const auto& buffer=source.buffers.at(sourceBinding);
       if(!destination||destination->size>range){
        reason=slot+"：源常量缓冲区的容量不足或目标已失效";return {};
       }
       const auto replacement=std::make_tuple(buffer.buffer,buffer.offset,range);
       auto& out=buffers[set][binding];
       if(std::get<0>(out)&&out!=replacement)return {};
       out=replacement;
      }
      continue;
     }
     if(!sampled||ref.kind!=migoto::Ref::Mod)return {};
     if(const auto shape=device.sampledShapes.find(sets[set]->images[binding].imageView);shape!=device.sampledShapes.end()&&
        (!shape->second.texture2DView||shape->second.samples>1)){
      reason=slot+"：当前转换资源是单采样 Texture2D，原版视图类型或采样数不同";return {};
     }
     auto resource=ref.resource;
     if(original){
      const auto at=program.original->images.find(resource);
      if(at==program.original->images.end())return {};
      resource=at->second;
     }
     auto image=program.images.find(resource);
     if(image==program.images.end())return {};
     if(const auto alternative=program.linearAlternative.find(ref.resource);alternative!=program.linearAlternative.end()){
      const auto format=device.sampledFormats.find(sets[set]->images[binding].imageView);
      if(format==device.sampledFormats.end()){
       if(completeBindings)return {};
       continue;
      }
      if(!srgbSampled(format->second)){
       image=program.images.find(alternative->second);
       if(image==program.images.end())return {};
      }
     }
     const auto& slides=image->second;
     const auto mode=program.loading?unsigned(T().renderLoadingFit.load(std::memory_order_relaxed)):0u;
     const auto id=slides[logic.slide%slides.size()][mode];
     observeTextureMatch(device.upload,id,set,binding,firstImages);
     auto view=skinImage(device.upload,id);
     if(!view){
      reason=slot+"：GPU 资源尚未就绪";
      if(completeBindings)return {};
      waiting=true;continue;
     }
     auto& out=replacements[set][binding];
     if(out&&out!=view)return {};
     out=view;
     if(auto element=uiTargets.find(slot);element!=uiTargets.end()){ui|=element->second;}
     if(program.loading){
      samplers[set][binding]=clampSampler(cmd->second.first,device,sets[set]->images[binding].sampler);
      if(!samplers[set][binding])return {};
     }
    }
    if(waiting&&!original)return {};
    if(ownGeometry){
     const auto formats=device.vertexFormats.find(bind.pipeline);
     const bool valid=formats!=device.vertexFormats.end()&&(pass.indexed&&!indexAsset?
      withinCallerGeometry(pass,draw)&&std::all_of(vertices.begin(),vertices.end(),[&](const auto& vertex){
       return lengths.at(vertex.second.slot)>=vertex.second.buffer.size;
      }):validateIniGeometry(pass,indexAsset,formats->second,lengths));
     if(!valid){
      reason="独立几何的顶点、索引或实例范围无法验证";return {};
     }
    }
    TextureDraw plan;plan.layout=layout;plan.profile=profile;plan.ui=ui;plan.originalIni=original;plan.firstImages=std::move(firstImages);
    plan.vertices=std::move(vertexBindings);
    plan.index=indexBinding;
    for(unsigned i=0;i<sets.size();i++){
     if(std::none_of(replacements[i].begin(),replacements[i].end(),[](auto view){return bool(view);})&&
        std::none_of(buffers[i].begin(),buffers[i].end(),[](const auto& buffer){return bool(std::get<0>(buffer));}))continue;
     const auto set=tintClone(cmd->second.first,device,*sets[i],nullptr,0,replacements[i],samplers[i],&bind,buffers[i],temporaryViews[i]);
     if(!set){reason="DescriptorSet "+std::to_string(i)+" 无法安全换绑";return {};}
     plan.bindings.push_back({i,available[i],set,replacements[i],samplers[i],buffers[i],{},temporaryViews[i]});
    }
    return plan;
   };
   execution.profile=profile;execution.originalIni=original;execution.skip=selected.skip;
   std::string reason;
   auto reject=[&](const std::string& where){
    noteUnsupportedIni(logic,profile,where+"："+reason);
    result.passthrough=true;
   };
   if(draw.opaque()&&(wantsTexFxLayers(selected.shaderRegex)||!selected.texFxRequests.empty()||
      std::any_of(selected.draws.begin(),selected.draws.end(),[](const auto& pass){return wantsTexFxLayers(pass.shaderRegex);}))){
    reason="TexFx 透明层需要可验证的原生几何范围";reject("原生批量或间接绘制");return;
   }
   if(auto failure=prepareAttachmentOperations(device,bind,selected.clears,selected.copies,selected.preDraws,selected.draws.size(),execution.attachments,selected.outputs,!selected.skip,original);
      !failure.empty()){
    noteUnsupportedIni(logic,profile,failure);
    result.passthrough=true;return;
   }
   const auto image=[&](const std::string& name)->std::optional<unsigned>{
    const auto asset=program.original->images.find(name);
    if(asset==program.original->images.end())return {};
    const auto uploaded=program.images.find(asset->second);
    return uploaded==program.images.end()||uploaded->second.empty()?std::nullopt:
           std::optional<unsigned>(uploaded->second.front()[0]);
   };
   const auto effectImage=[&](unsigned,const std::string& ref){return image(ref);};
   std::vector<std::shared_ptr<const TransparencyDraw>> texFxPlans(selected.texFxRequests.size());
   std::vector<size_t> texFxPairedDraws(selected.texFxRequests.size());
   std::array<TextureLayerPasses,2> texFxLayers;
   CompositionToken fallbackGate;
   const size_t standaloneLayers=execution.skip&&selected.draws.empty()?
    std::count_if(selected.texFxRequests.begin(),selected.texFxRequests.end(),
                  [](const auto& request){return wantsTexFxLayers(request.draw.shaderRegex);}):0;
   const bool canScheduleTexFx=original&&!selected.texFxRequests.empty()&&execution.attachments.empty()&&
    std::none_of(selected.draws.begin(),selected.draws.end(),[](const auto& draw){return draw.kind=="dispatch";});
   if(canScheduleTexFx){
    for(size_t i=0;i<selected.texFxRequests.size();++i){
     const auto& request=selected.texFxRequests[i];
     const auto& issued=request.draw;
     if(!wantsTexFxLayers(issued.shaderRegex))continue;
     if(!issued.shaderStack.empty()){
      if(!request.pairedDraws){noteUnsupportedIni(logic,profile,issued.where+"：独立 TexFx 透明绘制无法替换当前 CustomShader 的图形阶段");}
      continue;
     }
     const bool custom=independent(issued.bindings);
     const auto replay=replayTexFxLayer(issued,draw,*program.original,command,bind,custom);
     if(!replay||!replay->indexed||!replay->count||!replay->instances){
      if(!request.pairedDraws){noteUnsupportedIni(logic,profile,issued.where+"：独立 TexFx 透明绘制的索引或实例范围无法确认");}
      continue;
     }
     std::string warning;
     auto bindings=resolveBindings(issued.bindings,*replay,custom,warning,request.beforeDraw,false,false,true);
     if(!bindings){
      if(!request.pairedDraws){noteUnsupportedIni(logic,profile,issued.where+"：独立 TexFx 透明绘制无法恢复资源绑定。"+warning);}
      continue;
     }
     auto layer=planTexFxLayers(cmd->second.first,device,bind,issued.shaderRegex,T().renderMods.at(profile),effectImage,false,
                                standaloneLayers?&fallbackGate:nullptr);
     if(!layer)continue;
     layer->requestRecorded=std::make_shared<bool>(false);
     bindings->transparency=layer;bindings->transparencyOnly=true;bindings->originalPipeline=bind.pipeline;
     texFxPlans[i]=std::move(layer);
     const size_t index=request.beforeDraw-(request.afterCaller?selected.preDraws:0);
     texFxLayers[request.afterCaller].push_back({index,i,{*replay,std::move(*bindings),{}}});
    }
   }else if(original){
    for(const auto& message:selected.texFxNotes){noteUnsupportedIni(logic,profile,message);}
   }
   auto applyRegex=[&](TextureDraw& plan,const migoto::ShaderRegexInputs& input,uint32_t drawCount,
                       const std::vector<customShader::ShaderPtr>& states=std::vector<customShader::ShaderPtr>{},
                       const std::shared_ptr<const customShader::RenderTarget>& target={}){
    if(!input||plan.pipeline)return true;
    const auto resolve=[&](const auto& match){
     const auto& layer=texFxPlans.at(match.request);
     return TexFxLayerMatch{layer,layer?&texFxPairedDraws.at(match.request):nullptr};
    };
    const auto result=planTexFxDraw(cmd->second.first,device,bind,input,T().renderMods.at(profile),effectImage,
                                  false,states,target,execution.attachments.empty(),drawCount,resolve);
    if(result.pipeline){
     plan.pipeline=result.pipeline;plan.originalPipeline=bind.pipeline;
     plan.transparency=result.transparency;
     if(result.descriptor.replacement){plan.bindings.push_back(result.descriptor);}
    }
    return bool(result.pipeline);
   };
   for(size_t i=0;i<selected.draws.size();i++){
    const auto& issued=selected.draws[i];
    auto& passes=i<selected.preDraws?execution.before:execution.after;
    if(issued.kind=="dispatch"){
     if(!original){reason="dispatch 需要原始 INI CustomShader";reject(issued.where);return;}
     auto dispatch=planComputeDispatch(cmd->second.first,device,bind,*program.original,
      [&](const auto& name){return program.original->customShaders.at(name);},image,issued,execution.attachments,
      i,selected.preDraws,execution.restoreCompute,reason);
     if(!dispatch){reject(issued.where);return;}
     passes.emplace_back(std::move(*dispatch));
     continue;
    }
    if(issued.kind=="drawauto"){
     reason="Vulkan 未跟踪 drawauto 所需的流输出计数";reject(issued.where);return;
    }
    const auto target=execution.attachments.independentDraws.empty()?nullptr:execution.attachments.independentDraws.at(i);
    const bool custom=independent(issued.bindings);
    const bool automaticVertices=original&&issued.autoVertices();
    const bool procedural=original&&(automaticVertices||(!custom&&issued.scopedNonIndexed()))&&hasProceduralVertexStage(issued.shaderStack,[&](const auto& name){
     return program.original->customShaders.at(name);
    });
    std::vector<TextureDraw::VertexBinding> autoBindings;
    auto replay=automaticVertices?planAutomaticVertices(issued.bindings,vertices,&*program.original,procedural,device,bind,autoBindings,reason):
     issued.automatic&&custom?replayAutomaticIndices(issued,draw,*program.original):replayDraw(issued,draw,custom||procedural);
    const auto indirect=indirectGraphics(device,issued);
    if(!replay&&indirect&&procedural&&!issued.shaderRegex&&!issued.indirect->words){
     replay=ms::vkcap::RenderDraw{false,1,1,0,0,0};
    }
    if(!replay){
     if(!automaticVertices){reason="绘制参数或几何范围未通过校验";}
     reject(issued.where);return;
    }
    if(automaticVertices&&!replay->count){passes.emplace_back(TextureExecution::Graphics{*replay,{},{}});continue;}
    VkPipeline variant{};
    ShaderPipelines::Cached* shader=nullptr;
    std::vector<customShader::ShaderPtr> regexStates;
    if(issued.shaderRegex){
     for(const auto& section:issued.shaderStack){
      const auto& entry=program.original->customShaders.at(section);
      if(!customShader::regexStageCandidate(*entry))break;
      regexStates.push_back(entry);
     }
    }
    const bool independentRegex=target&&issued.shaderRegex;
    if(independentRegex&&regexStates.size()!=issued.shaderStack.size()){
     reason="离屏 CustomShader 已替换图形阶段，无法复用原版 ShaderRegex";
     reject(issued.where+" "+issued.line);return;
    }
    if(!independentRegex&&(target||!issued.shaderStack.empty())){
     variant=customPipeline(device,bind.pipeline,*program.original,issued.shaderStack,reason,shader,target);
     if(!variant){reject(issued.where+" "+issued.line);return;}
    }
    std::optional<TextureDraw> bindings;
    if(shader&&!shader->variant.extra.empty()&&issued.shaderRegex)regexStates.clear();
    if(shader&&shader->variant.layout){
     auto remaining=issued.bindings;
     TextureDraw extra;
     if(!bindGraphicsResources(cmd->second.first,device,bind,*program.original,image,*shader,remaining,extra,issued,injectedDescriptorSlots,reason)){
      reject(issued.where+" "+issued.line);return;
     }
     bindings=resolveBindings(remaining,*replay,custom&&!automaticVertices,reason,i,false,automaticVertices);
     if(bindings){
      bindings->bindings.push_back(extra.bindings.front());
      bindings->firstImages.insert(bindings->firstImages.end(),extra.firstImages.begin(),extra.firstImages.end());
      bindings->parameters=std::move(extra.parameters);bindings->writesStorage=extra.writesStorage;
     }
    }else{bindings=resolveBindings(issued.bindings,*replay,custom&&!automaticVertices,reason,i,false,automaticVertices);}
    if(!bindings){reject(issued.where+" "+issued.line);return;}
    if(automaticVertices){bindings->vertices=std::move(autoBindings);}
    if(issued.shaderRegex){
     if(regexStates.size()==issued.shaderStack.size()){
      if(!applyRegex(*bindings,issued.shaderRegex,replay->count,regexStates,target)&&(!execution.attachments.empty()||independentRegex)){
       reason="着色器效果尚未就绪";reject(issued.where+" "+issued.line);return;
      }
     }else{
      noteUnsupportedIni(logic,profile,issued.where+"：当前 CustomShader 的图形阶段与原版 ShaderRegex 尚未验证兼容");
     }
    }
    if(!bindings->pipeline&&variant&&variant!=bind.pipeline){bindings->pipeline=variant;bindings->originalPipeline=bind.pipeline;}
    if(issued.viewport&&!shader){reason="set_viewport 未确认动态图形管线";reject(issued.where);return;}
    if(shader){
     if(const auto* error=bindings->viewports.prepare(shader->variant,bind.recordedViewports,issued.viewport)){
      reason=error;reject(issued.where+" "+issued.line);return;
     }
    }
    TextureExecution::Graphics graphics{*replay,std::move(*bindings),{},issued.shaderRegex?std::nullopt:indirect};
    if(graphics.indirect){bind.pinBuffer(graphics.indirect->buffer);}
    if(graphics.bindings.parameters||graphics.bindings.writesStorage){
     auto& scope=graphics.parameterScope.emplace();
     if(const auto* failure=transferScopeAtDraw(device,bind,execution.attachments,i,selected.preDraws,scope)){
      reason=failure;reject(issued.where+" "+issued.line);return;
     }
    }
    passes.emplace_back(std::move(graphics));
   }
   if(!selected.skip){
    const bool custom=independent(selected.bindings);
    auto caller=resolveBindings(selected.bindings,draw,custom,reason,selected.preDraws,true);
    if(!caller){if(strict||custom){reject("原版绘制");}return;}
    if(!applyRegex(*caller,selected.shaderRegex,draw.count)&&!execution.attachments.empty()){
     reason="着色器效果尚未就绪";reject("原版绘制");return;
    }
    static_cast<TextureDraw&>(execution)=std::move(*caller);
   }else if(!original&&!program.loading){return;}
   for(auto& phase:texFxLayers){
    phase.erase(std::remove_if(phase.begin(),phase.end(),[&](const auto& layer){
     return selected.texFxRequests[layer.request].pairedDraws!=texFxPairedDraws[layer.request];
    }),phase.end());
   }
   if(standaloneLayers){
    std::vector<const TransparencyDraw*> layers;
    for(const auto& phase:texFxLayers)for(const auto& layer:phase){layers.push_back(layer.pass.bindings.transparency.get());}
    const auto fallback=planTexFxCallerFallback(cmd->second.first,device,bind,layers,standaloneLayers,fallbackGate);
    if(!fallback.pipeline){
     reason="独立 TexFx 层或原绘制保护尚未就绪";reject(selected.texFxRequests.front().draw.where);return;
    }
    execution.callerFallback=true;
    execution.pipeline=fallback.pipeline;execution.originalPipeline=bind.pipeline;
    execution.bindings.push_back(fallback.descriptor);
   }
   insertTextureLayers(execution.before,texFxLayers[0]);
   insertTextureLayers(execution.after,texFxLayers[1]);
   execution.attachments.pin(bind);
   if(logic.engine().persistDirty){
    auto values=logic.engine().persistent();
    if(!values.empty()){T().rememberLogic(program.persistFile,{"",std::move(values)},true);}
    logic.engine().persistDirty=false;
   }
   undo.commit();
   auto pinGeometry=[&](const TextureDraw& pass){
    for(const auto& vertex:pass.vertices){bind.pinBuffer(vertex.replacement);}
    if(pass.index){bind.pinBuffer(pass.index->replacement);}
   };
   if(original&&!program.original->buffers.empty()){
    pinGeometry(execution);
   }
   for(const auto* phase:{&execution.before,&execution.after}){
    for(const auto& pass:*phase){
     if(const auto* graphics=std::get_if<TextureExecution::Graphics>(&pass)){
      if(graphics->bindings.pipeline){bind.pinPipeline(graphics->bindings.pipeline);}
      if(graphics->parameterScope){bind.attachmentPins.insert(graphics->parameterScope->resume);}
      if(original&&!program.original->buffers.empty()){pinGeometry(graphics->bindings);}
     }else{
      const auto& compute=std::get<TextureExecution::Dispatch>(pass);
      bind.pinPipeline(compute.pipeline);bind.attachmentPins.insert(compute.scope.resume);
     }
    }
   }
   if(strict||execution.pipeline||!execution.before.empty()||!execution.after.empty()||!execution.bindings.empty()||!execution.vertices.empty()||execution.index){
    result=std::move(execution);return;
   }
  }
 });
 return planned;
}
void bindTextureDraw(VkCommandBuffer command,const TextureDraw& plan,bool mod,uint32_t first=0,bool extra=true){
 auto bind=tintCmdBindDescriptorSets.load();
 for(const auto& set:plan.bindings){
  if(set.index>=first&&(extra||!set.extraLayout)&&(mod||set.original)){
   bind(command,VK_PIPELINE_BIND_POINT_GRAPHICS,set.extraLayout?set.extraLayout:plan.layout,
        set.index,1,mod?&set.replacement:&set.original,0,nullptr);
  }
 }
}
void noteTextureDraw(VkCommandBuffer command,const TextureDraw& plan,unsigned firstSet=0){
 if(!plan.firstImages.empty()){
  tintObserve([&](auto& state){
   const auto cmd=state.commands.find(command);if(cmd==state.commands.end())return;
   auto& u=state.devices.at(cmd->second.first).upload;
   for(const auto& [set,binding,id]:plan.firstImages){
    if(set<firstSet||id>=u.images.size()||id>=u.imageKeys.size()||!u.images[id].view)continue;
    auto& time=u.textureTiming.at(u.imageKeys[id]);if(time.firstBound)continue;
    const auto now=textureNow();const auto& image=u.images[id];time.firstBound=true;
    char hash[9]{};
    if(const auto captured=T().boundResource(gpuHandle(command),{ResourceKind::Texture,set,binding})){
     std::snprintf(hash,sizeof hash,"%08x",*captured);
    }
    T().noteTextureEvent("vulkan-texture-first-bind",textureDetails(u.assets[id],image)+
       (plan.originalIni?" route=original-ini":" route=compatibility")+
       " set="+std::to_string(set)+" binding="+std::to_string(binding)+
       " original_hash="+(hash[0]?hash:"unknown")+
       " match_us="+std::to_string(time.firstMatch)+" bind_us="+std::to_string(now)+
       " match_to_bind_us="+std::to_string(now-time.firstMatch)+
       " submit_to_bind_us="+std::to_string(now-image.submittedAt));
   }
  });
 }
 T().renderDraws[plan.profile].fetch_add(1,std::memory_order_relaxed);
 if(plan.originalIni){T().renderedOriginalIni[plan.profile].store(true,std::memory_order_relaxed);}
 if(plan.ui){T().renderedUi[plan.profile].fetch_or(plan.ui,std::memory_order_relaxed);}
}
void recordRenderDraw(VkCommandBuffer command,const ms::vkcap::RenderDraw& draw){
 if(draw.multi.active){
  const auto& multi=draw.multi;
  if(draw.indexed){
   gpuCmdDrawMultiIndexedEXT.load()(command,multi.drawCount,static_cast<const VkMultiDrawIndexedInfoEXT*>(multi.ranges),
                                  draw.instances,draw.firstInstance,multi.stride,multi.vertexOffset);
  }else{
   gpuCmdDrawMultiEXT.load()(command,multi.drawCount,static_cast<const VkMultiDrawInfoEXT*>(multi.ranges),
                            draw.instances,draw.firstInstance,multi.stride);
  }
  return;
 }
 if(draw.indirectCall()){
  const auto& indirect=draw.indirect;
  const auto buffer=reinterpret_cast<VkBuffer>(uintptr_t(indirect.arguments));
  if(indirect.entry==NativeIndirectDraw::Indirect){
   const auto record=draw.indexed?gpuCmdDrawIndexedIndirect.load():gpuCmdDrawIndirect.load();
   record(command,buffer,indirect.offset,indirect.drawCount,indirect.stride);
  }else{
   const auto record=indirect.entry==NativeIndirectDraw::CountKHR?
    (draw.indexed?gpuCmdDrawIndexedIndirectCountKHR.load():gpuCmdDrawIndirectCountKHR.load()):
    (draw.indexed?gpuCmdDrawIndexedIndirectCount.load():gpuCmdDrawIndirectCount.load());
   record(command,buffer,indirect.offset,reinterpret_cast<VkBuffer>(uintptr_t(indirect.countBuffer)),
          indirect.countOffset,indirect.drawCount,indirect.stride);
  }
  return;
 }
 if(draw.indexed){cmdDrawIndexed.load()(command,draw.count,draw.instances,draw.first,draw.baseVertex,draw.firstInstance);}
 else{gpuCmdDraw.load()(command,draw.count,draw.instances,draw.first,draw.firstInstance);}
}
bool recordTransparencyGeometry(VkCommandBuffer command,const ms::vkcap::RenderDraw& draw,
                                const TransparencyDraw& plan,LayerVotes* votes=nullptr){
 if(!draw.count||!draw.instances)return false;
 std::array<bool,2> first{};
 bool active=false;
 tintObserve([&](auto& state){
  const auto found=state.commands.find(command);
  if(found==state.commands.end())return;
  auto& bind=found->second.second;
  if(!bind.deferred||bind.deferred->pass!=DeferredRecording::Pass::Geometry||
     bind.deferred->transparency.serial!=plan.token.serial||bind.deferred->transparency.buffer!=plan.token.buffer||
     bind.targets.framebuffer!=plan.original.framebuffer||transferScopeError(state.devices.at(found->second.first),bind))return;
  for(unsigned i=0;i<plan.sides.size();++i){
   if(!plan.sides[i].shader.pipeline)continue;
   auto& side=bind.deferred->layers[i];
   first[i]=!std::exchange(side.recorded,true);
   if(!votes){side.unconditional=true;}
   else{
    if(!side.vote)side.vote=std::make_shared<LayerVote>();
    (*votes)[i]=side.vote;
   }
  }
  active=true;
 });
 if(!active)return false;
 const auto pipeline=tintCmdBindPipeline.load();
 const auto descriptors=tintCmdBindDescriptorSets.load();
 gpuCmdEndRenderPass.load()(command);
 for(unsigned i=0;i<plan.sides.size();++i){
  const auto& side=plan.sides[i];
  if(!side.shader.pipeline)continue;
  if(first[i])for(const auto& clear:side.clear){clear.record(command);}
  RecordedOutputBinding{side.output}.record(command);
  pipeline(command,VK_PIPELINE_BIND_POINT_GRAPHICS,side.shader.pipeline);
  const auto& extra=side.shader.descriptor;
  descriptors(command,VK_PIPELINE_BIND_POINT_GRAPHICS,extra.extraLayout,extra.index,1,&extra.replacement,0,nullptr);
  recordRenderDraw(command,draw);
  gpuCmdEndRenderPass.load()(command);
 }
 RecordedOutputBinding{plan.original}.record(command);
 return true;
}
void recordRegexDraw(VkCommandBuffer command,const ms::vkcap::RenderDraw& draw,const RegexDraw& shader){
 tintCmdBindPipeline.load()(command,VK_PIPELINE_BIND_POINT_GRAPHICS,shader.pipeline);
 const auto& extra=shader.descriptor;
 if(extra.replacement){
  tintCmdBindDescriptorSets.load()(command,VK_PIPELINE_BIND_POINT_GRAPHICS,extra.extraLayout,extra.index,1,&extra.replacement,0,nullptr);
 }
 recordRenderDraw(command,draw);
}
template<class Restore>
void recordTexFxDraw(VkCommandBuffer command,const ms::vkcap::RenderDraw& draw,const TransparencyDraw& plan,Restore restoreBindings){
 uint32_t end=0;
 for(const auto& span:plan.spans){
  const auto [offset,count]=span.range;
  if(offset<end||offset>=draw.count||!count||count>draw.count-offset||uint64_t(draw.first)+offset>UINT32_MAX){
   recordRegexDraw(command,draw,plan.unpaired);return;
  }
  end=offset+count;
  if(end<draw.count&&uint64_t(draw.first)+end>UINT32_MAX){recordRegexDraw(command,draw,plan.unpaired);return;}
 }
 const auto slice=[&](uint32_t offset,uint32_t count){
  return ms::vkcap::RenderDraw{draw.indexed,count,draw.instances,draw.first+offset,draw.firstInstance,draw.baseVertex};
 };
 uint32_t offset=0;
 for(const auto& span:plan.spans){
  const auto center=slice(span.range.offset,span.range.count);
  const auto& layer=*span.layer;
  if(layer.requestRecorded){
   if(!*layer.requestRecorded)continue;
  }else{
   if(!recordTransparencyGeometry(command,center,layer))continue;
   restoreBindings();
  }
  if(offset<span.range.offset){recordRegexDraw(command,slice(offset,span.range.offset-offset),plan.unpaired);}
  recordRegexDraw(command,center,span.opaque);
  offset=span.range.offset+span.range.count;
 }
 if(offset<draw.count){recordRegexDraw(command,slice(offset,draw.count-offset),plan.unpaired);}
}
void bindNativeSceneDraw(VkCommandBuffer command,const NativeSceneDraw& state){
 constexpr auto graphics=VK_PIPELINE_BIND_POINT_GRAPHICS;
 tintCmdBindPipeline.load()(command,graphics,state.pipeline);
 if(state.viewport){tintCmdSetViewport.load()(command,0,1,&*state.viewport);}
 if(state.scissor){gpuCmdSetScissor.load()(command,0,1,&*state.scissor);}
 if(state.rate){state.rate->command(command,&state.rate->size,state.rate->combiners.data());}
 if(state.stencil){
  const auto stencil=gpuCmdSetStencilReference.load();
  if((*state.stencil)[0]==(*state.stencil)[1]){stencil(command,VK_STENCIL_FACE_FRONT_AND_BACK,(*state.stencil)[0]);}
  else{
   stencil(command,VK_STENCIL_FACE_FRONT_BIT,(*state.stencil)[0]);
   stencil(command,VK_STENCIL_FACE_BACK_BIT,(*state.stencil)[1]);
  }
 }
 const auto bind=tintCmdBindDescriptorSets.load();
 for(uint32_t set=0;set<state.recipe->layout->sets.size();++set){
  const auto& offsets=state.descriptors.offsets[set];
  bind(command,graphics,state.descriptors.layout,set,1,&state.descriptors.sets[set],uint32_t(offsets.size()),offsets.data());
 }
 for(uint32_t slot=0;slot<state.vertices.size();++slot){
  if(state.vertices[slot]){upCmdBindVertexBuffers.load()(command,slot,1,&state.vertices[slot],&state.offsets[slot]);}
 }
 if(state.index){restoreIndexBuffer(command,state.index,state.indexOffset,state.indexType,state.indexSize,state.indexRange);}
}
void recordNativeScenePass(VkCommandBuffer command,const NativeScenePass& pass){
 // Native replay runs between render passes. Its output images already have
 // the copy/clear contents requested by the caller, in GENERAL.
 RecordedOutputBinding{pass.scope}.record(command);
 for(const auto& draw:pass.draws){
  bindNativeSceneDraw(command,draw);
  recordRenderDraw(command,draw.draw);
 }
 gpuCmdEndRenderPass.load()(command);
}
struct SceneCompositeDraw {
 VkPipeline pipeline{};
 VkPipelineLayout layout{};
 VkDescriptorSet set{};
 std::optional<ParameterUpdate> parameters;
};
std::optional<SceneCompositeDraw> planSceneComposite(VkDevice logical,TintDevice& device,TintCmd& command,
                                                    const DeferredRecording& scene,const DeferredLayer& layer,bool back,
                                                    const std::shared_ptr<const customShader::RenderTarget>& target,std::string& reason){
 ShaderPipelines::Cached* shader=nullptr;
 const auto handle=queueGraphicsPipeline(device,{},{},{scene.compositor},reason,shader,target);
 if(!handle)return {};
 const auto nearest=iniSampler(logical,device.shaders,{VK_FILTER_NEAREST,VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE});
 if(!nearest){reason="透明合成采样器不可用";return {};}
 const auto& nativeDepth=scene.lights.front().samples[SceneDepth];
 const auto depthView=device.targets.views.find(nativeDepth.imageView);
 const auto sampledDepth=device.temporaryDepthViews.find(attachmentView(layer.depthSample.attachment));
 if(depthView==device.targets.views.end()||depthView->second.range.aspectMask!=VK_IMAGE_ASPECT_DEPTH_BIT||
    sceneImage(device.targets,depthView->first,depthView->second.generation,VK_IMAGE_ASPECT_DEPTH_BIT)!=scene.copiedDepth||
    sampledDepth==device.temporaryDepthViews.end()){
  reason="透明合成缺少原生深度副本或离屏深度视图";return {};
 }
 ShaderPipelines::Cached::Values values{};
 std::optional<ParameterUpdate> params;
 const auto& variant=shader->variant;
 constexpr auto sampled=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
 for(size_t i=0;i<variant.extra.size();++i){
  const auto& row=variant.extra[i];
  auto& [view,sampler,buffer,range,layout,texels]=values[i];
  if(row.resource.type==VK_DESCRIPTOR_TYPE_SAMPLER&&row.binding==0){sampler=nearest;continue;}
  if(row.resource.type==sampled&&customShader::iniParamsBinding(row.binding,row.resource)){
   migoto::IssuedDraw draw;
   draw.shaderParams[{70,'x'}]=back?1.f:2.f;
   if(!bindIniParams(device,command,draw,view,params,reason,true)&&
      !bindIniParams(device,command,draw,view,params,reason))return {};
   layout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;continue;
  }
  if(row.resource.type!=sampled||row.resource.dimension!=SpvDim2D||row.resource.count!=1||
     row.resource.arrayed||row.resource.multisampled||row.binding<20||row.binding>23){
   reason="TexFx 合成着色器的资源接口不兼容";return {};
  }
  layout=VK_IMAGE_LAYOUT_GENERAL;
  switch(row.binding){
   case 20:view=attachmentView(layer.lighting[0].attachment);break;
   case 21:view=attachmentView(layer.material[3].attachment);break;
   case 22:view=nativeDepth.imageView;layout=nativeDepth.imageLayout;break;
   case 23:view=sampledDepth->second;break;
  }
 }
 if(variant.set||!variant.layout||variant.extra.size()!=6){reason="TexFx 合成参数未完整绑定";return {};}
 const auto set=extraShaderSet(logical,device,*shader,values,command);
 if(!set){reason="TexFx 合成描述符尚不可用";return {};}
 command.pinPipeline(handle);
 return SceneCompositeDraw{handle,variant.layout,set,std::move(params)};
}
void recordSceneCompositeDraw(VkCommandBuffer command,const AttachmentTransferScope& scope,const SceneCompositeDraw& draw,VkBuffer predicate={},VkDeviceSize offset=0){
 if(draw.parameters){draw.parameters->record(command);}
 RecordedOutputBinding{scope}.record(command);
 tintCmdBindPipeline.load()(command,VK_PIPELINE_BIND_POINT_GRAPHICS,draw.pipeline);
 tintCmdBindDescriptorSets.load()(command,VK_PIPELINE_BIND_POINT_GRAPHICS,draw.layout,0,1,&draw.set,0,nullptr);
 if(predicate){gpuCmdDrawIndirect.load()(command,predicate,offset,1,sizeof(VkDrawIndirectCommand));}
 else{gpuCmdDraw.load()(command,3,1,0,0);}
 gpuCmdEndRenderPass.load()(command);
}
void compositeTransparency(VkCommandBuffer command){
 tintObserve([&](auto& state){
  const auto found=state.commands.find(command);
  if(found==state.commands.end())return;
  auto& [logical,bind]=found->second;
  auto& device=state.devices.at(logical);
  if(!bind.deferred||bind.deferred->pass!=DeferredRecording::Pass::Lighting)return;
  auto& scene=*bind.deferred;
  if(scene.compositeRecorded||scene.replayStateMissing||!scene.skyState||!scene.depthCopy||!scene.compositor||
     scene.lights.empty()||!findCompositionUniform(bind,scene.transparency)||
     bind.graphicsSetsUsed>scene.skyState->recipe->layout->sets.size())return;
  const auto& recording=bind.targets;
  if(const auto error=requestResumePass(device,bind))return;
  const auto original=device.resumedPasses.at({recording.pass,recording.passGeneration});
  const auto& frame=device.targets.framebuffers.at(recording.framebuffer);
  auto compositeOutputs=emptyOutputs();
  compositeOutputs[0]=sceneOutputRef(device.targets,recording,0);
  const auto composite=requestOutputFramebuffer(device,recording,frame,{},compositeOutputs,OutputChange::Composite,false);
  if(!composite.pass){noteTransparency(device,bind.pipeline,composite.error);return;}
  const AttachmentTransferScope originalScope{recording.framebuffer,recording.area,original};
  const AttachmentTransferScope compositeScope{composite.pass->framebuffer,recording.area,composite.pass};
  struct Side {
   NativeScenePass depth,light;
   std::array<RecordedTemporaryClear,3> clear;
   SceneCompositeDraw composite;
  };
  std::array<std::optional<Side>,2> pending;
  const auto& restore=*scene.skyState;
  const auto restorable=[&](const NativeSceneDraw& replay){
   if(replay.index&&!restore.index)return false;
   for(size_t i=0;i<replay.vertices.size();++i){if(replay.vertices[i]&&!restore.vertices[i])return false;}
   return true;
  };
  if(!restorable(*scene.depthCopy)||!std::all_of(scene.lights.begin(),scene.lights.end(),restorable)){
   noteTransparency(device,bind.pipeline,"无法恢复合成后的游戏几何绑定");return;
  }
  std::string reason;
  for(unsigned i=0;i<scene.layers.size();++i){
   const auto& layer=scene.layers[i];
   if(!layer.recorded)continue;
   auto depthOutputs=emptyOutputs();depthOutputs[8]=layer.depthSample;
   SceneTextures depthInput{};depthInput[SceneDepth]=layer.depth;
   const std::vector<NativeSceneDraw> depthDraw{*scene.depthCopy};
   auto depth=planNativeScenePass(logical,device,bind,depthDraw,depthOutputs,depthInput,reason);
   auto lightOutputs=emptyOutputs();lightOutputs[8]=layer.depth;
   std::copy(layer.lighting.begin(),layer.lighting.end(),lightOutputs.begin());
   SceneTextures lightInput{};lightInput[SceneDepth]=layer.depthSample;
   for(unsigned role=0;role<scene.lightInputs.size();++role){
    const auto material=std::find(scene.colors.begin(),scene.colors.end(),scene.lightInputs[role]);
    if(material==scene.colors.end())return;
    lightInput[role]=layer.material[size_t(material-scene.colors.begin())];
   }
   const auto depthReason=reason;
   auto light=planNativeScenePass(logical,device,bind,scene.lights,lightOutputs,lightInput,reason);
   const auto lightReason=reason;
   auto overlay=planSceneComposite(logical,device,bind,scene,layer,i!=0,composite.pass->independent,reason);
   if(!depth||!light||!overlay){
    noteTransparency(device,bind.pipeline,!depth?depthReason:!light?lightReason:reason);return;
   }
   std::array<RecordedTemporaryClear,3> clear;
   for(unsigned j=0;j<clear.size();++j){
    auto task=clearSceneImage(device,j<2?layer.lighting[j]:layer.depthSample);
    if(!task)return;
    clear[j]=std::move(*task);
   }
   pending[i]=Side{std::move(*depth),std::move(*light),std::move(clear),std::move(*overlay)};
  }
  size_t gated=0;
  for(const auto& layer:scene.layers)if(layer.recorded&&!layer.unconditional&&layer.vote)++gated;
  if(gated&&(!bind.skinGates||bind.skinGates->submitted||!gpuCmdDrawIndirect.load()||
      gated>SkinGatePage::entries-bind.skinGates->entries))return;
  bind.attachmentPins.insert(original);bind.attachmentPins.insert(composite.pass);
  // The copied depth used by the game remains distinct from the active layer depth/stencil.
  // The sky draw has already been recorded and its state is restored before forward rendering.
  gpuCmdEndRenderPass.load()(command);
  for(auto i=pending.rbegin();i!=pending.rend();++i){
   if(!*i)continue;
   const auto& side=**i;
   for(const auto& clear:side.clear){clear.record(command);}
   recordNativeScenePass(command,side.depth);
   recordNativeScenePass(command,side.light);
   const auto& layer=scene.layers[size_t(pending.rend()-i-1)];
   VkBuffer predicate{};
   VkDeviceSize offset=0;
   if(!layer.unconditional&&layer.vote){
    auto& table=*bind.skinGates;
    auto& vote=*layer.vote;
    vote.first=table.entries++;vote.armed=true;
    predicate=table.page->gpu.buffer;offset=vote.first*sizeof(VkDrawIndexedIndirectCommand);
    const VkDrawIndirectCommand args{3,0,0,0};
    std::memcpy(static_cast<uint8_t*>(table.page->mapped)+offset,&args,sizeof args);
   }
   recordSceneCompositeDraw(command,compositeScope,side.composite,predicate,offset);
  }
  RecordedOutputBinding{originalScope}.record(command);
  bindNativeSceneDraw(command,restore);
  scene.compositeRecorded=true;
  noteTransparency(device,bind.pipeline,"已在天空与前向绘制之间录制 TexFx 透明合成");
 });
}
void bindVertexOverrides(VkCommandBuffer command,const std::vector<TextureDraw::VertexBinding>& vertices,bool replace){
 auto bind=upCmdBindVertexBuffers.load();
 for(const auto& vertex:vertices){
  bind(command,vertex.slot,1,replace?&vertex.replacement:&vertex.original,
       replace?&vertex.replacementOffset:&vertex.originalOffset);
 }
}
void recordTexturePass(VkCommandBuffer command,const ms::vkcap::RenderDraw& draw,const TextureDraw& plan,bool standalone=false,
                       const IndirectCommand* indirect=nullptr){
 if(plan.pipeline){tintCmdBindPipeline.load()(command,VK_PIPELINE_BIND_POINT_GRAPHICS,plan.pipeline);}
 plan.viewports.apply(command,true);
 bindTextureDraw(command,plan,true);
 bindVertexOverrides(command,plan.vertices,true);
 if(plan.index){cmdBindIndexBuffer.load()(command,gpuHandle(plan.index->replacement),0,plan.index->replacementType);}
 bool didDraw=true;
 if(plan.transparencyOnly){
  didDraw=recordTransparencyGeometry(command,draw,*plan.transparency);
  *plan.transparency->requestRecorded=didDraw;
 }else if(plan.transparency){
  recordTexFxDraw(command,draw,*plan.transparency,[&]{bindTextureDraw(command,plan,true,0,false);});
 }else if(indirect){
  if(draw.indexed){gpuCmdDrawIndexedIndirect.load()(command,indirect->buffer,indirect->offset,1,sizeof(VkDrawIndexedIndirectCommand));}
  else{gpuCmdDrawIndirect.load()(command,indirect->buffer,indirect->offset,1,sizeof(VkDrawIndirectCommand));}
 }else{recordRenderDraw(command,draw);}
 bindTextureDraw(command,plan,false);
 if(plan.index){restoreIndexBuffer(command,plan.index->original,plan.index->originalOffset,plan.index->originalType,
                                   plan.index->originalSize,plan.index->originalRange);}
 bindVertexOverrides(command,plan.vertices,false);
 if((plan.pipeline||plan.transparencyOnly)&&!standalone){tintCmdBindPipeline.load()(command,VK_PIPELINE_BIND_POINT_GRAPHICS,plan.originalPipeline);}
 plan.viewports.apply(command,false);
 if(!standalone&&didDraw){noteTextureDraw(command,plan);}
}
void recordComputeDispatch(VkCommandBuffer command,const TextureExecution::Dispatch& pass,const TextureExecution::ComputeRestore& native){
 constexpr auto compute=VK_PIPELINE_BIND_POINT_COMPUTE;
 constexpr auto shader=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,all=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
 constexpr auto shaderAccess=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
 constexpr auto memory=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
 const auto indirectAccess=pass.indirect?VK_ACCESS_INDIRECT_COMMAND_READ_BIT:0u;
 const auto indirectStage=pass.indirect?VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT:0u;
 const VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,memory,shaderAccess|indirectAccess};
 const VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,memory};
 const auto barrier=upCmdPipelineBarrier.load();
 const auto pipeline=tintCmdBindPipeline.load();
 const auto descriptors=tintCmdBindDescriptorSets.load();
 gpuCmdEndRenderPass.load()(command);
 if(pass.parameters){pass.parameters->record(command);}
 if(pass.argumentKernel)pass.argumentKernel->record(command);
 barrier(command,all,shader|indirectStage,0,1,&before,0,nullptr,0,nullptr);
 pipeline(command,compute,pass.pipeline);
 if(pass.descriptors){descriptors(command,compute,pass.layout,0,1,&pass.descriptors,0,nullptr);}
 if(pass.indirect){gpuCmdDispatchIndirect.load()(command,pass.indirect->buffer,pass.indirect->offset);}
 else{upCmdDispatch.load()(command,pass.groups[0],pass.groups[1],pass.groups[2]);}
 for(const auto& write:pass.writes){T().updated(gpuHandle(command),write.handle,write.offset,write.size,nullptr);}
 barrier(command,shader,all,0,1,&after,0,nullptr,0,nullptr);
 if(pass.descriptors){native.restore(command);}
 else if(native.pipeline){pipeline(command,compute,native.pipeline);}
 pass.scope.restore(command);
}
void graphicsStorageBarrier(VkCommandBuffer command){
 constexpr auto all=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
 constexpr auto accesses=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
 const VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,accesses,accesses};
 upCmdPipelineBarrier.load()(command,all,all,0,1,&barrier,0,nullptr,0,nullptr);
}
void finishStorageDraw(VkCommandBuffer command,const AttachmentTransferScope& scope){
 gpuCmdEndRenderPass.load()(command);
 graphicsStorageBarrier(command);
 scope.restore(command);
}
void recordTexturePasses(VkCommandBuffer command,const std::vector<TextureExecution::Pass>& passes,
                         const std::vector<TimedAttachmentOperation>& operations,
                         const std::optional<TextureExecution::ComputeRestore>& native,bool standalone){
 size_t next=0;
 for(size_t i=0;i<passes.size();++i){
  recordAttachmentOperations(command,operations,next,i);
  if(const auto* dispatch=std::get_if<TextureExecution::Dispatch>(&passes[i])){
   recordComputeDispatch(command,*dispatch,native.value());
  }else{
   const auto& graphics=std::get<TextureExecution::Graphics>(passes[i]);
   if(!graphics.draw.hasWork()&&!graphics.indirect)continue;
   if(graphics.parameterScope){
    gpuCmdEndRenderPass.load()(command);
    if(graphics.bindings.parameters)graphics.bindings.parameters->record(command);
    if(graphics.bindings.writesStorage)graphicsStorageBarrier(command);
    graphics.parameterScope->restore(command);
   }
   recordTexturePass(command,graphics.draw,graphics.bindings,standalone,graphics.indirect?&*graphics.indirect:nullptr);
   if(graphics.bindings.writesStorage)finishStorageDraw(command,*graphics.parameterScope);
  }
 }
 recordAttachmentOperations(command,operations,next,passes.size());
}
bool executeTextureDraw(VkCommandBuffer command,const ms::vkcap::RenderDraw& draw,const TextureExecution& plan){
 if(!plan.skip&&!plan.pipeline&&plan.bindings.empty()&&plan.vertices.empty()&&!plan.index&&
    plan.before.empty()&&plan.after.empty()&&plan.attachments.empty())return false;
 recordTexturePasses(command,plan.before,plan.attachments.before,plan.restoreCompute);
 if(!plan.skip||plan.callerFallback){recordTexturePass(command,draw,plan);}
 else if(plan.before.empty()&&plan.after.empty()){noteTextureDraw(command,plan);}
 recordTexturePasses(command,plan.after,plan.attachments.after,plan.restoreCompute);
 return true;
}
bool renderTextureDraw(VkCommandBuffer command,const ms::vkcap::RenderDraw& draw,PublicPass& observation){
 const auto planned=planTextureDraw(command,draw);
 if(planned&&(!planned->skip||planned->callerFallback))observation.emitted();
 return planned&&executeTextureDraw(command,draw,*planned);
}
void resourceBatchedDraw(VkCommandBuffer command,const ms::vkcap::RenderDraw& draw){
 if(!draw.hasWork()){recordRenderDraw(command,draw);return;}
 invalidateSceneCommands(command);
 std::shared_lock<std::shared_mutex> catalog(T().registryMutex);
 if(T().inspectShaders&&T().evidenceActive()){captureNativeEvidence(command,draw);}
 if(T().inspectResources){T().observeResources(gpuHandle(command),false);}
 PublicPass observation(command,false);observation.draw(draw);
 if(T().renderTextures&&renderTextureDraw(command,draw,observation))return;
 observation.emitted();
 recordRenderDraw(command,draw);
}
struct TintDraw {
 struct Pass {
  ms::Submesh range;VkDescriptorSet material;RegexDraw shader;
  ms::LogicDriver::IndexedInstances instances{};
  ShaderViewports viewports{};
  std::optional<ParameterUpdate> parameters{};
  std::optional<AttachmentTransferScope> parameterScope{};
  std::unique_ptr<TextureExecution::Dispatch> dispatch{};
  std::vector<TextureDraw::VertexBinding> vertices{};
  std::optional<ms::vkcap::RenderDraw> layerCall{};
  bool writesStorage=false;
 };
 VkPipelineLayout layout{};VkDescriptorSet original{},replacement{};
 VkPipeline originalPipeline{};
 unsigned bindings=0;std::array<VkBuffer,maxSkinVertexBindings> oldVertex{},newVertex{};
 std::array<VkDeviceSize,maxSkinVertexBindings> oldOffsets{};
 VkBuffer oldIndex{},newIndex{};VkDeviceSize oldIndexOffset=0;VkIndexType oldIndexType=VK_INDEX_TYPE_UINT16,newIndexType=VK_INDEX_TYPE_UINT16;
 VkDeviceSize oldIndexSize=VK_WHOLE_SIZE;BindIndexRange oldIndexRange=nullptr;
 ms::Submesh slot{};bool skip=false,overlayUsed=false;unsigned textures=0;
 std::vector<Pass> draws;
 std::optional<TextureExecution::ComputeRestore> restoreCompute;
 AttachmentOperations attachments;
 size_t preDraws=0;
 std::optional<size_t> originalAfter;
 RegexDraw callerShader;
 std::pair<uint64_t,uint64_t> skinUse{};
 std::shared_ptr<const ms::VulkanSkinPayload> packedMesh{};
 std::vector<SkinNeed> deferredSkin{};
 std::shared_ptr<LayerVotes> layerVotes{};
 VkBuffer gateBuffer{};
 VkDeviceSize gateOffset=0;
};
SkinUse packedSkinUse(const TintDraw& plan){
 SkinUse use;
 if(!plan.packedMesh||!(plan.bindings&1)||!plan.packedMesh->indexBytes)return use;
 const auto total=plan.packedMesh->indices.size()/plan.packedMesh->indexBytes;
 const auto add=[&](uint32_t first,uint32_t count){
  if(!count||first>total||count>total-first||count>UINT32_MAX-first)return;
  const auto range=std::make_pair(first,first+count);
  if(use.ranges.size()>=128&&!use.ranges.count(range)){T().skinUsageOmitted.fetch_add(1,std::memory_order_relaxed);return;}
  use.ranges.insert(range);
 };
 if(plan.draws.empty()){add(plan.slot.start,plan.slot.count);}
 for(const auto& pass:plan.draws){
  if(pass.dispatch||!pass.instances.packedGeometry()||
     std::any_of(pass.vertices.begin(),pass.vertices.end(),[](const auto& bind){return bind.slot==0;}))continue;
  if(pass.layerCall){
   if(!pass.layerCall->indexed||pass.layerCall->baseVertex)continue;
   add(pass.layerCall->first,pass.layerCall->count);
  }else{add(pass.range.start,pass.range.count);}
 }
 if(!use.ranges.empty()){use.mesh=plan.packedMesh;}
 return use;
}
using SkinGateSlot=std::array<uint32_t,5>;
static_assert(sizeof(SkinGateSlot)==sizeof(VkDrawIndexedIndirectCommand));
static_assert(offsetof(VkDrawIndirectCommand,instanceCount)==offsetof(VkDrawIndexedIndirectCommand,instanceCount));
static_assert(offsetof(VkDispatchIndirectCommand,y)==offsetof(VkDrawIndexedIndirectCommand,instanceCount));
using ms::vkcap::SkinBranch;
using ms::vkcap::skinBranchBit;
unsigned skinAttachmentEffects(const AttachmentOperations& attachments,bool preparing=false){
 unsigned effects=attachments.changesOutputs&&!attachments.preservesOutputs?skinBranchBit(SkinBranch::Output):0;
 for(const auto* phase:{&attachments.before,&attachments.after}){
  for(const auto& op:*phase){
   if(op.kernel)continue;
   if(preparing){
    if(const auto* copy=std::get_if<RecordedAttachmentCopy>(&op.action);copy&&copy->storage.valid())continue;
    if(const auto* fill=std::get_if<RecordedTemporaryClear>(&op.action);fill&&fill->storage.valid())continue;
    if(const auto* copy=std::get_if<RecordedBufferCopy>(&op.action);copy&&copy->storage)continue;
    if(const auto* fill=std::get_if<RecordedBufferClear>(&op.action);fill&&fill->storage)continue;
   }
   if(std::holds_alternative<RecordedAttachmentCopy>(op.action)){effects|=skinBranchBit(SkinBranch::ImageCopy);}
   else if(std::holds_alternative<RecordedBufferCopy>(op.action)){effects|=skinBranchBit(SkinBranch::BufferCopy);}
   else if(const auto* output=std::get_if<RecordedOutputBinding>(&op.action)){
    if(!attachments.preservesOutputs||!output->scope.resume){effects|=skinBranchBit(SkinBranch::Output);}
   }
   else{effects|=skinBranchBit(SkinBranch::Clear);}
  }
 }
 return effects;
}
// Component has a regular material draw even when detached composition is
// unavailable. A standalone T request has no such fallback. Never record
// its attachment work behind a draw-only indirect gate.
bool needsIndependentLayer(const ms::LogicDriver::LiveDraw& selection){
 return std::any_of(selection.texFxRequests.begin(),selection.texFxRequests.end(),[](const auto& request){
  return !request.pairedDraws&&wantsTexFxLayers(request.issued.shaderRegex);
 });
}
bool canPlanSkinLayers(const TintDraw& plan,const ms::LogicDriver::LiveDraw& selection){
 return plan.attachments.empty()&&selection.dispatches.empty()&&
        (plan.deferredSkin.empty()||(!selection.texFxRequests.empty()&&gpuCmdDrawIndirect.load()));
}
unsigned skinGateEffects(const TintDraw& plan){
 auto effects=skinAttachmentEffects(plan.attachments);
 if(plan.callerShader.transparency){effects|=skinBranchBit(SkinBranch::TexFx);}
 for(const auto& pass:plan.draws){
  if(pass.dispatch&&((pass.dispatch->indirect&&!pass.dispatch->immutableArguments&&!pass.dispatch->argumentKernel)||!gpuCmdDispatchIndirect.load()||!plan.restoreCompute)){
   effects|=skinBranchBit(SkinBranch::Compute);
  }
  // A complete private IniParams upload is scratch preparation. Every consumer
  // overwrites the entire image and restores its sampled layout before use.
  if((pass.parameters||pass.writesStorage)!=bool(pass.parameterScope)){effects|=skinBranchBit(SkinBranch::IniParams);}
  if(pass.layerCall?(!plan.layerVotes||!pass.shader.transparency||!pass.shader.transparency->requestRecorded):
                    bool(pass.shader.transparency)){effects|=skinBranchBit(SkinBranch::TexFx);}
 }
 return effects;
}
std::optional<std::vector<SkinGateSlot>> skinGateArguments(const TintDraw& plan,const migoto::DrawArguments& caller,
                                                         bool firstInstance,bool nonIndexed){
 // An indirect draw cannot suppress a separate transfer, render pass or dispatch.
 if(!caller.indexed||skinGateEffects(plan)||
    (!plan.skip&&!(plan.bindings&1))||(!firstInstance&&caller.firstInstance))return {};
 std::vector<SkinGateSlot> args{{caller.count,caller.instances,caller.first,uint32_t(caller.baseVertex),caller.firstInstance}};
 if(plan.skip){
  if(!plan.draws.empty()||plan.originalAfter||plan.callerShader.pipeline)return {};
 }else if(plan.draws.empty()){
  args.push_back({plan.slot.count,caller.instances,plan.slot.start,0,caller.firstInstance});
 }else{
  for(size_t i=0;i<=plan.draws.size();++i){
   if(plan.originalAfter==i){args.push_back(args.front());}
   if(i==plan.draws.size())break;
   const auto& pass=plan.draws[i];
   if(pass.dispatch){
    if(pass.dispatch->argumentKernel)continue;
    const auto& groups=pass.dispatch->groups;
    args.push_back({groups[0],groups[1],groups[2],0,0});
    continue;
   }
   if(pass.layerCall){
    const auto& call=*pass.layerCall;
    if(!call.indexed||call.opaque()||!call.hasWork()||(!firstInstance&&call.firstInstance))return {};
    args.push_back({call.count,call.instances,call.first,uint32_t(call.baseVertex),call.firstInstance});
    continue;
   }
   if(const auto& proc=pass.instances.procedural){
    if(!proc->count)continue;
    if(!nonIndexed||(!firstInstance&&proc->firstInstance))return {};
    args.push_back({proc->count,proc->instances,proc->first,proc->firstInstance,0});
    continue;
   }
   if(pass.instances.callerGeometry){args.push_back(args.front());continue;}
   if(!firstInstance&&pass.instances.first)return {};
   args.push_back({pass.range.count,pass.instances.count,pass.range.start,0,pass.instances.first});
  }
 }
 return args;
}
const customShader::ShaderPtr& branchShader(bool image=false){
 const auto load=[](bool images)->customShader::ShaderPtr{
  auto result=std::make_shared<customShader::Shader>();
  auto stage=std::make_shared<customShader::Stage>();
  if(images)stage->code={
#include "vk_gate_image.inc"
  };
  else stage->code={
#include "vk_gate.inc"
  };
  stage->bindings=customShader::reflect(stage->code,"main",VK_SHADER_STAGE_COMPUTE_BIT);
  result->compute=std::move(stage);
  result->version=nextShaderVersion.fetch_add(1,std::memory_order_relaxed);
  return result;
 };
 if(image){static const auto images=load(true);return images;}
 static const auto shader=load(false);return shader;
}
enum class BranchOperation:uint32_t {Copy,Fill,Arguments};
struct BranchRange {
 VkBuffer source{},destination{};
 VkDeviceSize first=0,target=0,size=0;
 BranchOperation operation{};
 uint32_t pattern=0;
 BranchImage image{};
 bool valid(VkDeviceSize limit)const{
  if(image.dst)return image.valid();
  return destination&&size&&!(size%4)&&!(first%4)&&!(target%4)&&
         size<=limit&&target<=limit-size&&first<=limit-size&&
         (operation==BranchOperation::Fill||(source&&source!=destination))&&
         (operation!=BranchOperation::Arguments||(size==sizeof(VkDispatchIndirectCommand)&&target==0));
 }
};
std::shared_ptr<BranchKernel> planBranchKernel(VkDevice logical,TintDevice& dev,TintCmd& cmd,
                                               const BranchRange& range,std::shared_ptr<const SavedCompute>& saved){
 auto& shaders=dev.shaders;
 if(!range.valid(shaders.storageLimit)||!gpuCmdDispatchIndirect.load()||shaders.descriptorGuard||
    !upCmdPipelineBarrier.load()||!shaders.computeGroupLimit[0])return {};
 if(!saved){
  const auto pool=dev.families.find(cmd.pool);
  if(pool==dev.families.end()||!shaders.computeFamilies.count(pool->second)||cmd.computeRestoreUnknown)return {};
  const auto recipe=shaders.layouts.find(cmd.computeRestoreLayout);
  if(cmd.computeRestoreLayout&&(recipe==shaders.layouts.end()||recipe->second!=cmd.computeRestoreRecipe))return {};
  saved=std::make_shared<SavedCompute>(SavedCompute{cmd.compute,cmd.computeRestoreLayout,cmd.computeRestoreSets,cmd.computeRestoreOffsets});
 }
 bool text=false;
 std::string reason;
 auto* pipeline=queueComputePipeline(dev,[&](const auto&){return branchShader(bool(range.image.dst));},{""},text,reason);
 const bool fill=range.operation==BranchOperation::Fill;
 const auto& limit=shaders.computeGroupLimit;
 const auto& image=range.image;
 const uint32_t words=image.dst?image.size.width*image.size.height:uint32_t(range.size/4);
 uint32_t fields[]={fill?range.pattern:uint32_t(range.first/4),uint32_t(range.target/4),words,uint32_t(range.operation),
                          limit[0],limit[1],limit[2],0};
 if(image.dst){
  fields[0]=image.size.width;fields[1]=words;fields[2]=!image.src;fields[3]=0;
  std::memcpy(fields+4,image.color.float32,sizeof image.color.float32);
 }
 ms::Bytes bytes(sizeof fields);
 std::memcpy(bytes.data(),fields,sizeof fields);
 const auto asset=shaderParameters(dev,std::move(bytes));
 const auto uniform=dev.iniBuffers.find(asset);
 if(!pipeline||uniform==dev.iniBuffers.end())return {};
 ShaderPipelines::Cached::Values values{};
 const auto buffer=uniform->second.buffer;
 if(image.dst){
  values[0]={image.src?image.src:image.dst,{},{},0,VK_IMAGE_LAYOUT_GENERAL,{}};
  values[1]={image.dst,{},{},0,VK_IMAGE_LAYOUT_GENERAL,{}};
 }else{
 values[0]={{},{},fill?buffer:range.source,fill?sizeof fields:range.first+range.size,VK_IMAGE_LAYOUT_UNDEFINED,{}};
 values[1]={{},{},range.destination,range.target+range.size,VK_IMAGE_LAYOUT_UNDEFINED,{}};
 }
 values[2]={{},{},buffer,sizeof fields,VK_IMAGE_LAYOUT_UNDEFINED,{}};
 const auto set=extraShaderSet(logical,dev,*pipeline,values,cmd);
 if(!set)return {};
 cmd.pinPipeline(pipeline->variant.handle);cmd.pinBuffer(buffer);
 if(range.source)cmd.pinBuffer(range.source);
 if(range.destination)cmd.pinBuffer(range.destination);
 auto kernel=std::make_shared<BranchKernel>();
 kernel->pipeline=pipeline->variant.handle;kernel->layout=pipeline->variant.layout;
 kernel->set=set;kernel->saved=saved;
 kernel->groups=std::min({(words+63)/64,limit[0],65535u});
 if(range.operation==BranchOperation::Arguments)kernel->arguments=range.destination;
 return kernel;
}
bool prepareBranchEffects(VkDevice logical,TintDevice& dev,TintCmd& cmd,TintDraw& plan,SkinGatePage& page,
                          std::vector<BranchKernel*>& kernels){
 std::shared_ptr<const SavedCompute> saved;
 bool ready=true;
 for(auto* phase:{&plan.attachments.before,&plan.attachments.after}){
  for(auto& op:*phase){
   BranchRange range;
   if(const auto* copy=std::get_if<RecordedBufferCopy>(&op.action)){
    if(!copy->storage)return false;
    range={copy->source,copy->destination,copy->region.srcOffset,copy->region.dstOffset,copy->region.size};
   }else if(const auto* fill=std::get_if<RecordedBufferClear>(&op.action)){
    if(!fill->storage)return false;
    range={{},fill->buffer,0,fill->offset,fill->size,BranchOperation::Fill,fill->pattern};
   }else if(const auto* copy=std::get_if<RecordedAttachmentCopy>(&op.action)){
    range.image=copy->storage;
   }else if(const auto* fill=std::get_if<RecordedTemporaryClear>(&op.action)){
    range.image=fill->storage;
   }else continue;
   op.kernel=planBranchKernel(logical,dev,cmd,range,saved);
   if(op.kernel){kernels.push_back(op.kernel.get());}else{ready=false;}
  }
 }
 for(auto& pass:plan.draws){
  if(!pass.dispatch||!pass.dispatch->indirect||pass.dispatch->immutableArguments)continue;
  auto& dispatch=*pass.dispatch;
  if(!dispatch.dynamicStorage||!gpuCmdFillBuffer.load())return false;
  constexpr auto bytes=sizeof(VkDispatchIndirectCommand);
  if(!page.arguments.buffer){
   constexpr auto usage=VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
   if(!geometryRoom(dev,65536)||!makeSkinBuffer(logical,dev.upload,page.arguments,bytes,usage,nullptr,65536))return false;
  }
  const auto& src=*dispatch.indirect;
  dispatch.argumentKernel=planBranchKernel(logical,dev,cmd,{src.buffer,page.arguments.buffer,src.offset,0,bytes,
                                                            BranchOperation::Arguments},saved);
  if(dispatch.argumentKernel){
   kernels.push_back(dispatch.argumentKernel.get());
   dispatch.indirect=IndirectCommand{page.arguments.buffer,0};
  }else{ready=false;}
 }
 return ready;
}
bool prepareSkinGate(VkDevice device,TintDevice& dev,TintCmd& state,TintDraw& plan,
                     const migoto::DrawArguments& caller,unsigned profile){
 if(!state.skinGates){
  auto available=std::find_if(dev.skinGatePages.begin(),dev.skinGatePages.end(),[](const auto& page){return page.use_count()==1;});
  if(available==dev.skinGatePages.end()){
   // Bound the mapped pool independently of the number of registered models. An exhausted pool leaves the native draw intact.
   constexpr auto bytes=SkinGatePage::entries*sizeof(VkDrawIndexedIndirectCommand);
   if(dev.skinGatePages.size()>=64||!geometryRoom(dev,bytes+65536))return false;
   auto page=std::make_shared<SkinGatePage>();
   const std::vector<uint8_t> initial(bytes);
   if(!makeSkinBuffer(device,dev.upload,page->gpu,bytes,VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                      initial.data(),VK_WHOLE_SIZE,nullptr,&page->mapped))return false;
   dev.skinGatePages.push_back(std::move(page));
   available=std::prev(dev.skinGatePages.end());
  }
  state.skinGates=std::make_unique<SkinGateRecording>();
  state.skinGates->page=*available;
  state.skinGates->catalog=dev.skinVersion;
 }
 auto& recording=*state.skinGates;
 if(recording.catalog!=dev.skinVersion||recording.submitted)return false;
 std::vector<BranchKernel*> kernels;
 if((!plan.attachments.empty()||plan.restoreCompute)&&
    !prepareBranchEffects(device,dev,state,plan,*recording.page,kernels))return false;
 // A pre-recorded full-range pair needs no new geometry or subdivision
 // when replaying its opaque half. Partial spans require separate arguments.
 for(auto& pass:plan.draws)if(pass.layerCall){
  if(!gpuCmdDrawIndirect.load()||!state.deferred)return false;
  if(!plan.layerVotes)plan.layerVotes=std::make_shared<LayerVotes>();
 }
 if(plan.layerVotes){
  for(auto& pass:plan.draws){
   const auto layers=pass.shader.transparency;
   if(pass.layerCall||!layers||layers->spans.size()!=1)continue;
   const auto& span=layers->spans.front();
   if(span.range.offset||span.range.count!=(pass.instances.callerGeometry?caller.count:pass.range.count)||
      !span.layer||!span.opaque.pipeline||pass.instances.procedural)continue;
   const auto end=plan.draws.begin()+(&pass-plan.draws.data());
   if(std::any_of(plan.draws.begin(),end,[&](const auto& p){return p.layerCall&&p.shader.transparency==span.layer;})){
    pass.shader=span.opaque;
   }
  }
 }
 auto slots=skinGateArguments(plan,caller,dev.shaders.indirectFirstInstance,bool(gpuCmdDrawIndirect.load()));
 if(!slots||slots->size()+kernels.size()>SkinGatePage::entries-recording.entries)return false;
 auto& args=*slots;
 for(auto* kernel:kernels){
  kernel->predicate=recording.page->gpu.buffer;
  kernel->offset=(recording.entries+args.size())*sizeof(SkinGateSlot);
  args.push_back({kernel->groups,1,1,0,0});
 }
 SkinGate gate{std::move(plan.deferredSkin),{},profile,recording.entries};
 gate.layers=plan.layerVotes;
 gate.use=packedSkinUse(plan);
 gate.current=plan.oldVertex[0];gate.revision=plan.skinUse.first;gate.meshVersion=plan.skinUse.second;
 gate.textures=plan.textures;
 for(size_t i=0;i<args.size();++i){
  gate.instances.push_back(args[i][1]);
  if(i){args[i][1]=0;}
 }
 plan.gateOffset=gate.first*sizeof(VkDrawIndexedIndirectCommand);
 plan.gateBuffer=recording.page->gpu.buffer;
 std::memcpy(static_cast<uint8_t*>(recording.page->mapped)+plan.gateOffset,args.data(),args.size()*sizeof(args.front()));
 recording.entries+=args.size();
 recording.gates.push_back(std::move(gate));
 return true;
}
void notePackedSkinUse(VkCommandBuffer command,const TintDraw& plan){
 const auto use=packedSkinUse(plan);
 if(!use.mesh)return;
 tintObserve([&](auto& state){
  const auto found=state.commands.find(command);
  if(found!=state.commands.end()){mergeSkinUse(found->second.second.skinUses,plan.skinUse,use);}
 });
}
std::optional<ms::vkcap::RenderDraw> packedTexFxRange(const migoto::IssuedDraw& issued,
                                                    ms::Submesh row,const ms::vkcap::RenderDraw& caller){
 const bool instanced=issued.kind=="drawindexedinstanced";
 if(!instanced&&issued.kind!="drawindexed")return {};
 const auto args=migoto::texFxIndexedRange(issued,{});
 if(!issued.automatic&&(!args||row.count!=args->count))return {};
 const uint32_t instances=issued.automatic?(instanced?caller.instances:1):args->instances;
 const uint32_t first=issued.automatic?(instanced?caller.firstInstance:0):args->firstInstance;
 if(!row.count||!instances||first<caller.firstInstance||
    uint64_t(first)+instances>uint64_t(caller.firstInstance)+caller.instances)return {};
 return ms::vkcap::RenderDraw{true,row.count,instances,row.start,first,0};
}
struct SkinLayerPass {size_t index,request;bool afterCaller;TintDraw::Pass pass;};
struct SkinLayerCoverage {
 std::shared_ptr<const TransparencyDraw> layer;
 VkDescriptorSet material{};
 size_t expected=0,recorded=0;
 bool packed=false,flipped=false;
 bool allows(bool confirmMaterial,VkDescriptorSet pairedMaterial,bool pairedPacked,bool pairedFlipped){
  if(!confirmMaterial||(layer&&packed&&pairedPacked&&material==pairedMaterial&&flipped==pairedFlipped))return true;
  // The layer still draws at its own INI call. An unrelated material's opaque draw must keep its coverage.
  if(expected){--expected;}
  return false;
 }
};
void insertSkinLayers(TintDraw& plan,std::vector<SkinLayerPass>& layers){
 if(layers.empty())return;
 std::vector<TintDraw::Pass> ordered;ordered.reserve(plan.draws.size()+layers.size());
 const size_t preDraws=plan.preDraws;
 size_t next=0;
 for(size_t i=0;i<=plan.draws.size();++i){
  while(next<layers.size()&&layers[next].index==i&&!layers[next].afterCaller){
   ordered.push_back(std::move(layers[next++].pass));
  }
  if(i==preDraws){
   if(plan.originalAfter){plan.originalAfter=ordered.size();}
   plan.preDraws=ordered.size();
  }
  while(next<layers.size()&&layers[next].index==i){ordered.push_back(std::move(layers[next++].pass));}
  if(i<plan.draws.size()){ordered.push_back(std::move(plan.draws[i]));}
 }
 plan.draws=std::move(ordered);
}
void recordSkinLayer(VkCommandBuffer command,const TintDraw::Pass& pass,VkPipeline original,
                     VkBuffer predicate,VkDeviceSize offset,LayerVotes* votes){
 const auto& layer=*pass.shader.transparency;
 auto call=*pass.layerCall;
 if(predicate)call.indirect={ms::vkcap::NativeIndirectDraw::Indirect,gpuHandle(predicate),offset,0,0,1,sizeof(SkinGateSlot)};
 *layer.requestRecorded=recordTransparencyGeometry(command,call,layer,votes);
 tintCmdBindPipeline.load()(command,VK_PIPELINE_BIND_POINT_GRAPHICS,original);
}
using RelatedSkinDraw=std::pair<std::pair<uint64_t,size_t>,ms::LogicDriver::RelatedDraw>;
ms::LogicDriver::LiveDraw skinLogicDraw(TintDevice& device,const SharedSkin& profile,ms::vkcap::SkinHit hit,
                                       VkCommandBuffer command,const TintCmd& bind,const SkinSource* source,unsigned vertexBindings,
                                       uint32_t firstInstance,uint32_t instanceCount,migoto::DrawUndo& undo,SkinLogic*& pendingLogic,
                                       std::optional<RelatedSkinDraw>& pendingRelated,AttachmentOperations& attachments,
                                       VertexSources& vertices,const std::optional<migoto::DrawArguments>& callerGeometry,
                                       bool deferredPose){
 const auto& match=profile.logicPasses[hit.slot];
 if(!match.pass)return {};
 const auto hash=hit.iniHash?hit.iniHash:match.alias;
 if(!hash)return {};
 auto& logic=skinLogicFor(device,profile);
 syncSkinLogic(logic,profile,hit.profile);
 pendingLogic=&logic;
 auto& driver=logic.driver;
 ms::LogicDriver::FrameScope pinnedFrame;
 if(profile.frameState&&!driver.pinFrame(*profile.frameState,undo,pinnedFrame))return {};
 auto report=[&](const auto& reasons){
  for(const auto& reason:reasons){
   if(logic.unsupportedCommands.size()<32&&logic.unsupportedCommands.insert(reason).second){
    T().noteTextureEvent("vulkan-ini-unsupported",T().skinMods[hit.profile]+"："+reason);
   }
  }
 };
 const auto in=gpuHandle(command);
 using ms::vkcap::ResourceKind;
 for(const auto& pass:profile.logic->passes){
  if(pass.name!="skin")continue;
  if(!source){driver.useRelated(pass.name,{});break;}
  const auto key=std::make_pair(source->revision,profile.animationFrame);
  auto cached=logic.skinPasses.find(key);
  if(cached==logic.skinPasses.end()){
   migoto::DrawInfo d;d.live=true;d.checks=pass.checks;d.call.emplace("vertex_count",float(source->vertices));
   const auto pos=source->restIdentity.hash;
   const auto blend=source->blendIdentity.hash;
   for(const auto& entry:pass.bindings){
    if(pos==entry.second||blend==entry.second){d.bindings.emplace(entry.first,migoto::Ref::game(entry.second));}
   }
   // Map the PC slot names to the corresponding real rest and weight streams of this confirmed IB draw.
   for(const auto& field:profile.logic->parts.at(match.pass->name)){
    if(field.pass!=pass.name||(field.name!="position"&&field.name!="blend"))continue;
    const auto alias=pass.bindings.find(field.slot);
    if(alias!=pass.bindings.end()){d.bindings.insert_or_assign(field.slot,migoto::Ref::game(alias->second));}
   }
   pendingRelated.emplace(key,driver.observe(d,&undo));
   if(!pendingRelated->second.unsupported.empty()){
    report(pendingRelated->second.unsupported);
    return {};
   }
   driver.useRelated(pass.name,pendingRelated->second);
  }else{driver.useRelated(pass.name,cached->second);}
  break;
 }
 migoto::DrawInfo draw;draw.live=true;draw.shaderRegex=bool(profile.effectLibraries);draw.packedMaterials=true;
 draw.checks=match.pass->checks;draw.vulkanMatch=match.gpu;
 draw.callerGeometry=callerGeometry;
 draw.shaderParams=bool(profile.shaderAssets);
 if(profile.shaderAssets){
  draw.skinShaderResources=[&profile](const auto& stack){
   return std::any_of(stack.begin(),stack.end(),[&](const auto& name){
    const auto shader=profile.modelShader(name);
    return shader&&(shader->vertex||shader->fragment);
   });
  };
 }
 describeRenderTarget(draw,device,bind,profile.shaderAssets&&profile.shaderAssets->computeImages);
 describeDrawBuffers(draw,device,bind,command,driver.core(),profile.shaderAssets?&profile.shaderAssets->buffers:nullptr);
 if(draw.shaderRegex){draw.shaderRegexOutline=texFxOutline(device,bind.pipeline);}
 draw.bindings.emplace("ib",migoto::Ref::game(*hash));
 for(uint32_t binding=0;binding<maxSkinVertexBindings;binding++){
  // The skin dispatch writes these two streams. An earlier upload no longer identifies their contents.
  if(source&&(binding==0||binding==2))continue;
  if(auto vb=T().boundResource(in,{ResourceKind::Vertex,0,binding})){
   draw.bindings.emplace("vb"+std::to_string(binding),migoto::Ref::game(*vb));
  }
 }
 const auto& core=driver.core();
 if(core.hasAutoVertexDraw||(core.publicScope&&core.publicScope->hasAutoVertexDraw)){
  vertices=vertexSources(command,device,bind);
  for(const auto& [key,vertex]:vertices){
   auto [binding,inserted]=draw.bindings.try_emplace(key,migoto::Ref::game(0));
   if(inserted){binding->second.hashKnown=false;}
   binding->second.resource=vertex.identity;
   binding->second.buffer=storeBufferRef(vertex.buffer);
  }
 }
 if(vertexBindings&2){
  for(const auto& field:profile.logic->parts.at(match.pass->name)){
   if(field.pass!=match.pass->name||field.name!="texcoord")continue;
   const auto alias=match.pass->bindings.find(field.slot);
   if(alias!=match.pass->bindings.end()){
    auto& ref=draw.bindings.try_emplace(field.slot,migoto::Ref::game(alias->second)).first->second;
    ref.hash=alias->second;ref.hashKnown=true;
   }
  }
 }
 draw.call={{"first_index",float(hit.first)},{"index_count",float(hit.count)},{"instance_count",float(instanceCount)},{"first_instance",float(firstInstance)}};
 if(source){draw.call.emplace("vertex_count",float(source->vertices));}
 RenderPerf::Scope timing(T().perf,RenderPerf::Ini);
 auto result=driver.drawLive(match.pass->name,draw,&undo);
 if(deferredPose&&!result.dispatches.empty()&&!gpuCmdDispatchIndirect.load()){
  T().noteSkinBranch(skinBranchBit(SkinBranch::Compute));return {};
 }
 for(const auto& name:result.shaderCalls){
  const auto shader=profile.modelShader(name);
  if(!shader||!shader->reason.empty()){
   report(std::array<std::string,1>{name+"："+(shader?shader->reason:"蒙皮绘制缺少 CustomShader 定义")});
   return {};
  }
 }
 if(auto failure=prepareAttachmentOperations(device,bind,result.clears,result.copies,result.pre,result.total,attachments,result.outputs,result.original,true);!failure.empty()){
  report(std::array<std::string,1>{std::move(failure)});
  return {};
 }
 report(result.unsupported);
 return result;
}
void captureShaderDraw(ShaderPipelines& shaders,VkPipeline pipeline,ms::vkcap::SkinHit hit){
 if(shaders.reportedDraws.size()>=ms::vkcap::Tracker::maxShaderDrawSamples||
    !shaders.reportedDraws.emplace(pipeline,hit.profile,hit.slot).second)return;
 ms::vkcap::ShaderDrawSample sample;
 sample.mod=T().skinMods[hit.profile];
 sample.draw=hit;
 const auto found=shaders.originals.find(pipeline);
 if(found!=shaders.originals.end()){
  const auto& recipe=*found->second;
  const auto& vertex=recipe.stages[0];
  const auto& fragment=recipe.stages[1];
  sample.vertexEntry=vertex.entry;
  sample.entry=fragment.entry;
  if(vertex.module){sample.vertex={vertex.module,&vertex.module->code};}
  if(fragment.module){sample.fragment={fragment.module,&fragment.module->code};}
  sample.colorFormats.assign(recipe.attachments.color.begin(),recipe.attachments.color.end());
  sample.subpass=recipe.state.subpass;
  if(recipe.layout){sample.setCount=recipe.layout->sets.size();}
 }
 T().noteShaderDraw(std::move(sample));
}
void reportSkinIni(SkinLogic* logic,unsigned profile,const std::string& reason){
 if(logic&&logic->unsupportedCommands.size()<32&&logic->unsupportedCommands.insert(reason).second){
  T().noteTextureEvent("vulkan-ini-unsupported",T().skinMods[profile]+"："+reason);
 }
}
TintDraw tintDraw(VkCommandBuffer c,unsigned part,ms::vkcap::SkinHit shared={},uint32_t firstInstance=0,const TextureDraw::Binding* overlay=nullptr,
                  uint32_t instanceCount=1,const std::optional<migoto::DrawArguments>& callerGeometry={},bool allowDeferred=true){
 using ms::vkcap::SkinMiss;
 using ms::vkcap::SkinPhase;
 TintDraw result;tintObserve([&](auto& s){auto i=s.commands.find(c);if(i==s.commands.end())return;auto& state=i->second.second;
  auto j=s.devices.find(i->second.first);if(j==s.devices.end())return;auto& d=j->second;
  if(T().hotReload&&d.upload.queued){synchronizeCatalog(d);}
  auto miss=[&](SkinMiss why){if(shared&&T().skinActive(shared.profile))T().noteSkinMiss(why);};
  auto* materials=boundTintSet(d,state);
  if(!shared&&!materials)return;
  const auto image=materials?d.images.find(materials->images[0].imageView):d.images.end();
  auto* view=image==d.images.end()?nullptr:&image->second;
  TintDraw plan;plan.layout=state.layout;plan.original=state.set;plan.originalPipeline=state.pipeline;
  if(overlay&&overlay->original!=plan.original){overlay=nullptr;}
  const auto originalMaterial=overlay?overlay->replacement:plan.original;
  auto material=[&](TintViews views){
   TintSamplers samplers{};
   uint32_t temporaryViews=0;
   bool merged=false;
   if(overlay){for(size_t k=0;k<views.size();k++){
    if(!views[k]&&overlay->views[k]){
     views[k]=overlay->views[k];samplers[k]=overlay->samplers[k];merged=true;
     temporaryViews|=overlay->temporaryViews&(1u<<k);
    }
   }}
   const auto buffers=overlay?overlay->buffers:TintBuffers{};
   merged|=std::any_of(buffers.begin(),buffers.end(),[](const auto& buffer){return bool(std::get<0>(buffer));});
   auto set=tintClone(i->second.first,d,*materials,view,0,views,samplers,&state,buffers,temporaryViews);
   if(set&&merged){plan.overlayUsed=true;}
   return set;
  };
  bool regexPlanned=false;
  SkinOutput* drawnPose=nullptr;
  auto publish=[&]{plan.attachments.pin(state);result=std::move(plan);};
  auto finish=[&]{
   if(!plan.deferredSkin.empty()&&(!callerGeometry||!prepareSkinGate(i->second.first,d,state,plan,*callerGeometry,shared.profile))){
    if(const auto effects=skinGateEffects(plan)){T().noteSkinBranch(effects);}
    else{T().noteSkinOrder(ms::vkcap::SkinOrder::Recording);}
    return false;
   }
   if(T().hotReload&&shared&&plan.bindings){
    state.pinCatalog(d.skinVersion);
    if(plan.newIndex){state.pinBuffer(plan.newIndex);}
    for(auto buffer:plan.newVertex){if(buffer){state.pinBuffer(buffer);}}
   }
   if(regexPlanned&&T().skinActive(shared.profile)){
    auto& reported=d.shaders.regexDrawReports;
    for(auto& pass:plan.draws){
     if(pass.shader.descriptor.replacement&&reported.size()<256){
      const auto key=std::make_tuple(pass.shader.pipeline,shared.profile,pass.range.start,pass.shader.channels);
      if(reported.find(key)==reported.end()){reported.insert(key);pass.shader.report=true;}
     }
    }
   }
   if(drawnPose&&plan.bindings&&!plan.gateBuffer){
    if(drawnPose->drawn){T().sharedPoseDraws.fetch_add(1,std::memory_order_relaxed);}
    drawnPose->drawn=true;
    if(T().inspectShaders){
     plan.skinUse={drawnPose->revision,skinKey(shared.profile)};
     plan.packedMesh=sharedSkins[shared.profile].mesh;
    }
   }
   publish();
   return true;
  };
  VkImageView preset{};
  if(shared){
   if((T().hotReload&&d.skinVersion!=T().skinVersion)||shared.profile>=sharedSkins.size()||shared.profile>=d.skin.profiles.size())return;
   if(d.oversizedSkins.count(shared.profile))return;
   auto& s=d.skin;
   const auto skinSource=[&](VkBuffer buffer)->const SkinSource*{
    if(auto current=state.skinSources.find(buffer);current!=state.skinSources.end())return &current->second;
    const auto submitted=s.seenOutputs.find(buffer);
    if(submitted!=s.seenOutputs.end()&&skinOriginLive(buffer,submitted->second))return &submitted->second;
    const auto origin=s.recordedOrigins.find(buffer);
    return origin!=s.recordedOrigins.end()?&origin->second:nullptr;
   };
   const auto validPose=[&](VkBuffer buffer,const SkinSource& source){
    const auto& identity=source.outputIdentity;
    return source.vertices&&(!T().hotReload||(identity.generation&&identity.revision&&
       T().skinProducer(gpuHandle(c),gpuHandle(buffer),identity.offset,identity.bytes,true)==identity));
   };
   const auto* frameSource=skinSource(state.vertex[0]);
   const auto choice=std::atomic_load(&T().skinChoices);
   auto pose=[&](VkBuffer buffer,unsigned profile,uint64_t revision)->VkBuffer{
    const auto key=std::make_pair(buffer,skinKey(profile));
    const auto recorded=state.sharedProduced.find(key);
    if(recorded!=state.sharedProduced.end()&&recorded->second.revision==revision&&recorded->second.coverage.covers(skinVertexDemand(s.profiles[profile],sharedSkins[profile],profile,choice,shared.slot)))return recorded->second.vertex;
    const auto output=s.sharedOutput.find(key);
    return !T().hotReload&&output!=s.sharedOutput.end()&&output->second.queued&&output->second.revision==revision?
           (output->second.nativeOutput?buffer:output->second.buffer.buffer):VkBuffer{};
   };
   if(frameSource&&frameSource->preparedCatalog==d.skinVersion&&!frameSource->preparedProfiles.empty()&&
      !pose(state.vertex[0],shared.profile,frameSource->revision)){
    const auto frames=T().recordingSkinFrames(gpuHandle(c));
    if(frames)for(auto prepared:frameSource->preparedProfiles){
     if(prepared>=sharedSkins.size()||prepared>=s.profiles.size()||!T().skinActive(prepared)||
        frames->resolve(prepared)!=frames->resolve(shared.profile)||
        !pose(state.vertex[0],prepared,frameSource->revision))continue;
     shared.profile=prepared;break;
    }
   }
   const auto& profile=sharedSkins[shared.profile];auto& buffers=s.profiles[shared.profile];
   if(profile.animated&&profile.logic&&T().skinActive(shared.profile)){
    auto& logic=skinLogicFor(d,profile);
    syncSkinLogic(logic,profile,shared.profile);
   }
   if(T().inspectShaders&&T().skinActive(shared.profile)){captureShaderDraw(d.shaders,state.pipeline,shared);}
   const bool live=liveLogic(profile)&&shared.slot<profile.logicPasses.size()&&profile.logicPasses[shared.slot].pass;
   if(profile.logic&&profile.logic->driven&&!live)return;
   if(!T().skinActive(shared.profile)&&profile.rigid)return;
   if(shared.slot>=profile.mesh->slots.size()||!state.index||(!state.vertex[0]&&!(live&&profile.rigid))){miss(SkinMiss::Resources);return;}
   auto layout=s.drawLayouts.find(state.pipeline);
   if(layout==s.drawLayouts.end()){
    miss(SkinMiss::Graphics);
    if(T().skinActive(shared.profile)&&s.layoutSamples.size()<256){
     auto& seen=s.layoutSamples[state.pipeline];
     if(seen.insert(shared.profile).second){
      const auto details=s.rejectedLayouts.find(state.pipeline);
      T().noteSkinLayout(shared.profile,reinterpret_cast<uintptr_t>(state.pipeline),
                        details==s.rejectedLayouts.end()?"未捕获管线声明":details->second.c_str());
     }
    }
    return;
   }
   auto& u=d.upload;auto family=d.families.find(state.pool);if(!u.queued||family==d.families.end()||family->second!=u.usedFamily){miss(SkinMiss::Resources);return;}
   plan.bindings=layout->second.bindings;
   const auto packedBindingsAvailable=[&]{
    if(state.vertexOffset[0])return false;
    for(unsigned z=0;z<state.vertex.size();z++)if((plan.bindings&(1u<<z))&&!state.vertex[z])return false;
    return true;
   };
   if((!live||!profile.rigid)&&!packedBindingsAvailable()){miss(SkinMiss::VertexBindings);return;}
   const SkinSource* source=nullptr;
   bool poseReady=true;
   if(profile.rigid){
    if(frameSource){miss(SkinMiss::Graphics);return;}
    plan.newVertex[0]=plan.newVertex[2]=buffers.input[Rest].buffer;
   }else{
    if(!frameSource||!skinOriginLive(state.vertex[0],*frameSource)){miss(SkinMiss::SkinOutput);return;}
    source=frameSource;
    if(!skinFits(profile,*source,shared.profile))return;
    learnSkinAssociation(s,*source,shared.profile);
    T().noteSkinTime(shared.profile,SkinPhase::Association);
    if(!T().skinActive(shared.profile))return;
    const bool canDefer=allowDeferred&&T().hotReload&&d.singleSkinQueue&&d.trackedBufferWriters&&callerGeometry&&gpuCmdDrawIndexedIndirect.load()&&
     state.level==VK_COMMAND_BUFFER_LEVEL_PRIMARY&&state.beginFlags==VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT&&
     !state.conditionalRendering&&!state.queryStateUnknown&&!state.openQueries&&!d.transformFeedback&&!overlay;
    const auto choosePose=[&](VkBuffer native,const SkinSource& origin)->VkBuffer{
     const auto key=SkinOutputKey{native,skinKey(shared.profile)};
     if(validPose(native,origin)){
      if(auto bound=pose(native,shared.profile,origin.revision)){
       if(auto output=s.sharedOutput.find(key);output!=s.sharedOutput.end()){
        output->second.used=u.clock;
        if(native==state.vertex[0]){drawnPose=&output->second;}
       }
       return bound;
      }
      return {};
     }
     if(!canDefer||!origin.restIdentity.generation||!origin.blendIdentity.generation)return {};
     const auto& identity=origin.outputIdentity;
     const ms::vkcap::ResourceBinding range{ms::vkcap::ResourceKind::Vertex,gpuHandle(native),identity.offset,identity.bytes,identity.generation};
     if(T().skinRecordedWrite(gpuHandle(c),range))return {};
     auto existing=s.sharedOutput.find(key);
     const bool nativeReuse=existing!=s.sharedOutput.end()&&existing->second.nativeOutput;
     const auto own=nativeReuse?nullptr:ensureSharedSkinOutput(i->second.first,d,key,profile.mesh->rest.size());
     const auto vertex=nativeReuse?native:own?own->buffer.buffer:VkBuffer{};
     if(!vertex)return {};
     if(own){own->used=u.clock;}
     plan.deferredSkin.push_back({key,vertex,range,origin.rest,origin.weights,origin.restIdentity,origin.blendIdentity,
                                 origin.vertices,origin.bones,skinVertexDemand(buffers,profile,shared.profile,choice,shared.slot)});
     return vertex;
    };
    plan.newVertex[0]=choosePose(state.vertex[0],*source);
    poseReady=bool(plan.newVertex[0]);
    plan.newVertex[2]=plan.newVertex[0];
    if(poseReady&&(plan.bindings&4)&&state.vertex[2]!=state.vertex[0]){
     const auto prior=skinSource(state.vertex[2]);
     if(!T().hotReload){
      const auto previous=s.sharedOutput.find({state.vertex[2],skinKey(shared.profile)});
      if(previous!=s.sharedOutput.end()&&previous->second.queued){
       previous->second.used=u.clock;plan.newVertex[2]=previous->second.nativeOutput?state.vertex[2]:previous->second.buffer.buffer;
      }
     }else{
      plan.newVertex[2]=!state.vertexOffset[2]&&prior&&skinOriginLive(state.vertex[2],*prior)?choosePose(state.vertex[2],*prior):VkBuffer{};
      poseReady=bool(plan.newVertex[2]);
     }
    }
    if(poseReady&&!plan.deferredSkin.empty()){
     plan.skinUse={source->revision,skinKey(shared.profile)};plan.packedMesh=profile.mesh;
    }
    if(poseReady&&plan.deferredSkin.empty()){T().noteSkinTime(shared.profile,SkinPhase::Pose);}
    if(!poseReady&&!plan.deferredSkin.empty()){T().noteSkinOrder(ms::vkcap::SkinOrder::Previous);return;}
   }
   ms::LogicDriver::LiveDraw selection;
   std::vector<SharedSkinDraw> liveRows;
   std::vector<size_t> repeatedRows;
   std::optional<migoto::DrawUndo> undo;
   SkinLogic* pendingLogic=nullptr;
   std::optional<RelatedSkinDraw> pendingRelated;
   VertexSources vertices;
   std::vector<SkinLayerPass> layers;
   std::vector<SkinLayerCoverage> texFxPlans;
   auto commitLogic=[&]{
    if(!pendingLogic)return;
    undo->commit();
    if(pendingRelated){
     auto& cache=pendingLogic->skinPasses;
     if(cache.size()>=64){cache.erase(cache.begin());}
     cache.emplace(pendingRelated->first,std::move(pendingRelated->second));
    }
    pendingLogic->save();
   };
   const auto effectImage=[&](bool flipped){
    return [&,flipped](unsigned slot,const std::string& ref)->std::optional<unsigned>{
      const auto at=profile.effectImages.find((slot==0?"69:":"70:")+ref+(flipped?":flip":""));
      return at==profile.effectImages.end()?std::nullopt:std::optional<unsigned>(at->second);
    };
   };
   auto shaderFor=[&](const migoto::ShaderRegexInputs& inputs,uint32_t drawCount,bool flipped,const std::vector<customShader::ShaderPtr>& states={},
                      const std::shared_ptr<const customShader::RenderTarget>& target={},VkDescriptorSet set={},bool packed=false){
    const auto resolve=[&](const auto& match){
     if(texFxPlans.empty())return TexFxLayerMatch{{},nullptr,!match.confirmMaterial};
     auto& candidate=texFxPlans.at(match.request);
     return TexFxLayerMatch{candidate.layer,candidate.layer?&candidate.recorded:nullptr,
                            candidate.allows(match.confirmMaterial,set,packed,flipped)};
    };
    return planTexFxDraw(i->second.first,d,state,inputs,T().skinMods[shared.profile],effectImage(flipped),flipped,
                         states,target,canPlanSkinLayers(plan,selection),drawCount,resolve);
   };
   const uint32_t callerCount=callerGeometry?callerGeometry->count:shared.count;
   std::vector<const SharedSkinDraw*> layerRows;
   CompositionToken fallbackGate;
   size_t standaloneLayers=0;
   bool packedLayers=false;
   if(live){
    selection=skinLogicDraw(d,profile,shared,c,state,source,plan.bindings,firstInstance,instanceCount,
                            undo.emplace(),pendingLogic,pendingRelated,plan.attachments,vertices,callerGeometry,!plan.deferredSkin.empty());
    plan.preDraws=selection.pre;
    if(selection.signature.empty())return;
    if(!plan.deferredSkin.empty()){
     auto effects=skinAttachmentEffects(plan.attachments,true);
     // An unchanged caller without a replacement stream never enters finish().
     if(selection.original&&!selection.total&&!plan.attachments.empty()){
      effects|=skinAttachmentEffects(plan.attachments)|skinBranchBit(SkinBranch::Output);
     }
     if(needsIndependentLayer(selection)&&!canPlanSkinLayers(plan,selection)&&!texFxOutline(d,state.pipeline)){effects|=skinBranchBit(SkinBranch::TexFx);}
     if(effects){T().noteSkinBranch(effects);return;}
    }
    if(!selection.original&&!selection.total){
     standaloneLayers=std::count_if(selection.texFxRequests.begin(),selection.texFxRequests.end(),
         [](const auto& request){return wantsTexFxLayers(request.issued.shaderRegex);});
    }
    if(!selection.texFxRequests.empty()&&canPlanSkinLayers(plan,selection)&&callerGeometry&&
       !texFxOutline(d,state.pipeline)){
     const auto& route=profile.logicPasses[shared.slot];
     layerRows.resize(selection.texFxRequests.size());
     for(size_t r=0;r<selection.texFxRequests.size();++r){
      const auto& request=selection.texFxRequests[r];
      if(request.packedSignature.empty()||!wantsTexFxLayers(request.issued.shaderRegex))continue;
      if(const auto row=route.convertedLayers.find(request.packedSignature);row!=route.convertedLayers.end()){
       layerRows[r]=&row->second;
      }else if(const auto legacy=route.transparencyRows.find(request.packedSignature);legacy!=route.transparencyRows.end()&&legacy->second){
       layerRows[r]=&profile.iniDraws[shared.slot][*legacy->second];
      }
      packedLayers|=bool(layerRows[r]);
     }
    }
    if(!selection.texFxRequests.empty()&&(!plan.attachments.empty()||!selection.dispatches.empty())){
     for(const auto& request:selection.texFxRequests){
      if(!request.pairedDraws){
       reportSkinIni(pendingLogic,shared.profile,request.issued.where+"：独立 TexFx 透明绘制无法与同一规则中的附件操作或 dispatch 一起执行");
      }
     }
    }
    if(selection.signature=="original"&&!selection.total&&layerRows.empty()){
     if(selection.callerEffect){
      plan.callerShader=shaderFor(selection.callerEffect,callerCount,false);
      if(!plan.callerShader.pipeline&&!plan.attachments.empty())return;
     }
     if(plan.callerShader.pipeline||!plan.attachments.empty()){plan.bindings=0;publish();}
     commitLogic();return;
    }
    if(selection.packed){
     const auto& route=profile.logicPasses[shared.slot];
     const auto& converted=profile.iniDraws[shared.slot];
     if(!selectPackedRows(route,selection,converted,liveRows)){
      liveRows.clear();
      const auto selected=route.rows.find(selection.signature);
      const std::vector<size_t>* legacy=nullptr;
      if(!route.resourceRowsOnly&&(selection.packed==1||profile.logic->ordered)){
       if(selected!=route.rows.end()&&selected->second&&selected->second->size()==selection.packed){legacy=&*selected->second;}
       else if(selected==route.rows.end()&&repeatedShaderRows(route,selection,repeatedRows)){legacy=&repeatedRows;}
      }
      if(!legacy){
       reportSkinIni(pendingLogic,shared.profile,"实时 INI 绘制的几何、索引范围或材质没有可验证的转换记录");
       miss(SkinMiss::Logic);return;
      }
      for(const auto index:*legacy){const auto& row=converted[index];liveRows.push_back({row.range,{},row.images,row.flippedUv});}
     }
    }
    const auto instanceEnd=uint64_t(firstInstance)+instanceCount;
    for(auto& instance:selection.instances){
     if(instance.procedural)continue;
     if(instance.fromCaller){instance.count=instanceCount;instance.first=firstInstance;}
     else if(instance.count&&(instance.first<firstInstance||uint64_t(instance.first)+instance.count>instanceEnd)){
      const std::string reason="INI 实例范围超出当前 Vulkan 蒙皮绘制的实例范围";
      if(pendingLogic->unsupportedCommands.size()<32&&pendingLogic->unsupportedCommands.insert(reason).second){
       T().noteTextureEvent("vulkan-ini-unsupported",T().skinMods[shared.profile]+"："+reason);
      }
      return;
     }
    }
    if(!selection.total&&layerRows.empty()){
     if(!selection.original&&poseReady&&selection.texFxRequests.empty()&&selection.dispatches.empty()){
      plan.skip=true;if(finish()){commitLogic();}
     }
     return;
    }
   }
   const bool needsPacked=!live||selection.packed||packedLayers;
   if(needsPacked&&!packedBindingsAvailable()){miss(SkinMiss::VertexBindings);return;}
   if(needsPacked&&!ensureSkinInputs(i->second.first,d,shared.profile)){miss(SkinMiss::Resources);return;}
   const auto at=d.textureSlots.find(state.pipeline);
   SkinTextureSlots bindings{~0u,~0u,~0u};
   if(at!=d.textureSlots.end())for(size_t role=0;role<bindings.size();role++){
    const auto& slot=at->second[role];
    if(slot&&slot->set==0){bindings[role]=slot->binding;}
   }
   if(needsPacked&&!poseReady){
    if(materials){
     bool usesTextures=false,ready=true;
     auto warm=[&](unsigned role,unsigned id){
      const auto binding=bindings[role];
      if(id==~0u||binding>=tintBindings||!(imageMask(*materials)&(1u<<binding)))return;
      usesTextures=true;
      if(!skinImage(u,id)){ready=false;}
     };
     if(profile.generic()){
      const auto& rows=profile.iniDraws[shared.slot];
      const auto& assignment=skinAssignment(buffers,profile,shared.profile,choice);
      for(const auto& current:live?liveRows:rows){
       if(!live&&(!current.range.count||!ms::drawn(current.when,assignment)))continue;
       for(unsigned role=0;role<bindings.size();role++){warm(role,current.images[role]);}
      }
     }else{warm(0,profile.images[shared.slot]);}
     for(const auto* layer:layerRows)if(layer){
      for(unsigned role=0;role<bindings.size();++role){warm(role,layer->images[role]);}
     }
     if(usesTextures&&ready){T().noteSkinTime(shared.profile,SkinPhase::Textures);}
    }
    miss(SkinMiss::Pose);return;
   }
   if(needsPacked&&(plan.bindings&2)){
    const auto& attributes=layout->second.attributes;
    if(!attributes.packed()&&!buffers.attributeBuffers.count(attributes)&&
       !geometryRoom(d,uint64_t(profile.mesh->vertices)*attributes.stride+65536)){miss(SkinMiss::Resources);return;}
    plan.newVertex[1]=skinAttributes(i->second.first,u,buffers,*profile.mesh,attributes);
    if(!plan.newVertex[1]){miss(SkinMiss::Resources);return;}
   }
   if(needsPacked){
    if(profile.rigid){plan.newVertex[0]=plan.newVertex[2]=buffers.input[Rest].buffer;}
    plan.oldIndex=state.index;plan.oldIndexOffset=state.indexOffset;plan.oldIndexType=state.indexType;
    plan.oldIndexSize=state.indexSize;plan.oldIndexRange=state.indexRange;
    plan.newIndex=buffers.input[Indices].buffer;plan.newIndexType=profile.mesh->indexBytes==4?VK_INDEX_TYPE_UINT32:VK_INDEX_TYPE_UINT16;
    plan.oldVertex=state.vertex;plan.oldOffsets=state.vertexOffset;
   }else{plan.bindings=0;}
   if(profile.generic()){
    const auto* assignment=live?nullptr:&skinAssignment(buffers,profile,shared.profile,choice);
    const auto& rows=profile.iniDraws[shared.slot];
    bool waitingImages=false,usesTextures=false;
    const auto rowMaterial=[&](const SharedSkinDraw& row,VkDescriptorSet& set){
     TintViews overrides{};unsigned textures=0;
     bool waiting=false;
     for(size_t role=0;role<bindings.size();role++){
      const auto binding=bindings[role],im=row.images[role];
      if(im==~0u||binding==~0u)continue;
      if(!materials||binding>=tintBindings||!(imageMask(*materials)&(1u<<binding))||overrides[binding]){
       miss(SkinMiss::Material);if(live)return false;
       continue;
      }
      const auto replacement=skinImage(u,im);
      if(!replacement){waiting=true;continue;}
      overrides[binding]=replacement;textures|=1u<<role;
     }
     if(waiting){waitingImages=true;return false;}
     if(textures){
      usesTextures=true;set=material(overrides);
      if(set){plan.textures|=textures;}else{miss(SkinMiss::Material);if(live)return false;}
     }
     if(!set&&overlay){plan.overlayUsed=true;}
     return true;
    };
    if(!layerRows.empty()){
     const ms::vkcap::RenderDraw caller{true,callerGeometry->count,callerGeometry->instances,callerGeometry->first,
                                       callerGeometry->firstInstance,callerGeometry->baseVertex};
     texFxPlans.resize(layerRows.size());
     for(size_t r=0;r<layerRows.size();++r){
      const auto& request=selection.texFxRequests[r];const auto& issued=request.issued;
      texFxPlans[r].expected=request.pairedDraws;
      if(!wantsTexFxLayers(issued.shaderRegex))continue;
      if(!issued.shaderStack.empty()){
       if(!request.pairedDraws){reportSkinIni(pendingLogic,shared.profile,issued.where+"：独立 TexFx 透明绘制无法替换当前 CustomShader 的图形阶段");}
       continue;
      }
      const auto* row=layerRows[r];
      std::optional<ms::vkcap::RenderDraw> call;
      if(row){call=packedTexFxRange(issued,row->range,caller);}
      else if(request.nativeGeometry){
       call=issued.automatic?replayNativeTexFxAuto(issued,caller,c,state):replayDraw(issued,caller,false);
      }
      if(!call||!call->indexed||!call->count||!call->instances){
       if(!request.pairedDraws){reportSkinIni(pendingLogic,shared.profile,issued.where+"：独立 TexFx 透明绘制缺少已转换的几何或材质范围");}
       continue;
      }
      VkDescriptorSet set{};
      if(row&&!rowMaterial(*row,set)){waitingImages=false;continue;}
      const bool flipped=row&&row->flippedUv;
      auto layer=planTexFxLayers(i->second.first,d,state,issued.shaderRegex,T().skinMods[shared.profile],effectImage(flipped),flipped,
                                 standaloneLayers?&fallbackGate:nullptr);
      if(!layer)continue;
      layer->requestRecorded=std::make_shared<bool>(false);
      TintDraw::Pass pass{};
      pass.instances.callerGeometry=!row;
      pass.material=set?set:originalMaterial;pass.layerCall=call;pass.shader.transparency=layer;
      texFxPlans[r]={std::move(layer),pass.material,request.pairedDraws,0,bool(row),flipped};
      layers.push_back({request.beforeDraw,r,request.afterCaller,std::move(pass)});
     }
    }
    if(live){
     if(selection.original){
      plan.originalAfter=selection.pre;
      if(selection.callerEffect){
       plan.callerShader=shaderFor(selection.callerEffect,callerCount,false);
       if(!plan.callerShader.pipeline&&!plan.attachments.empty())return;
      }
     }
    }else if(!ms::drawn(profile.replaceWhen,*assignment))return;
    const SharedSkinDraw callerGeometry{};
    const auto image=[&](const std::string& name)->std::optional<unsigned>{
     const auto it=profile.shaderImages.find(name);
     return it==profile.shaderImages.end()?std::nullopt:std::optional<unsigned>(it->second);
    };
    for(size_t drawIndex=0,packedIndex=0;drawIndex<(live?selection.total:rows.size());drawIndex++){
     if(!selection.dispatches.empty()){
      const auto compute=selection.dispatches.find(drawIndex);
      if(compute!=selection.dispatches.end()){
       const auto& issued=compute->second;
       std::string reason;
       if(!profile.shaderAssets){
        reportSkinIni(pendingLogic,shared.profile,issued.where+"：缺少 Compute Shader 资源");return;
       }
       auto dispatch=planComputeDispatch(i->second.first,d,state,*profile.shaderAssets,
        [&](const auto& name){return profile.modelShader(name);},image,issued,plan.attachments,
        drawIndex,selection.pre,plan.restoreCompute,reason);
       if(!dispatch){reportSkinIni(pendingLogic,shared.profile,issued.where+"："+reason);return;}
       state.pinPipeline(dispatch->pipeline);state.attachmentPins.insert(dispatch->scope.resume);
       plan.draws.emplace_back().dispatch=std::make_unique<TextureExecution::Dispatch>(std::move(*dispatch));
       continue;
      }
     }
     auto instance=live?selection.instances[drawIndex]:ms::LogicDriver::IndexedInstances{instanceCount,firstInstance,true};
     const auto& row=instance.packedGeometry()?(live?liveRows[packedIndex++]:rows[drawIndex]):callerGeometry;
     if(!live&&(!row.range.count||!ms::drawn(row.when,*assignment)))continue;
     VkDescriptorSet set{};
     if(!rowMaterial(row,set)){if(waitingImages)continue;return;}
     RegexDraw shader;
     ShaderViewports viewports;
     TextureDraw resources;
     std::optional<AttachmentTransferScope> parameterScope;
     std::set<std::string> consumed;
     const auto snapshot=selection.shaderResources.find(drawIndex);
     const bool automaticVertices=snapshot!=selection.shaderResources.end()&&snapshot->second.issued.autoVertices();
     std::vector<customShader::ShaderPtr> states;
     VkShaderStageFlags disabled=0;
     bool replacesShader=false;
     if(!selection.shaderStacks.empty()){
      for(const auto& name:selection.shaderStacks[drawIndex]){
       const auto entry=profile.modelShader(name);
       disabled|=entry->disabledStages;
       if(entry->vertex){disabled&=~VK_SHADER_STAGE_VERTEX_BIT;}
       if(entry->fragment){disabled&=~VK_SHADER_STAGE_FRAGMENT_BIT;}
       replacesShader|=!customShader::regexStageCandidate(*entry);
       if(changesGraphicsPipeline(*entry)){states.push_back(entry);}
      }
     }
     if(disabled&(VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT)){
      reportSkinIni(pendingLogic,shared.profile,"图形 CustomShader 显式禁用 VS 或 PS");
      return;
     }
     const bool vertexless=instance.procedural&&!selection.shaderStacks.empty()&&
      hasProceduralVertexStage(selection.shaderStacks[drawIndex],[&profile](const auto& name){return profile.modelShader(name);});
     if(instance.procedural&&(!gpuCmdDraw.load()||(!automaticVertices&&!vertexless))){
      reportSkinIni(pendingLogic,shared.profile,"蒙皮规则的非索引绘制需要不读取顶点属性的 CustomShader VS");
      return;
     }
     std::vector<TextureDraw::VertexBinding> autoBindings;
     if(automaticVertices){
      const auto& issued=snapshot->second.issued;
      std::string reason;
      const auto replay=planAutomaticVertices(issued.bindings,vertices,profile.shaderAssets.get(),vertexless,d,state,autoBindings,reason);
      if(!replay){reportSkinIni(pendingLogic,shared.profile,issued.where+"："+reason);return;}
      instance.procedural->count=replay->count;
      if(!replay->count){plan.draws.emplace_back().instances=instance;continue;}
     }
     const auto target=plan.attachments.independentDraws.empty()?nullptr:plan.attachments.independentDraws.at(drawIndex);
     if(!replacesShader&&drawIndex<selection.effects.size()&&selection.effects[drawIndex]){
      const uint32_t count=instance.callerGeometry?callerCount:instance.procedural?instance.procedural->count:row.range.count;
      shader=shaderFor(selection.effects[drawIndex],count,row.flippedUv,states,target,set?set:originalMaterial,instance.packedGeometry());
      if(!shader.pipeline&&!plan.attachments.empty())return;
      regexPlanned|=bool(shader.pipeline);
     }
     if(!shader.pipeline&&(target||!states.empty())){
      ShaderPipelines::Cached* cached=nullptr;
      std::string reason;
      shader.pipeline=queueShaderPipeline(d,state.pipeline,std::move(states),reason,cached,target);
      if(!shader.pipeline){reportSkinIni(pendingLogic,shared.profile,reason);return;}
      if(!cached->variant.extra.empty()){
       if(snapshot==selection.shaderResources.end()||!profile.shaderAssets){
        reportSkinIni(pendingLogic,shared.profile,"蒙皮 CustomShader 的独立图形资源缺少 INI 快照");return;
       }
       auto& issued=snapshot->second.issued;
       if(!bindGraphicsResources(i->second.first,d,state,*profile.shaderAssets,image,*cached,issued.bindings,resources,issued,consumed,reason,
                                 !plan.deferredSkin.empty())){
        reportSkinIni(pendingLogic,shared.profile,reason);return;
       }
       shader.descriptor=resources.bindings.front();
       if(resources.parameters||resources.writesStorage){
        auto& scope=parameterScope.emplace();
        if(const auto* failure=transferScopeAtDraw(d,state,plan.attachments,drawIndex,selection.pre,scope)){
         reportSkinIni(pendingLogic,shared.profile,failure);return;
        }
        state.attachmentPins.insert(scope.resume);
       }
      }
      if(const auto* error=viewports.prepare(cached->variant,state.recordedViewports,
          snapshot==selection.shaderResources.end()?std::nullopt:snapshot->second.issued.viewport)){
       reportSkinIni(pendingLogic,shared.profile,error);return;
      }
      state.pinPipeline(shader.pipeline);
     }
     if(snapshot!=selection.shaderResources.end()){
      for(const auto& slot:snapshot->second.deferredSlots)if(!consumed.count(slot)){
       reportSkinIni(pendingLogic,shared.profile,"CustomShader 未使用 INI 图形槽 "+slot);return;
      }
     }
     if(snapshot!=selection.shaderResources.end()&&snapshot->second.issued.viewport&&viewports.original.empty()){
      reportSkinIni(pendingLogic,shared.profile,"set_viewport 缺少可恢复的动态视口");return;
     }
     plan.draws.push_back({row.range,set?set:originalMaterial,shader,instance,std::move(viewports),
                           std::move(resources.parameters),std::move(parameterScope)});
     plan.draws.back().vertices=std::move(autoBindings);
     plan.draws.back().writesStorage=resources.writesStorage;
    }
    if(waitingImages){miss(SkinMiss::Resources);return;}
    if(usesTextures){T().noteSkinTime(shared.profile,SkinPhase::Textures);}
    layers.erase(std::remove_if(layers.begin(),layers.end(),[&](const auto& layer){
     const auto& candidate=texFxPlans[layer.request];return candidate.expected!=candidate.recorded;
    }),layers.end());
    if(standaloneLayers){
     std::vector<const TransparencyDraw*> coverage;
     for(const auto& layer:layers){coverage.push_back(layer.pass.shader.transparency.get());}
     plan.callerShader=planTexFxCallerFallback(i->second.first,d,state,coverage,standaloneLayers,fallbackGate);
     if(!plan.callerShader.pipeline){
      reportSkinIni(pendingLogic,shared.profile,selection.texFxRequests.front().issued.where+"：独立 TexFx 层或原绘制保护尚未就绪");
      return;
     }
     plan.originalAfter=selection.pre;
    }
    insertSkinLayers(plan,layers);
    if(plan.draws.empty()){
     if(!selection.original&&poseReady&&selection.texFxRequests.empty()&&selection.dispatches.empty()){
      plan.skip=true;if(finish()){commitLogic();}
     }
     else if(plan.callerShader.pipeline){plan.bindings=0;publish();commitLogic();}
     return;
    }
    plan.replacement=plan.draws.front().material;
    if(finish()){commitLogic();}
    return;
   }
   plan.slot=profile.mesh->slots[shared.slot];
   if(!plan.slot.count){plan.skip=true;finish();return;}
   const auto tex=profile.images[shared.slot],binding=bindings[0];
   if(tex!=~0u&&binding!=~0u){
    if(!materials||binding>=tintBindings||!(imageMask(*materials)&(1u<<binding)))miss(SkinMiss::Material);
    else{
     const auto replacement=skinImage(u,tex);
     if(!replacement){miss(SkinMiss::Resources);return;}
     TintViews views{};views[binding]=replacement;
     T().noteSkinTime(shared.profile,SkinPhase::Textures);plan.replacement=material(views);
     if(!plan.replacement)miss(SkinMiss::Material);
    }
   }
  }else if(!T().paimonTextureMod.empty()){
   const auto& u=d.upload;auto family=d.families.find(state.pool);
   if(!u.queued||family==d.families.end()||family->second!=u.usedFamily)return;
   preset=u.images[part].view;if(!preset)return;
  }
  if(T().skinnedModel&&!shared){
   const auto& s=d.skin;auto layout=s.graphics.find(state.pipeline);
   if(layout==s.graphics.end()||!s.ready||!state.index||state.indexOffset||state.indexType!=VK_INDEX_TYPE_UINT16)return;
   plan.bindings=(1u<<layout->second)-1;
   for(unsigned n=0;n<layout->second;n++)if(!state.vertex[n]||state.vertexOffset[n])return;
   auto current=s.output.find(state.vertex[0]);if(current==s.output.end()||(!current->second.queued&&!state.skinProduced.count(state.vertex[0])))return;
   plan.oldVertex=state.vertex;plan.oldOffsets=state.vertexOffset;plan.oldIndex=state.index;plan.newIndex=s.input[Indices].buffer;
   plan.oldIndexSize=state.indexSize;plan.oldIndexRange=state.indexRange;
   plan.newVertex={current->second.buffer.buffer,s.input[Attributes].buffer,current->second.buffer.buffer};
   if(plan.bindings&4){auto previous=s.output.find(state.vertex[2]);if(previous!=s.output.end()&&previous->second.queued)plan.newVertex[2]=previous->second.buffer.buffer;}
   plan.slot=paimonSkin.slots[part];
  }
  TintViews views{};views[0]=preset;
  if(preset&&materials)plan.replacement=tintClone(i->second.first,d,*materials,view,part,views,{},&state);
  else if(!shared&&materials&&view)plan.replacement=tintClone(i->second.first,d,*materials,view,part,views,{},&state);
  if(shared&&!plan.replacement){plan.replacement=originalMaterial;plan.overlayUsed=bool(overlay);}
  finish();
 });return result;
}
#endif

VkResult onCreateBuffer(void* d,const VkBufferCreateInfo* info,const void* a,uint64_t* out){
 const auto r=createBuffer.load()(d,info,a,out);
 if(r==0&&info&&out)T().created(*out,info->size,info->usage,!info->pNext&&!info->flags&&!info->sharingMode);
 return r;
}
void onDestroyBuffer(void* d,uint64_t b,const void* a){T().destroyed(b);
#ifdef GIBOX_VK_TINT
 if(T().skinnedModel||T().renderTextures)skinForgetBuffer(static_cast<VkDevice>(d),reinterpret_cast<VkBuffer>(b));
#endif
 destroyBuffer.load()(d,b,a);
}
VkResult onBindBufferMemory(void* d,uint64_t b,uint64_t m,uint64_t o){VkResult r=bindBufferMemory.load()(d,b,m,o);if(r==0)T().bound(b,m,o);return r;}
VkResult bound2(VkResult r,uint32_t n,const VkBindBufferMemoryInfo* p){if(r==0&&p)for(uint32_t i=0;i<n;i++)T().bound(p[i].buffer,p[i].memory,p[i].memoryOffset);return r;}
VkResult onBindBufferMemory2(void* d,uint32_t n,const VkBindBufferMemoryInfo* p){return bound2(bindBufferMemory2.load()(d,n,p),n,p);}
VkResult onBindBufferMemory2KHR(void* d,uint32_t n,const VkBindBufferMemoryInfo* p){return bound2(bindBufferMemory2KHR.load()(d,n,p),n,p);}
VkResult onMapMemory(void* d,uint64_t m,uint64_t o,uint64_t size,uint32_t flags,void** pp){VkResult r=mapMemory.load()(d,m,o,size,flags,pp);if(r==0&&pp&&*pp)T().mapped(m,o,size,*pp);return r;}
void onUnmapMemory(void* d,uint64_t m){T().unmapped(m);unmapMemory.load()(d,m);}
void onFreeMemory(void* d,uint64_t m,const void* a){T().freedMemory(m);freeMemory.load()(d,m,a);}
void onCmdCopyBuffer(void* c,uint64_t src,uint64_t dst,uint32_t n,const ms::vkcap::Copy* r){if(r)T().copied(src,dst,r,n,reinterpret_cast<uintptr_t>(c));cmdCopyBuffer.load()(c,src,dst,n,r);}
void onCmdBindIndexBuffer(void* c,uint64_t b,uint64_t o,int32_t type){T().indexBound(b,o,reinterpret_cast<uintptr_t>(c),type);
#ifdef GIBOX_VK_TINT
 if(T().skinnedModel||T().allSkins||T().renderTextures)skinBoundIndex(static_cast<VkCommandBuffer>(c),reinterpret_cast<VkBuffer>(b),o,VkIndexType(type));
#endif
 cmdBindIndexBuffer.load()(c,b,o,type);
}
VkResult onBeginCommandBuffer(void* c,const void* info){
 auto result=beginCommandBuffer.load()(c,info);
 if(result==0){T().beginCommands(reinterpret_cast<uintptr_t>(c));
#ifdef GIBOX_VK_TINT
  if(T().tintHooks){tintBegin(static_cast<VkCommandBuffer>(c),info?static_cast<const VkCommandBufferBeginInfo*>(info)->flags:0);}
#endif
 }
 return result;
}
void onCmdDrawIndexed(void* c,uint32_t count,uint32_t instances,uint32_t first,int32_t baseVertex,uint32_t firstInstance){
 std::shared_lock<std::shared_mutex> catalog(T().registryMutex);
 [[maybe_unused]] int part=-1;[[maybe_unused]] ms::vkcap::SkinHit shared;
 ms::vkcap::RenderDraw render{true,count,instances,first,firstInstance,baseVertex};
 bool collectIndices=T().renderTextures;
#ifdef GIBOX_VK_TINT
 collectIndices|=publicObservers&&T().publicEnabled&&publicObservers->observesResources();
#endif
 try{part=T().drawIndexed(reinterpret_cast<uintptr_t>(c),count,instances,first,baseVertex,firstInstance,&shared,collectIndices?&render.indices:nullptr);}catch(...){}
 auto draw=cmdDrawIndexed.load();
#ifdef GIBOX_VK_TINT
 const auto command=static_cast<VkCommandBuffer>(c);
 DeferredNativeCall scene{command};
 if(T().inspectShaders&&T().evidenceActive()){captureNativeEvidence(command,render);}
 PublicPass observation(command,false);observation.draw(render);
 const auto texture=T().renderTextures?planTextureDraw(command,render):std::nullopt;
 if(texture&&texture->passthrough){observation.emitted();scene.native(render);draw(c,count,instances,first,baseVertex,firstInstance);return;}
 if(texture&&(texture->skip||!texture->vertices.empty()||texture->index||texture->attachments.changesOutputs)){
  if(!texture->skip||texture->callerFallback)observation.emitted();
  executeTextureDraw(command,render,*texture);return;
 }
 if(texture){recordTexturePasses(command,texture->before,texture->attachments.before,texture->restoreCompute);}
 struct AfterDraw {
  VkCommandBuffer command;
  const TextureExecution* texture;
  ~AfterDraw(){if(texture){recordTexturePasses(command,texture->after,texture->attachments.after,texture->restoreCompute);}}
 } after{command,texture?&*texture:nullptr};
 const auto* overlay=!texture||texture->bindings.empty()||texture->bindings.front().index?nullptr:&texture->bindings.front();
 if(shared&&T().skinActive(shared.profile)){T().noteSkinTime(shared.profile,ms::vkcap::SkinPhase::Index);}
 if((part>=0||shared)&&T().tintHooks){
  auto plan=tintDraw(command,shared?shared.slot:unsigned(part),shared,firstInstance,overlay,instances,
                     migoto::DrawArguments{true,count,instances,first,firstInstance,baseVertex},!texture);
  const bool active=shared?T().skinActive(shared.profile):T().tintOn.load(std::memory_order_relaxed);
  if(plan.skip&&plan.gateBuffer){
   gpuCmdDrawIndexedIndirect.load()(command,plan.gateBuffer,plan.gateOffset,1,sizeof(VkDrawIndexedIndirectCommand));
   size_t before=0,post=0;
   recordAttachmentOperations(command,plan.attachments.before,before,0);
   recordAttachmentOperations(command,plan.attachments.after,post,0);
   return;
  }
  if(active&&plan.skip){
   size_t before=0,post=0;
   recordAttachmentOperations(command,plan.attachments.before,before,0);
   recordAttachmentOperations(command,plan.attachments.after,post,0);
   T().sharedDraws.fetch_add(1,std::memory_order_relaxed);T().profileDraws[shared.profile].fetch_add(1,std::memory_order_relaxed);return;
  }
  if((active||plan.gateBuffer)&&(plan.callerShader.pipeline||plan.replacement||!plan.attachments.empty()||
             (shared&&((plan.bindings&&plan.slot.count)||!plan.draws.empty())))){
   VkDeviceSize indirectOffset=plan.gateOffset;
   if(plan.gateBuffer){
    gpuCmdDrawIndexedIndirect.load()(command,plan.gateBuffer,indirectOffset,1,sizeof(VkDrawIndexedIndirectCommand));
    indirectOffset+=sizeof(VkDrawIndexedIndirectCommand);
   }
   if(texture){bindTextureDraw(command,*texture,true,1,false);}
   auto bind=tintCmdBindDescriptorSets.load();auto current=plan.original;
   auto bindMaterial=[&](VkDescriptorSet set){
    if(set&&set!=current){bind(command,VK_PIPELINE_BIND_POINT_GRAPHICS,plan.layout,0,1,&set,0,nullptr);current=set;}
   };
   auto drawWithShader=[&](const RegexDraw& shader,const ms::vkcap::RenderDraw& requested){
    ms::vkcap::RenderDraw guarded;
    if(plan.gateBuffer){
     using Indirect=ms::vkcap::NativeIndirectDraw;
     guarded.indexed=requested.indexed;
     guarded.indirect={Indirect::Indirect,gpuHandle(plan.gateBuffer),indirectOffset,0,0,1,sizeof(VkDrawIndexedIndirectCommand)};
     indirectOffset+=sizeof(VkDrawIndexedIndirectCommand);
    }
    const auto& call=plan.gateBuffer?guarded:requested;
    if(shader.transparency){recordTexFxDraw(command,call,*shader.transparency,[]{});}
    else if(shader.pipeline){recordRegexDraw(command,call,shader);}
    else{recordRenderDraw(command,call);}
    if(shader.pipeline){tintCmdBindPipeline.load()(command,VK_PIPELINE_BIND_POINT_GRAPHICS,plan.originalPipeline);}
   };
   size_t beforeClear=0,afterClear=0;
   if(plan.bindings||!plan.draws.empty()){
    if(!plan.originalAfter||*plan.originalAfter>0){bindMaterial(plan.replacement);}
    constexpr std::array<VkDeviceSize,maxSkinVertexBindings> zero{};
    auto vb=upCmdBindVertexBuffers.load();auto ib=cmdBindIndexBuffer.load();
    auto bindVertices=[&](const auto& buffers,const auto& offsets){
     for(unsigned first=0;first<buffers.size();){
      if(!(plan.bindings&(1u<<first))){++first;continue;}
      unsigned end=first+1;
      while(end<buffers.size()&&(plan.bindings&(1u<<end)))++end;
      vb(command,first,end-first,buffers.data()+first,offsets.data()+first);first=end;
     }
    };
    bool replaced=false;
    auto bindGeometry=[&](bool mod){
     if(mod==replaced)return;
     replaced=mod;
     if(mod){bindVertices(plan.newVertex,zero);ib(c,reinterpret_cast<uintptr_t>(plan.newIndex),0,plan.newIndexType);}
     else{restoreIndexBuffer(command,plan.oldIndex,plan.oldIndexOffset,plan.oldIndexType,plan.oldIndexSize,plan.oldIndexRange);
          bindVertices(plan.oldVertex,plan.oldOffsets);}
    };
    auto original=[&]{bindGeometry(false);bindMaterial(overlay?overlay->replacement:plan.original);drawWithShader(plan.callerShader,render);};
    if(plan.draws.empty()){
     bindGeometry(true);bindMaterial(plan.replacement);
     drawWithShader({}, {true,plan.slot.count,instances,plan.slot.start,firstInstance,0});
    }else{
     for(size_t i=0;i<plan.draws.size();i++){
      if(i<=plan.preDraws){recordAttachmentOperations(command,plan.attachments.before,beforeClear,i);}
      if(plan.originalAfter==i){original();}
      if(i>=plan.preDraws){recordAttachmentOperations(command,plan.attachments.after,afterClear,i-plan.preDraws);}
      const auto& pass=plan.draws[i];
      if(pass.dispatch){
       if(plan.gateBuffer&&!pass.dispatch->argumentKernel){
        pass.dispatch->indirect=IndirectCommand{plan.gateBuffer,indirectOffset};
        indirectOffset+=sizeof(SkinGateSlot);
       }
       recordComputeDispatch(command,*pass.dispatch,plan.restoreCompute.value());
       continue;
      }
      if(pass.layerCall){
       bindGeometry(pass.instances.packedGeometry());bindMaterial(pass.material);
       recordSkinLayer(command,pass,plan.originalPipeline,plan.gateBuffer,indirectOffset,plan.layerVotes.get());
       if(plan.gateBuffer)indirectOffset+=sizeof(SkinGateSlot);
       continue;
      }
      if(pass.instances.procedural&&!pass.instances.procedural->count)continue;
      if(pass.parameterScope){
       gpuCmdEndRenderPass.load()(command);
       if(pass.parameters)pass.parameters->record(command);
       if(pass.writesStorage)graphicsStorageBarrier(command);
       pass.parameterScope->restore(command);
      }
      bindGeometry(pass.instances.packedGeometry());bindMaterial(pass.material);
      bindVertexOverrides(command,pass.vertices,true);
      pass.viewports.apply(command,true);
      if(const auto& proc=pass.instances.procedural){
       drawWithShader(pass.shader,{false,proc->count,proc->instances,proc->first,proc->firstInstance,0});
      }else if(pass.instances.callerGeometry){drawWithShader(pass.shader,render);}
      else{drawWithShader(pass.shader,{true,pass.range.count,pass.instances.count,pass.range.start,pass.instances.first,0});}
      pass.viewports.apply(command,false);
      bindVertexOverrides(command,pass.vertices,false);
      if(pass.writesStorage)finishStorageDraw(command,*pass.parameterScope);
      if(pass.shader.report){
       T().noteTextureEvent("vulkan-shader-regex-draw",T().skinMods[shared.profile]+
                            (pass.shader.hdr?" HDR 自发光":" G-buffer 效果")+"已记录绘制命令，原版槽 "+
                            std::to_string(shared.slot)+(pass.instances.callerGeometry?"，原版索引起点 ":"，MOD 索引起点 ")+
                            std::to_string(pass.instances.callerGeometry?first:pass.range.start)+
                            "，索引数 "+std::to_string(pass.instances.callerGeometry?count:pass.range.count)+
                            "，启用 G="+std::to_string(bool(pass.shader.channels&customShader::regex::emissiveChannel))+
                            " B="+std::to_string(bool(pass.shader.channels&customShader::regex::bloomChannel))+
                            " HSV="+std::to_string(bool(pass.shader.channels&customShader::regex::hsvChannel))+
                            " R="+std::to_string(bool(pass.shader.channels&customShader::regex::cutoutChannel)));
      }
     }
     if(plan.draws.size()==plan.preDraws){recordAttachmentOperations(command,plan.attachments.before,beforeClear,plan.preDraws);}
     if(plan.originalAfter==plan.draws.size()){original();}
     recordAttachmentOperations(command,plan.attachments.after,afterClear,plan.draws.size()-plan.preDraws);
    }
    bindGeometry(false);
   }else{
    recordAttachmentOperations(command,plan.attachments.before,beforeClear,0);
    bindMaterial(plan.replacement?plan.replacement:overlay?overlay->replacement:plan.original);
    drawWithShader(plan.callerShader,render);
    recordAttachmentOperations(command,plan.attachments.after,afterClear,0);
   }
   bindMaterial(plan.original);
   if(texture){
    bindTextureDraw(command,*texture,false,1);
    if(plan.overlayUsed||std::any_of(texture->bindings.begin(),texture->bindings.end(),[](const auto& b){return b.index>0;})){
     noteTextureDraw(command,*texture,plan.overlayUsed?0:1);
    }
   }
   if(shared&&!plan.gateBuffer){T().noteSkinTime(shared.profile,ms::vkcap::SkinPhase::FirstDraw);T().sharedDraws.fetch_add(1,std::memory_order_relaxed);T().profileDraws[shared.profile].fetch_add(1,std::memory_order_relaxed);
    if(plan.packedMesh){notePackedSkinUse(command,plan);}
    if(plan.textures&2)T().lightMapDraws.fetch_add(1,std::memory_order_relaxed);
    if(plan.textures&4)T().normalMapDraws.fetch_add(1,std::memory_order_relaxed);}
   else if(!shared){T().tintDraws[part].fetch_add(1,std::memory_order_relaxed);}
   return;}
  if(shared){if(active)T().sharedMisses.fetch_add(1,std::memory_order_relaxed);}else T().tintMisses[part].fetch_add(1,std::memory_order_relaxed);
 }
 observation.emitted();
 if(texture&&(texture->pipeline||!texture->bindings.empty())){recordTexturePass(command,render,*texture);return;}
 if(!texture){scene.native(render);}
#endif
 draw(c,count,instances,first,baseVertex,firstInstance);
}

// Each wrapper calls the loader's exported function of the same name (its trampoline), which dispatches through the
// handle's own table: right for any device the game makes, a probe device included. A name the loader does not export
// (vkBindBufferMemory2KHR on some loaders) is handed back unwrapped and counted.
template<class F>PFN wrap(std::atomic<F>& slot,PFN real,F replacement){if(!slot.load()){T().resolvedName(false);return real;}T().resolvedName(true);return reinterpret_cast<PFN>(replacement);}
PFN wrapped(const char* name,PFN real){if(!real||!name||!T().enabled)return real;std::string n=name;
 if(n=="vkCreateBuffer")return wrap(createBuffer,real,&onCreateBuffer);
 if(n=="vkDestroyBuffer")return wrap(destroyBuffer,real,&onDestroyBuffer);
 if(n=="vkBindBufferMemory")return wrap(bindBufferMemory,real,&onBindBufferMemory);
 if(n=="vkBindBufferMemory2")return wrap(bindBufferMemory2,real,&onBindBufferMemory2);
 if(n=="vkBindBufferMemory2KHR")return wrap(bindBufferMemory2KHR,real,&onBindBufferMemory2KHR);
 if(n=="vkMapMemory")return wrap(mapMemory,real,&onMapMemory);
 if(n=="vkUnmapMemory")return wrap(unmapMemory,real,&onUnmapMemory);
 if(n=="vkFreeMemory")return wrap(freeMemory,real,&onFreeMemory);
 if(n=="vkCmdCopyBuffer")return wrap(cmdCopyBuffer,real,&onCmdCopyBuffer);
 if(n=="vkCmdBindIndexBuffer")return wrap(cmdBindIndexBuffer,real,&onCmdBindIndexBuffer);
 if(T().probing()){
  if(n=="vkBeginCommandBuffer")return wrap(beginCommandBuffer,real,&onBeginCommandBuffer);
  if(n=="vkCmdDrawIndexed")return wrap(cmdDrawIndexed,real,&onCmdDrawIndexed);
 }
#ifdef GIBOX_VK_TINT
 if(T().renderTextures||T().allSkins){
  if(n=="vkEndCommandBuffer")return wrap(upEndCommandBuffer,real,&tintOnEndCommandBuffer);
  if(n=="vkCmdSetFragmentShadingRateKHR")return sceneFragmentRateHook(real);
  if(n=="vkCmdSetScissorWithCount")return wrap(gpuCmdSetScissorWithCount,real,&resourceOnCmdSetScissorWithCount);
  if(n=="vkCmdSetScissorWithCountEXT")return wrap(gpuCmdSetScissorWithCountEXT,real,&resourceOnCmdSetScissorWithCountEXT);
#define SHADER_WRAP(F) if(n=="vk" #F)return wrap(gpu##F,real,&resourceOn##F);
  SHADER_PASS_HOOKS(SHADER_WRAP)
  ATTACHMENT_HOOKS(SHADER_WRAP)
#undef SHADER_WRAP
 }
 if(T().renderTextures&&n=="vkCmdBindIndexBuffer2")return wrap(gpuCmdBindIndexBuffer2,real,&resourceOnCmdBindIndexRange<gpuCmdBindIndexBuffer2>);
 if(T().renderTextures&&n=="vkCmdBindIndexBuffer2KHR")return wrap(gpuCmdBindIndexBuffer2KHR,real,&resourceOnCmdBindIndexRange<gpuCmdBindIndexBuffer2KHR>);
 if((T().allSkins||T().renderTextures)&&n=="vkQueuePresentKHR")return wrap(logicQueuePresent,real,&logicOnQueuePresent);
#define RESOURCE_WRAP(F) if(n=="vk" #F)return wrap(gpu##F,real,&resourceOn##F);
 if(T().renderTextures||T().allSkins){RESOURCE_WRAP(CmdDraw)}
 if(T().renderTextures){RESOURCE_WRAP(QueueSubmit2) RESOURCE_WRAP(QueueSubmit2KHR)}
 if(T().gpuEnabled()){RESOURCE_HOOKS(RESOURCE_WRAP)}
 if(T().allSkins){
#define SKIN_HOST_WRAP(F) if(n=="vk" #F)return wrap(gpu##F,real,static_cast<PFN_vk##F>(&skinHostAccess<gpu##F>));
  SKIN_HOST_ACCESS(SKIN_HOST_WRAP)
#undef SKIN_HOST_WRAP
#define SKIN_WAIT_WRAP(F) if(n=="vk" #F)return wrap(gpu##F,real,static_cast<PFN_vk##F>(&skinWaitEvents<gpu##F>));
  SKIN_EVENT_WAITS(SKIN_WAIT_WRAP)
#undef SKIN_WAIT_WRAP
 }
 if(T().gpuBuffersEnabled()){
  RESOURCE_BUFFER_HOOKS(RESOURCE_WRAP)
  if(n=="vkAllocateMemory")return wrap(upAllocateMemory,real,&resourceOnAllocateMemory);
 }
#undef RESOURCE_WRAP
 if(T().tintHooks||T().gpuEnabled()){
#define TINT_WRAP(F) if(n=="vk" #F)return wrap(tint##F,real,&tintOn##F);
  TINT_FUNCTIONS(TINT_WRAP)
#ifdef VK_KHR_maintenance6
  TINT_WRAP(CmdBindDescriptorSets2)
  TINT_WRAP(CmdBindDescriptorSets2KHR)
#endif
  TINT_WRAP(CmdSetViewportWithCount)
  TINT_WRAP(CmdSetViewportWithCountEXT)
  TINT_WRAP(UpdateDescriptorSetWithTemplate)
  TINT_WRAP(UpdateDescriptorSetWithTemplateKHR)
#undef TINT_WRAP
  if(!T().paimonTextureMod.empty()||T().allSkins||T().renderTextures){
#define UPLOAD_WRAP(F) if(n=="vk" #F)return wrap(up##F,real,&uploadOn##F);
   UPLOAD_HOOKS(UPLOAD_WRAP)
#undef UPLOAD_WRAP
   if(T().skinnedModel||T().allSkins||T().gpuEnabled()){
#define SKIN_WRAP(F) if(n=="vk" #F)return wrap(up##F,real,&skinOn##F);
    SKIN_HOOKS(SKIN_WRAP)
#undef SKIN_WRAP
   }
  }
  else if(T().gpuEnabled()){
   if(n=="vkQueueSubmit")return wrap(upQueueSubmit,real,&uploadOnQueueSubmit);
   if(n=="vkCreateComputePipelines")return wrap(upCreateComputePipelines,real,&skinOnCreateComputePipelines);
   if(n=="vkCmdDispatch")return wrap(upCmdDispatch,real,&skinOnCmdDispatch);
   if(n=="vkCmdBindVertexBuffers")return wrap(upCmdBindVertexBuffers,real,&skinOnCmdBindVertexBuffers);
  }
 }
#endif
 // vkGetDeviceProcAddr looked up through vkGetInstanceProcAddr is the loader's internal function, not the exported stub:
 // ours instead, which goes through the stub's original target (the same lookup).
 if(n=="vkGetDeviceProcAddr"&&deviceProcOriginal){T().resolvedName(true);return reinterpret_cast<PFN>(&onGetDeviceProcAddr);}
 return real;}
PFN onGetInstanceProcAddr(void* instance,const char* name){return wrapped(name,instanceProcOriginal(instance,name));}
PFN onGetDeviceProcAddr(void* device,const char* name){return wrapped(name,deviceProcOriginal(device,name));}
}

namespace {
// ---------------------------------------------------------------- one-instruction redirect
constexpr uint32_t kB=0x14000000u,kLdrX17=0x58000051u /* ldr x17, #8 */,kBrX17=0xD61F0220u;
bool isB(uint32_t w){return (w&0xFC000000u)==kB;}
bool isLanding(uint32_t w){return w==0xD503245Fu||w==0xD503249Fu||w==0xD50324DFu||w==0xD503233Fu;}   // bti c / j / jc, paciasp
uintptr_t bTarget(uint32_t w,uintptr_t at){int64_t imm=int64_t(w&0x03FFFFFFu);if(imm&0x02000000){imm-=0x04000000;}return uintptr_t(int64_t(at)+imm*4);}
bool bTo(uintptr_t from,uintptr_t to,uint32_t& out){int64_t d=int64_t(to)-int64_t(from);if(d%4||d<-(int64_t(1)<<27)||d>=(int64_t(1)<<27))return false;out=kB|(uint32_t(d/4)&0x03FFFFFFu);return true;}
std::string instructionWords(uintptr_t at){char b[64];uint32_t w[3];std::memcpy(w,reinterpret_cast<const void*>(at),12);std::snprintf(b,sizeof b,"%08x %08x %08x",w[0],w[1],w[2]);return b;}
// A page of ours within reach of a direct branch from near (no PROT_BTI: anything may land in it).
uint32_t* islandNear(uintptr_t near){const size_t page=size_t(sysconf(_SC_PAGESIZE));
 for(int64_t mb=2;mb<=96;mb+=2)for(int sign:{-1,1}){uintptr_t hint=(uintptr_t(int64_t(near)+sign*mb*(int64_t(1)<<20)))&~uintptr_t(page-1);
   void* p=mmap(reinterpret_cast<void*>(hint),page,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);if(p==MAP_FAILED)continue;
   int64_t d=int64_t(reinterpret_cast<uintptr_t>(p))-int64_t(near);if(d>-(int64_t(120)<<20)&&d<(int64_t(120)<<20))return static_cast<uint32_t*>(p);munmap(p,page);}
 return nullptr;}
// The stub at `at`: [landing pad] b target. Fills island[0..4]: ldr x17, #8; br x17; .quad hook (where the stub's "b"
// will go), then "b target" (the original, returned). The page must be writable; nothing in the stub is written here:
// `site` and `jump` are the stub's branch and its new encoding, written by patch() once every entry is ready.
struct Redirect {uintptr_t site=0;uint32_t jump=0;void* original=nullptr;std::string what;};
bool prepare(uintptr_t at,void* hook,uint32_t* island,Redirect& r,std::string& why){uint32_t w0,w1;std::memcpy(&w0,reinterpret_cast<const void*>(at),4);std::memcpy(&w1,reinterpret_cast<const void*>(at+4),4);
 uintptr_t site=0;if(isB(w0))site=at;else if(isLanding(w0)&&isB(w1))site=at+4;const std::string before=instructionWords(at);
 if(!site){why="不是 [bti] + b 形式的入口，开头为 "+before;return false;}uint32_t insn;std::memcpy(&insn,reinterpret_cast<const void*>(site),4);uintptr_t target=bTarget(insn,site);
 uint32_t back,jump;if(!bTo(reinterpret_cast<uintptr_t>(island+4),target,back)||!bTo(site,reinterpret_cast<uintptr_t>(island),jump)){why="GIBox 的页超出跳转范围";return false;}
 island[0]=kLdrX17;island[1]=kBrX17;uint64_t h=reinterpret_cast<uint64_t>(hook);std::memcpy(island+2,&h,8);island[4]=back;
 char b[128];std::snprintf(b,sizeof b,"入口 %s，+%u 处的 b 改经 0x%lx",before.c_str(),unsigned(site-at),static_cast<unsigned long>(reinterpret_cast<uintptr_t>(island)));
 r.site=site;r.jump=jump;r.original=island+4;r.what=b;return true;}
// Our page executable, then each stub's branch rewritten (4 bytes, one aligned store).
bool patch(uint32_t* island,std::initializer_list<Redirect*> rs,std::string& why){const size_t page=size_t(sysconf(_SC_PAGESIZE));void* p=reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(island)&~uintptr_t(page-1));
 if(mprotect(p,page,PROT_READ|PROT_EXEC)!=0){why="GIBox 页的 mprotect 失败";return false;}__builtin___clear_cache(static_cast<char*>(p),static_cast<char*>(p)+page);
 for(auto* r:rs){if(DobbyCodePatch(reinterpret_cast<void*>(r->site),reinterpret_cast<uint8_t*>(&r->jump),4)!=0){why="写入入口跳转失败";return false;}}return true;}
}

namespace ms::vkhook {
#ifdef GIBOX_VK_TINT
namespace {
TextureRoute textureRoute(const Json& j,bool ui,bool textureHash=false){
 TextureRoute r;
 r.first=texdiag::num(j,"first",-1);r.count=texdiag::num(j,"indexCount",-1);
 r.firstVertex=texdiag::num(j,"firstVertex",-1);r.vertices=texdiag::num(j,"vertexCount",-1);
 r.instances=texdiag::num(j,"instances",ui?1:-1);r.firstInstance=texdiag::num(j,"firstInstance",-1);
 if(j.at("baseVertex").type!=Json::Null){r.baseVertex=jint(j.at("baseVertex"),"baseVertex");}
 for(auto n:{r.first,r.count,r.firstVertex,r.vertices,r.instances,r.firstInstance}){require(n>=-1&&n<=UINT32_MAX,"绘制范围无效");}
 require(r.count!=0&&r.vertices!=0&&((r.first<0&&r.count<0)||(r.firstVertex<0&&r.vertices<0)),"绘制类型或数量无效");
 if(auto match=vkcap::resourceMatches(texdiag::str(j,"matchVulkan"))){
  r.terms=std::move(*match);
  unsigned textureCount=0;bool context=false;
  for(const auto& term:r.terms){
   if(term.slot.kind==vkcap::ResourceKind::Texture){
    ++textureCount;
    if(!term.slot.element&&term.slot.binding<tintBindings){r.thisSet=term.slot.set;r.thisBinding=term.slot.binding;}
   }else{context=true;}
  }
  if(textureCount!=1){r.thisBinding=~0u;}
  if(ui){require(context&&r.thisBinding!=~0u&&(r.count>0||r.vertices>0),"UI 需要单一纹理、Shader 或网格和精确绘制数量");}
 }else if(!textureHash||!texdiag::str(j,"matchVulkan").empty()){
  require(!ui&&texdiag::str(j,"matchVulkan").empty(),"缺少有效的 Vulkan 绘制上下文");
  const auto kind=texdiag::str(j,"kind");
  require(kind=="segment"||kind=="whole-ib","需要已验证的安卓贴图或绘制映射");
  r.ib=vkcap::drawHash(texdiag::str(j,"hash"));
  require(bool(r.ib)&&r.firstVertex<0&&r.vertices<0,"无效的 INI 索引规则");
  r.semantic=true;
 }
 return r;
}
void appendTextureRule(TextureProgram& program,TextureRoute route,const std::string& body){
 require(program.rules.size()<256&&!body.empty(),"纯贴图没有可执行的绑定");
 route.check=uint32_t(program.rules.size()+1);
 char hash[9];std::snprintf(hash,sizeof hash,"%08x",route.check);
 program.ini+="[TextureOverrideGibox"+std::to_string(route.check)+"]\nhash = "+hash+"\n"+body;
 program.rules.push_back(std::move(route));
}
using GraphicsStages=std::map<std::pair<std::string,std::string>,customShader::StagePtr>;
GraphicsStages readGraphicsStages(const std::string& dir,const Json& doc,std::vector<std::string>& errors){
 GraphicsStages result;
 const auto& files=doc.at("gpuShaders");
 if(doc.at("gpuShaderVersion").type!=Json::Number||doc.at("gpuShaderVersion").number!=1||
    files.type!=Json::Array||files.array.size()>128)return result;
 uint64_t total=0;
 for(size_t i=0;i<files.array.size();i++){
  const auto& row=files.array[i];
  try{
   const auto section=migoto::lower(jstr(row,"section",512)),stage=jstr(row,"stage",2);
   require(migoto::customShaderSection(section)&&(stage=="vs"||stage=="ps"||stage=="cs"),"SPIR-V 段或阶段无效");
   const auto filename="shaders/"+std::to_string(i)+".spv";
   const auto bytes=juint(row,"bytes",20,customShader::maxModuleBytes);
   require(jstr(row,"file",64)==filename&&bytes%4==0&&total+bytes<=(16u<<20),"SPIR-V 文件或长度无效");
   auto input=read(dir+"/"+filename,size_t(bytes));
   require(input.size()==bytes&&crc32(input.data(),input.size())==juint(row,"crc32",0,UINT32_MAX),"SPIR-V 数据不完整，请重新转换");
   auto module=std::make_shared<customShader::Stage>();
   module->code.resize(bytes/4);std::memcpy(module->code.data(),input.data(),bytes);
   const auto kind=stage=="vs"?VK_SHADER_STAGE_VERTEX_BIT:stage=="ps"?VK_SHADER_STAGE_FRAGMENT_BIT:VK_SHADER_STAGE_COMPUTE_BIT;
   customShader::useTypedBufferViewFormats(module->code);
   module->bindings=customShader::reflect(module->code,"main",kind);
   module->positiveViewport=stage=="vs"&&row.at("positiveViewport").type==Json::Bool&&row.at("positiveViewport").boolean;
   require(result.emplace(std::make_pair(section,stage),std::move(module)).second,"SPIR-V 阶段重复");
   total+=bytes;
  }catch(const std::exception& ex){errors.push_back("着色器 "+texdiag::str(row,"section")+"："+ex.what());}
 }
 for(const auto& row:doc.at("gpuShaderErrors").array){
  if(row.type==Json::String){errors.push_back("着色器转换 "+row.string.substr(0,1000));}
 }
 return result;
}
struct IniLibraries {
 struct Source {std::string ns; migoto::IniFile ini;};
 std::string stamp;
 std::vector<Source> files;
 std::set<std::string> namespaces;
 std::shared_ptr<const SkinImageFile> storage;
 texdiag::TextureMod parsed;
 GraphicsStages shaders;
 mutable std::map<std::string,IniGeometryAsset> buffers;
 mutable std::map<std::string,customShader::ShaderPtr> definitions;
 Json manifest;
 std::vector<std::string> errors;
};
constexpr std::array libraryFolders{".vulkan-default-libraries",".vulkan-managed-libraries",".vulkan-libraries"};
using LibraryPacks=std::array<IniLibraries,libraryFolders.size()>;
std::string manifestStamp(const std::string& path){
 struct stat info{};
 if(stat(path.c_str(),&info)!=0)return {};
 return std::to_string(info.st_ino)+":"+std::to_string(info.st_size)+":"+
        std::to_string(info.st_mtim.tv_sec)+":"+std::to_string(info.st_mtim.tv_nsec);
}
IniLibraries readIniLibraries(const std::string& dir,const std::string& stamp){
 IniLibraries out;out.stamp=stamp;
 if(stamp.empty())return out;
 try{
  const auto input=text(dir+"/texture.json");
  out.manifest=JsonParser(input).parse();
  const auto componentVersion=juint(out.manifest,"gpuComponent",1,3);
  out.parsed=texdiag::parseMod(input,dir);
  out.storage=std::make_shared<SkinImageFile>(SkinImageFile{dir,out.parsed.generation,0,"texture.json"});
  size_t bytes=0;
  std::set<std::string> paths;
  for(const auto& entry:jarr(out.manifest,"gpuIncludes",0,32)){
   const auto filename="source-"+std::to_string(out.files.size())+".ini";
   require(jstr(entry,"file",32)==filename,"公共组件 INI 文件名无效");
   const auto relative=jstr(entry,"path",512);
   const auto path=componentVersion==1?"Libraries\\"+relative:componentVersion==3?"Mods\\"+relative:relative;
   require(paths.insert(migoto::lower(path)).second,"公共组件 INI 路径重复");
   auto contents=text(dir+"/"+filename);
   if(componentVersion==3){
    const auto ns=jstr(entry,"defaultNamespace",512);
    require(!ns.empty()&&ns.find_first_of("\r\n")==ns.npos,"公共组件 INI 命名空间无效");
    contents="namespace = "+ns+"\n"+contents;
   }
   bytes+=contents.size();
   require(bytes<=2u<<20,"公共组件 INI 超出大小上限");
   migoto::IniFile file{path,std::move(contents),true};
   migoto::IniSet one;one.add(file);
   std::string ns=path;
   for(const auto& section:one.sections){
    if(section.second.lines.empty())continue;
    ns=section.second.lines.front().ns;break;
   }
   out.namespaces.insert(migoto::lower(ns));
   out.files.push_back({migoto::lower(ns),std::move(file)});
  }
  out.shaders=readGraphicsStages(dir,out.manifest,out.errors);
 }catch(const std::exception& ex){
  out.files.clear();out.namespaces.clear();out.storage.reset();out.errors.push_back(ex.what());
 }
 return out;
}
bool referencesLibrary(const std::string& ini,const std::string& ns){
 const auto name="\\"+ns+"\\";
 const auto source=migoto::lower(ini);
 for(size_t start=0;start<source.size();){
  const auto end=source.find('\n',start);
  const auto first=source.find_first_not_of(" \t\r",start);
  if(first!=source.npos&&first<end&&source[first]!=';'&&source.find(name,first)<end)return true;
  if(end==source.npos)break;
  start=end+1;
 }
 return false;
}
std::set<std::string> unresolvedPublic(const std::vector<migoto::IniFile>& sources,const migoto::IniSet* publicSections){
 migoto::IniSet local;
 for(const auto& source:sources){local.add(source);}
 std::set<std::string> variables,missing;
 const auto declarations=[&](const migoto::IniSet& ini){
  if(const auto* constants=ini.find("constants"))for(const auto& line:constants->lines){
   const auto [variable,flags]=migoto::globalDeclaration(line);
   if(!(flags&migoto::VarGlobal)||!migoto::validVariableName(variable))continue;
   variables.insert(line.ns.empty()?variable:migoto::namespacedVar(variable,line.ns));
  }
 };
 declarations(local);
 if(publicSections){declarations(*publicSections);}
 const auto tokenChar=[](unsigned char c){return std::isalnum(c)||c=='_'||c=='\\'||c=='$'||c=='.';};
 for(const auto& [name,section]:local.sections){
  if(migoto::startsWith(name,"include")||migoto::startsWith(name,"shaderregex"))continue;
  for(const auto& line:section.lines){
   if(migoto::lower(line.key)=="filename")continue;
   const auto code=migoto::lower(line.raw);
   for(size_t pos=0;pos<code.size();){
    if(!tokenChar(code[pos])){++pos;continue;}
    auto end=pos+1;
    while(end<code.size()&&tokenChar(code[end])){++end;}
    const auto token=code.substr(pos,end-pos);
    pos=end;
    const auto slash=token.find('\\');
    if(slash==token.npos||token.find('\\',slash+1)==token.npos)continue;
    const auto head=token.substr(0,slash);
    if(head=="$"){
     if(!variables.count(token)){missing.insert(token);}
    }else{
     const auto sectionName=head=="$pool"?token.substr(1):token;
     if((head=="commandlist"||head=="customshader"||head=="builtincustomshader"||head=="resource"||
         head=="preset"||head=="pool"||head=="$pool")&&
        !local.find(sectionName)&&(!publicSections||!publicSections->find(sectionName))){missing.insert(token);}
    }
    if(missing.size()>=16)return missing;
   }
  }
 }
 return missing;
}
bool usesTexFx(const std::string& ini){
 const auto code=migoto::lower(ini);
 return code.find("ps-t69")!=code.npos||code.find("ps-t70")!=code.npos||referencesLibrary(ini,"texfx");
}
std::string libraryStamp(const std::string& shared){
 std::string stamp;
 for(const auto* folder:libraryFolders){
  stamp+=manifestStamp(shared+"/"+folder+"/texture.json");
  stamp+='|';
 }
 return stamp;
}
const LibraryPacks& loadIniLibraries(const std::string& shared,const std::string& stamp){
 // Catalog preparation is serialized; keep the unchanged pack and its reflection when the other one changes.
 static thread_local std::pair<std::string,LibraryPacks> cached;
 if(cached.first!=shared){cached={shared,LibraryPacks{}};}
 size_t start=0;
 for(unsigned i=0;i<libraryFolders.size();i++){
  const auto end=stamp.find('|',start);
  const auto version=stamp.substr(start,end==stamp.npos?end:end-start);
  auto& pack=cached.second[i];
  if(pack.stamp!=version){pack=readIniLibraries(shared+"/"+libraryFolders[i],version);}
  start=end==stamp.npos?stamp.size():end+1;
 }
 return cached.second;
}
constexpr auto texFxTransparencyStatus="TexFx T/Transparency、C/Component 与 BFT 已登记，透明层在可用的原生光照通道生效";
std::shared_ptr<const std::vector<migoto::IniFile>> texFxEffects(const LibraryPacks& libraries){
 migoto::IniSet ini;
 for(const auto& pack:libraries)for(const auto& file:pack.files){
  if(file.ns=="texfx"){ini.add(file.ini);}
 }
 auto projected=migoto::texFx::project(ini);
 if(!projected)return {};
 return std::make_shared<const std::vector<migoto::IniFile>>(std::initializer_list<migoto::IniFile>{std::move(*projected)});
}
bool publicAssetFile(const std::string& file,const migoto::ResourceDef& resource,bool inlined){
 if(inlined){
  const auto prefix=std::string_view("public-buffers/");
  if(!resource.values.count("data")||file.size()<=prefix.size()+4||file.compare(0,prefix.size(),prefix))return false;
  const auto number=std::string_view(file).substr(prefix.size(),file.size()-prefix.size()-4);
  return file.compare(file.size()-4,4,".bin")==0&&number.find_first_not_of("0123456789")==number.npos;
 }
 const auto filename=resource.values.find("filename");
 if(filename==resource.values.end()||!migoto::startsWith(file,"sources/")||file.find_first_of("\\:")!=file.npos)return false;
 const auto path=std::filesystem::path(file);
 if(path.lexically_normal().generic_string()!=file||
    std::any_of(path.begin(),path.end(),[](const auto& segment){return segment==".."||segment==".";}))return false;
 auto source=migoto::trim(filename->second," \t\"");
 auto definition=resource.path;
 std::replace(source.begin(),source.end(),'\\','/');
 std::replace(definition.begin(),definition.end(),'\\','/');
 if(source.empty()||source.front()=='/'||source.find(':')!=source.npos)return false;
 const auto relative=migoto::lower(file.substr(8));
 const auto matches=[&](const std::filesystem::path& name){
  return migoto::lower(name.lexically_normal().generic_string())==relative;
 };
 return matches(std::filesystem::path(definition).parent_path()/source)||matches(source);
}
Bytes readPublicAsset(const SkinImageFile& storage,const std::string& file,size_t size){
 const auto root=std::filesystem::canonical(storage.dir);
 const auto payload=std::filesystem::canonical(root/file);
 const auto relative=payload.lexically_relative(root);
 require(!relative.empty()&&*relative.begin()!="..","公共资源文件超出共享组件目录");
 auto bytes=read(payload.string(),size);
 require(bytes.size()==size,"公共资源快照大小变化");
 return bytes;
}
void readShaderDeclarations(ShaderResourceAssets& assets,const std::map<std::string,migoto::ResourceDef>& definitions,
                            std::vector<std::string>& skipped,const migoto::Engine* shadowedBy=nullptr){
 for(const auto& [name,definition]:definitions){
  if(shadowedBy&&shadowedBy->resources.count(name))continue;
  const auto type=definition.values.find("type");
  if(type!=definition.values.end()&&migoto::lower(type->second)=="iniparams"&&definition.values.size()==1){
   assets.parameterBuffers.insert(name);continue;
  }
  if(type==definition.values.end()||migoto::lower(type->second)!="sampler")continue;
  const auto filter=definition.values.find("filter"),address=definition.values.find("address");
  if(filter==definition.values.end()||address==definition.values.end()||definition.values.size()!=3){
   skipped.push_back(name+"：Sampler 需要明确的 filter 和 address");continue;
  }
  const auto mode=migoto::lower(filter->second),wrap=migoto::lower(address->second);
  if((mode!="point"&&mode!="linear")||(wrap!="clamp"&&wrap!="wrap"&&wrap!="mirror")){
   skipped.push_back(name+"：Sampler 模式不受支持");continue;
  }
  assets.shaderSamplers.emplace(name,std::make_pair(mode=="point"?VK_FILTER_NEAREST:VK_FILTER_LINEAR,
    wrap=="clamp"?VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE:wrap=="wrap"?VK_SAMPLER_ADDRESS_MODE_REPEAT:VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT));
 }
}
void readInlineBuffers(ShaderResourceAssets& assets,const std::map<std::string,migoto::ResourceDef>& definitions){
 for(const auto& [name,definition]:definitions){
  const auto& fields=definition.values;
  const auto data=fields.find("data");
  if(data==fields.end()||fields.count("filename")||assets.buffers.count(name)||data->second.size()>65536)continue;
  const auto type=fields.find("type");
  const auto kind=type==fields.end()?std::string("buffer"):migoto::lower(type->second);
  const auto format=fields.find("format");
  const auto spelling=format==fields.end()?std::string{}:migoto::lower(format->second);
  auto asset=std::make_shared<IniGeometry>();
  const auto value=migoto::trim(data->second);
  if(kind=="buffer"&&value.size()>=2&&value.front()=='"'&&value.back()=='"'&&(spelling.empty()||spelling=="r8_uint")){
   asset->bytes.assign(value.begin()+1,value.end()-1);
   asset->typedFormat=VK_FORMAT_R8_UINT;asset->stride=1;asset->texels=true;
  }else if(kind=="structuredbuffer"){
   std::istringstream words(value);
   std::string word;
   if(!(words>>word)||migoto::lower(word)!="r32_float")continue;
   while(words>>word){
    float number;
    size_t used=0;
    if(!migoto::parseFloatToken(word,number,used)||used!=word.size()||!std::isfinite(number)){asset->bytes.clear();break;}
    const auto* bytes=reinterpret_cast<const uint8_t*>(&number);
    asset->bytes.insert(asset->bytes.end(),bytes,bytes+sizeof(number));
   }
  }
  if(!asset->bytes.empty()){assets.buffers.emplace(name,std::move(asset));}
 }
}
void readModelBuffers(ShaderResourceAssets& assets,const std::map<std::string,migoto::ResourceDef>& resources,
                      const Json& manifest,const std::string& dir,std::vector<std::string>& errors){
 const auto& packed=manifest.at("gpuBuffers");
 if(packed.type!=Json::Array||packed.array.size()>128)return;
 for(size_t i=0;i<packed.array.size();++i){
  const auto& row=packed.array[i];
  const auto name=migoto::lower(texdiag::str(row,"resource"));
  const auto definition=resources.find(name);
  if(definition==resources.end()||assets.buffers.count(name))continue;
  const auto& fields=definition->second.values;
  const auto value=[&](const char* key){
   const auto at=fields.find(key);
   return at==fields.end()?std::string{}:migoto::lower(migoto::trim(at->second));
  };
  const auto number=[&](const char* key)->unsigned{
   const auto source=value(key);
   if(source.empty())return 0;
   unsigned result=0;
   const auto parsed=std::from_chars(source.data(),source.data()+source.size(),result);
   ms::require(parsed.ec==std::errc{}&&parsed.ptr==source.data()+source.size()&&result,key+std::string(" 无效"));
   return result;
  };
  try{
   const auto type=value("type");
   ms::require((type.empty()||type=="buffer"||type=="structuredbuffer")&&!value("filename").empty()&&value("data").empty(),"不是只读文件 Buffer");
   const auto size=texdiag::num(row,"bytes",0);
   const auto file="buffers/"+std::to_string(i)+".bin";
   ms::require(size>0&&size<=65536&&texdiag::str(row,"file")==file,"Buffer 文件或大小无效");
   auto geometry=std::make_shared<IniGeometry>();
   auto format=value("format");
   if(migoto::startsWith(format,"dxgi_format_")){format.erase(0,12);}
   geometry->typedFormat=iniTypedFormat(format);
   ms::require(format.empty()||format=="unknown"||geometry->typedFormat!=VK_FORMAT_UNDEFINED,"Buffer 格式不支持");
   geometry->stride=number("stride");
   const auto count=number("array"),element=vertexFormatBytes(geometry->typedFormat);
   if(!geometry->stride){geometry->stride=element?element:count&&size%count==0?unsigned(size/count):0;}
   ms::require(!geometry->stride||size%geometry->stride==0,"Buffer 长度和 stride 不相符");
   ms::require(!count||!geometry->stride||uint64_t(count)*geometry->stride==uint64_t(size),"Buffer 的元素数不匹配");
   geometry->texels=geometry->stride&&geometry->stride==element;
   geometry->bytes=read(dir+"/"+file,size_t(size));
   ms::require(geometry->bytes.size()==size_t(size),"Buffer 数据不完整");
   if(type=="buffer"&&geometry->texels){
    if(geometry->typedFormat==VK_FORMAT_R16_UINT)geometry->indexWidth=2;
    if(geometry->typedFormat==VK_FORMAT_R32_UINT)geometry->indexWidth=4;
   }
   assets.buffers.emplace(name,internIniGeometry(std::move(geometry)));
  }catch(const std::exception& error){errors.push_back(name+"："+error.what());}
 }
}
customShader::ShaderPtr parseCustomShader(const std::string& name,const migoto::Section& section,const GraphicsStages* assets,
                                          bool boundedTextLayout=false,bool cpuText=false){
 auto shader=std::make_shared<customShader::Shader>();
 shader->version=nextShaderVersion.fetch_add(1,std::memory_order_relaxed);
 shader->boundedTextLayout=boundedTextLayout;
 shader->cpuText=cpuText;
 try{
  shader->state=customShader::parseState(section);
  VkShaderStageFlags seen=0;
  for(const auto& line:section.lines){
   const auto stage=migoto::lower(line.key);
   if(stage!="vs"&&stage!="ps"&&stage!="cs")continue;
   const auto kind=stage=="vs"?VK_SHADER_STAGE_VERTEX_BIT:stage=="ps"?VK_SHADER_STAGE_FRAGMENT_BIT:VK_SHADER_STAGE_COMPUTE_BIT;
   if(seen&kind)continue;
   seen|=kind;
   if(migoto::lower(migoto::trim(line.val))=="null"){shader->disabledStages|=kind;continue;}
   require(assets,line.raw+"：转换包缺少离线 SPIR-V，请用新版重新转换这个 MOD");
   const auto module=assets->find({name,stage});
   require(module!=assets->end(),line.raw+"：缺少可用 SPIR-V，见转换日志");
   auto& output=stage=="vs"?shader->vertex:stage=="ps"?shader->fragment:shader->compute;
   output=module->second;
  }
 }catch(const std::exception& ex){shader->reason=ex.what();}
 return shader;
}
customShader::ShaderPtr libraryShader(const IniLibraries& provider,const std::string& name,const migoto::Section& section,
                                     bool bundled){
 const auto found=provider.definitions.find(name);
 if(found!=provider.definitions.end())return found->second;
 auto shader=parseCustomShader(name,section,&provider.shaders,bundled&&name=="customshader\\gimiv8\\formattext",
                              bundled&&name=="customshader\\gimiv8\\rendertext"&&provider.manifest.at("giboxCpuText").number==1);
 return provider.definitions.emplace(name,std::move(shader)).first->second;
}
bool usesWritableImages(const ModelShaderStates& states){
 return std::any_of(states.begin(),states.end(),[](const auto& entry){
  const auto& compute=entry.second->compute;
  return compute&&std::any_of(compute->bindings.resources.begin(),compute->bindings.resources.end(),[](const auto& binding){
   return binding.second.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
  });
 });
}
ModelShaderStates modelShaderStates(const migoto::IniSet& ini,const GraphicsStages* assets=nullptr){
 ModelShaderStates states;
 for(const auto& [key,section]:ini.sections){
  if(migoto::customShaderSection(key)){states.emplace(key,parseCustomShader(key,section,assets));}
 }
 return states;
}
std::shared_ptr<const PublicIni> publicIniProgram(const std::string& shared,const LibraryPacks& libraries){
 const auto key=std::make_tuple(shared,libraries[0].stamp,libraries[1].stamp,libraries[2].stamp);
 // Bootstrap and the hot-reload worker can build the same library generation
 // on different threads. They must publish the same public session.
 static std::mutex programMutex;
 std::lock_guard<std::mutex> guard(programMutex);
 static std::tuple<std::string,std::string,std::string,std::string> cachedKey;
 static std::shared_ptr<const PublicIni> cached;
 if(cached&&cachedKey==key)return cached;
 auto program=std::make_shared<PublicIni>();
 program->persistFile=ms::logicPersistFile(shared,".public-libraries");
 if(const auto effects=texFxEffects(libraries)){program->files=*effects;}
 constexpr auto composition="customshader\\texfx\\showshaderoutput";
 for(const auto& pack:libraries){
  if(!pack.namespaces.count("texfx"))continue;
  migoto::IniSet effects;
  for(const auto& source:pack.files){if(source.ns=="texfx"){effects.add(source.ini);}}
  if(const auto* section=effects.find(composition)){
   program->texFxComposite=libraryShader(pack,composition,*section,&pack==&libraries.front());
  }
  break;
 }
 migoto::IniSet included;
 std::set<std::string> paths;
 for(const auto& effect:program->files){paths.insert(migoto::lower(effect.path));included.add(effect);}
 for(const auto& pack:libraries)for(const auto& source:pack.files){
  if(source.ns=="texfx"&&!program->files.empty()&&program->files.front().texFxLifecycle)continue;
  const auto path=migoto::lower(source.ini.path);
  if(paths.count(path))continue;
  if(&pack!=&libraries.front()){
   if(!source.ns.empty()&&libraries.front().namespaces.count(source.ns))continue;
   migoto::IniSet local;local.add(source.ini);
   const auto conflicting=std::any_of(local.sections.begin(),local.sections.end(),[&](const auto& section){
    const auto& name=section.first;
    return name!="present"&&name!="constants"&&included.sections.count(name);
   });
   if(conflicting)continue;
  }
  paths.insert(path);
  program->namespaces.insert(source.ns);
  if(&pack==&libraries.front()&&source.ns=="gimiv8"){program->bundledGuide=true;}
  included.add(source.ini);program->files.push_back(source.ini);
 }
 if(program->files.empty())return {};
 // GIMI's d3dx.ini owns this unnamespaced variable. The mobile package includes its libraries and key bindings.
 if(program->namespaces.count("gimiv8")){
  const auto* constants=included.find("constants");
  const bool declared=constants&&std::any_of(constants->lines.begin(),constants->lines.end(),[](const auto& line){
   const auto [name,flags]=migoto::globalDeclaration(line);
   return line.ns.empty()&&(flags&migoto::VarGlobal)&&name=="$costume_mods";
  });
  if(!declared){program->files.insert(program->files.begin(),{"","[Constants]\nglobal $costume_mods = 1\n",true});}
 }
 program->prepared=std::make_shared<migoto::Engine>();
 program->prepared->load(program->files,true);
 for(const auto& [name,section]:program->prepared->ini.sections){
  auto& symbol=program->declarations.sections[name];
  if(name=="constants")symbol=section;
 }
 program->definitions=program->prepared->resources;
 std::vector<std::string> resourceErrors;
 readShaderDeclarations(program->graphicsAssets,program->prepared->resources,resourceErrors);
 for(const auto& error:resourceErrors){program->prepared->diag.add(migoto::Diagnostic::Notice,"[Present]",error);}
 for(const auto& symbol:unresolvedPublic(program->files,nullptr)){
  program->prepared->diag.add(migoto::Diagnostic::Notice,"公共库依赖","缺少 "+symbol);
 }
 for(const auto& [name,section]:program->prepared->ini.sections){
  if(!migoto::customShaderSection(name))continue;
  const auto& path=section.path;
  const auto provider=std::find_if(libraries.begin(),libraries.end(),[&](const auto& pack){
   return std::any_of(pack.files.begin(),pack.files.end(),[&](const auto& file){return file.ini.path==path;});
  });
  if(provider!=libraries.end()){
   program->modelStates.emplace(name,libraryShader(*provider,name,section,provider==libraries.begin()));
  }else{program->modelStates.emplace(name,parseCustomShader(name,section,nullptr));}
 }
 auto cpuBuffers=std::make_shared<migoto::CpuBuffers>();
 size_t bufferBytes=0,imageBytes=0;
 for(const auto& pack:libraries){
  if(!pack.storage)continue;
  if(pack.manifest.at("gpuComponent").number!=2){
   const auto& buffers=pack.manifest.at("gpuBuffers");
   size_t total=0;
   if(buffers.type==Json::Array&&buffers.array.size()<=128)for(size_t i=0;i<buffers.array.size();++i){
    const auto& row=buffers.array[i];
    const auto name=migoto::lower(texdiag::str(row,"resource")),file="buffers/"+std::to_string(i)+".bin";
    const auto* resource=program->prepared->resourceDefinition(name);
    const auto size=texdiag::num(row,"bytes",0);
    if(!resource||program->buffers.count(name)||texdiag::str(row,"file")!=file||size<=0||size>16<<20||
       total+uint64_t(size)>32u<<20||
       std::none_of(pack.files.begin(),pack.files.end(),[&](const auto& f){return f.ini.path==resource->path;}))continue;
    try{
     auto asset=std::make_shared<IniGeometry>();
     auto value=[&](const char* key){
      const auto at=resource->values.find(key);
      return at==resource->values.end()?std::string{}:migoto::lower(migoto::trim(at->second));
     };
     const auto type=value("type");
     require(type.empty()||type=="buffer","公共资源需要只读 Buffer 声明");
     auto format=value("format");
     if(migoto::startsWith(format,"dxgi_format_")){format.erase(0,12);}
     asset->typedFormat=iniTypedFormat(format);
     const auto stride=value("stride");
     if(stride.empty()){asset->stride=vertexFormatBytes(asset->typedFormat);}
     else{
      const auto result=std::from_chars(stride.data(),stride.data()+stride.size(),asset->stride);
      require(result.ec==std::errc{}&&result.ptr==stride.data()+stride.size()&&asset->stride&&asset->stride<=2048,"公共 Buffer stride 无效");
     }
     asset->texels=asset->stride&&asset->stride==vertexFormatBytes(asset->typedFormat);
     require(!asset->stride||size%asset->stride==0,"公共 Buffer 数据未按 stride 对齐");
     if(asset->texels&&(asset->typedFormat==VK_FORMAT_R16_UINT||asset->typedFormat==VK_FORMAT_R32_UINT)){asset->indexWidth=asset->stride;}
     asset->bytes=readPublicAsset(*pack.storage,file,size_t(size));
     asset->buildIndexRanges();
     total+=asset->bytes.size();
     auto storage=pack.buffers.try_emplace(file,asset).first->second;
     cpuBuffers->emplace(name,std::shared_ptr<const Bytes>(storage,&storage->bytes));
     program->graphicsAssets.buffers.emplace(name,storage);
     program->buffers.emplace(name,PublicIni::Buffer{resource->path,std::move(storage)});
    }catch(const std::exception& error){program->prepared->diag.add(migoto::Diagnostic::Notice,name,error.what());}
   }
   for(const auto& texture:pack.parsed.textures){
    const auto* resource=program->prepared->resourceDefinition(texture.resource);
    if(!resource||program->images.count(texture.resource)||
       std::none_of(pack.files.begin(),pack.files.end(),[&](const auto& f){return f.ini.path==resource->path;}))continue;
    SkinImage asset;
    asset.file=pack.storage;asset.raw=texture.file;asset.label=texture.resource;
    asset.ref={texture.width,texture.height,0,textureBytes(texture.width,texture.height,texture.mips),texture.mips,texture.color};
    asset.ref.gpu=texture.gpu;asset.mipFile=texture.mipFile;asset.blocks=texture.blocks;
    program->images.emplace(texture.resource,PublicIni::Image{resource->path,std::move(asset)});
   }
   continue;
  }
  for(const auto& item:pack.manifest.at("gpuPublicAssets").array){
   const auto kind=texdiag::str(item,"kind");
   if(kind!="buffer"&&kind!="texture")continue;
   const bool inlined=item.at("inline").type==Json::Bool&&item.at("inline").boolean;
   const auto name=migoto::lower(texdiag::str(item,"resource"));
   const auto* resource=program->prepared->resourceDefinition(name);
   if(!resource||program->buffers.count(name)||program->images.count(name))continue;
   auto definition=texdiag::str(item,"definition");
   std::replace(definition.begin(),definition.end(),'/','\\');
   if(migoto::lower(definition)!=migoto::lower(resource->path)||
      std::none_of(pack.files.begin(),pack.files.end(),[&](const auto& file){return migoto::lower(file.ini.path)==migoto::lower(definition);}))continue;
   const auto file=texdiag::str(item,"file");
   const auto size=texdiag::num(item,"bytes",0);
   if(!publicAssetFile(file,*resource,inlined)||size<=0)continue;
   try{
    if(kind=="texture"){
     if(inlined||size>4<<20||file.size()<4||migoto::lower(file.substr(file.size()-4))!=".dds")continue;
     auto bytes=readPublicAsset(*pack.storage,file,size_t(size));
     require(bytes.size()>=128&&u32(bytes.data()+16)<=2048&&u32(bytes.data()+12)<=2048,
             "公共 DDS 的尺寸超出预算");
     const auto w=u32(bytes.data()+16),h=u32(bytes.data()+12);
     require(w&&h&&textureBytes(w,h,textureMipCount(w,h))<=(16u<<20)-imageBytes,"公共 DDS 解码预算不足");
     auto texture=decodeGpuDds(bytes,TextureColor::Role);
     require(texture.has_value(),"公共 DDS 格式不支持标准采样上传");
     SkinImage asset;
     asset.file=pack.storage;asset.raw=file;asset.label=name;
     asset.ref={texture->w,texture->h,0,texture->pixels.size(),texture->mips,texture->color};
     // Untagged public DDS data retains its byte values, including font metrics.
     asset.linear=true;
     imageBytes+=texture->pixels.size();
     asset.decodedPublic=std::make_shared<Texture>(std::move(*texture));
     program->images.emplace(name,PublicIni::Image{std::move(definition),std::move(asset)});
     continue;
    }
    if(size>65536||bufferBytes+size>256u<<10)continue;
    auto asset=std::make_shared<IniGeometry>();
    asset->bytes=readPublicAsset(*pack.storage,file,size_t(size));
    const auto type=resource->values.find("type");
    if(type==resource->values.end()||migoto::lower(type->second)=="buffer"){
     auto format=migoto::lower(texdiag::str(item,"format"));
     if(migoto::startsWith(format,"dxgi_format_")){format.erase(0,12);}
     asset->typedFormat=iniTypedFormat(format);
     asset->stride=vertexFormatBytes(asset->typedFormat);
     asset->texels=asset->stride&&size%asset->stride==0;
    }
    bufferBytes+=asset->bytes.size();
    cpuBuffers->emplace(name,std::shared_ptr<const Bytes>(asset,&asset->bytes));
     program->graphicsAssets.buffers.emplace(name,asset);
    program->buffers.emplace(name,PublicIni::Buffer{std::move(definition),std::move(asset)});
   }catch(const std::exception& ex){program->prepared->diag.add(migoto::Diagnostic::Notice,name,ex.what());}
  }
 }
 readInlineBuffers(program->graphicsAssets,program->prepared->resources);
 for(const auto& [name,asset]:program->graphicsAssets.buffers){
  cpuBuffers->try_emplace(name,std::shared_ptr<const Bytes>(asset,&asset->bytes));
 }
 if(!cpuBuffers->empty()){program->cpuBuffers=std::move(cpuBuffers);}
 for(const auto& entry:program->prepared->ini.sections){
  const auto& key=entry.first;
  const auto& section=entry.second;
  const bool shaderOverride=migoto::istarts(key,"ShaderOverride");
  if(!shaderOverride&&!migoto::istarts(key,"TextureOverride"))continue;
  std::string selector;
  bool specialized=false,mapped=false;
  std::optional<uint32_t> hash;
  std::optional<float> filter;
  for(const auto& line:section.lines){
   const auto name=migoto::lower(line.key);
   if(name=="match_vulkan"){mapped=true;selector=migoto::lower(migoto::trim(line.val));}
   else if(name=="hash"&&!shaderOverride){hash=vkcap::drawHash(migoto::trim(line.val));}
   else if(name=="filter_index"&&shaderOverride){
    float value;size_t used=0;
    const auto number=migoto::trim(line.val);
    if(migoto::parseFloatToken(number,value,used)&&used==number.size()&&std::isfinite(value)){filter=value;}
   }else if(migoto::startsWith(name,"match_")&&name!="match_priority"){
    if(shaderOverride||(name!="match_first_index"&&name!="match_index_count"&&name!="match_first_vertex"&&
       name!="match_vertex_count"&&name!="match_instance_count"&&name!="match_first_instance"))specialized=true;
   }
  }
  if(specialized||(mapped&&selector.empty()))continue;
  const auto* commands=program->prepared->listSection(key,"");
  PublicIni::Observer route{section.name,{}};
  route.originalHash=hash;
  if(hash){
   const auto found=program->prepared->overrides.find(*hash);
   if(found==program->prepared->overrides.end())continue;
   const auto rule=std::find_if(found->second.begin(),found->second.end(),[&](const auto& t){return t.name==section.name;});
   if(rule==found->second.end())continue;
   program->priorities.emplace(section.name,rule->priority);
   route.ranges=rule->match;
   if(rule->filterIndex!=FLT_MAX&&commands&&commands->pre.commands.empty()&&commands->post.commands.empty()){
    // Queried by slotFilter in the shared engine. No execution or synthetic state change.
    if(!mapped){
     program->filterSections.insert(key);
     program->resourceObservers[*hash].push_back(std::move(route));
    }
    continue;
   }
  }
  const auto registered=[&]{
   program->observedSections.insert(key);
   program->observationScopes.insert(migoto::lower(section.ns));
  };
  if(!mapped){
   if(!hash||!commands||!migoto::observationCommands(*commands))continue;
   route.commands=true;
   program->resourceObservers[*hash].push_back(std::move(route));
   registered();
   continue;
  }
  // Explicit selectors replace the raw identity. An invalid mapping never
  // silently widens the match back to the PC hash.
  std::optional<uint32_t> texture;
  if(!shaderOverride&&migoto::startsWith(selector,"texture:")){
   const auto comma=selector.find(',');
   texture=vkcap::drawHash(migoto::trim(selector.substr(8,comma==selector.npos?comma:comma-8)));
   if(!texture)continue;
   selector=comma==selector.npos?"":migoto::trim(selector.substr(comma+1));
   if(comma!=std::string::npos&&selector.empty())continue;
  }
  if(!selector.empty()){
   auto terms=vkcap::resourceMatches(selector);
   if(!terms)continue;
   route.terms=std::move(*terms);
  }
  auto& terms=route.terms;
  const auto shader=std::find_if(terms.begin(),terms.end(),[](const auto& term){return term.slot.kind==ResourceKind::Shader;});
  const bool compute=shader!=terms.end()&&shader->slot.binding==VK_SHADER_STAGE_COMPUTE_BIT;
  route.commands=commands&&migoto::observationCommands(*commands,compute);
  if(!route.commands&&!filter)continue;
  if(texture){
   if(compute||!route.commands)continue;
   route.textureOnly=true;
   program->resourceObservers[*texture].push_back(std::move(route));
   registered();
   continue;
  }
  if(shader==terms.end()){
   if(shaderOverride||!route.commands)continue;
   auto primary=std::find_if(terms.begin(),terms.end(),[](const auto& t){return t.slot.kind==ResourceKind::Index;});
   if(primary==terms.end()){
    primary=std::find_if(terms.begin(),terms.end(),[](const auto& t){
     return t.slot.kind==ResourceKind::Texture||t.slot.kind==ResourceKind::Vertex;
    });
   }
   if(primary==terms.end())continue;
   const auto target=*primary;
   terms.erase(primary);
   route.slot=target.slot;
   auto& index=target.slot.kind==ResourceKind::Index?program->indexObservers:program->resourceObservers;
   index[target.hash].push_back(std::move(route));
   registered();
   continue;
  }
  if(!route.ranges.empty())continue;
  if(std::any_of(terms.begin(),terms.end(),[&](const auto& term){
   if(term.slot.kind==ResourceKind::Shader){return (term.slot.binding==VK_SHADER_STAGE_COMPUTE_BIT)!=compute;}
   return compute&&(term.slot.kind==ResourceKind::Index||term.slot.kind==ResourceKind::Vertex);
  }))continue;
  unsigned stage=0;
  while((1u<<stage)!=shader->slot.binding)++stage;
  program->observerStages[compute]|=shader->slot.binding;
  route.filter=filter;
  if(route.commands)registered();
  program->observers[stage][shader->hash].push_back(std::move(route));
 }
 try{T().rememberLogic(program->persistFile,{"",ms::readLogicPersist(program->persistFile,"")},false);}catch(const std::exception&){}
 cachedKey=key;cached=program;
 return cached;
}
struct TextureImport {
 TextureProgram program;
 std::vector<std::string> skipped;
 unsigned imageBase;
 std::vector<SkinImage> pending;
 std::shared_ptr<const SkinImageFile> file;
 std::string sharedDir;
 std::map<std::tuple<std::string,std::string,bool>,std::string> resources;
 TextureImport(const std::string& shared,const std::string& name,const std::string& dir,const std::string& manifest,const Json& doc,unsigned base):
  imageBase(base),file(std::make_shared<SkinImageFile>(SkinImageFile{dir,jstr(doc,"generation",64),0,manifest})),sharedDir(shared){
  program.persistFile=logicPersistFile(shared,name);
 }
 void validateImage(const SkinImageFile& source,const std::string& path,unsigned w,unsigned h){
  std::error_code ec;
  const auto size=std::filesystem::file_size(source.dir+"/"+path,ec);
  require(!ec&&size==4ull*w*h,"RGBA 贴图尚未就绪："+path);
 }
 template<class Compile>
 void importRule(const std::string& section,Compile compile){
  const auto images=pending.size(),rules=program.rules.size(),ini=program.ini.size();
  try{compile();}
  catch(const std::exception& e){
   const auto first=unsigned(imageBase+images);
   for(auto it=program.images.begin();it!=program.images.end();){
    if(it->second.front()[0]>=first){it=program.images.erase(it);}else{++it;}
   }
   for(auto it=resources.begin();it!=resources.end();){
    if(!program.images.count(it->second)){it=resources.erase(it);}else{++it;}
   }
   for(auto it=program.linearAlternative.begin();it!=program.linearAlternative.end();){
    if(!program.images.count(it->first)||!program.images.count(it->second)){it=program.linearAlternative.erase(it);}else{++it;}
   }
   pending.resize(images);program.rules.resize(rules);program.ini.resize(ini);
   skipped.push_back(section+"："+e.what());
  }
 }
 std::string image(const std::string& path,unsigned w,unsigned h,bool linear,bool circle=false,float aspect=0,
                   const texdiag::ModTexture* prepared=nullptr,const Json* row=nullptr,
                   const std::shared_ptr<const SkinImageFile>& source={}){
  const auto& storage=source?source:file;
  const auto key=std::make_tuple(storage->dir,path,linear);
  if(!aspect){
   auto found=resources.find(key);
   if(found!=resources.end())return found->second;
  }
  validateImage(*storage,path,w,h);
  const auto name="resourcegibox"+std::to_string(program.images.size());
  std::array<unsigned,3> ids{};
  const auto variants=row?gpuTextureVariants(*row):std::vector<GpuTextureVariant>{};
  for(unsigned i=0;i<(aspect?3u:1u);i++){
   ids[i]=unsigned(imageBase+pending.size());
   const auto edge=std::max(w,h);
   const auto bytes=aspect?textureBytes(edge,edge,textureMipCount(edge,edge)):textureBytes(w,h,textureMipCount(w,h));
   pending.push_back({storage,TexRef{w,h,0,bytes},linear,path,circle,aspect,int(i)});
   pending.back().ref.gpu=variants;
   if(prepared){
    auto& asset=pending.back();asset.mipFile=prepared->mipFile;asset.blocks=prepared->blocks;
    asset.ref.mips=prepared->mips;asset.ref.color=prepared->color;
    asset.ref.gpu=prepared->gpu;
    asset.label=prepared->resource;
   }
  }
  if(!aspect){ids.fill(ids[0]);resources.emplace(key,name);}
  program.images[name].push_back(ids);
  return name;
 }
 TextureRoute pcTextureRoute(const texdiag::PcPart& part,const pcdb::DeviceMap& android){
  TextureRoute route;
  route.ib=vkcap::drawHash(part.ib);
  require(route.ib&&part.submesh<part.indexes.size(),"PC 贴图对应的部件缺少原始 IB 或绘制起点");
  auto counts=part.counts;
  if(counts.size()!=part.indexes.size()){
   const auto* found=android.find(part.ib);
   require(found&&pcdb::startsEqual(found->subs,part.indexes),"PC 贴图缺少可验证的索引数量");
   counts.clear();
   for(auto start:part.indexes){
    auto sub=std::find_if(found->subs.begin(),found->subs.end(),[&](const auto& row){return row.first==start;});
    counts.push_back(sub->second);
   }
  }
  uint64_t end=0;
  for(size_t i=0;i<counts.size();i++){end=std::max(end,part.indexes[i]+counts[i]);}
  route.semantic=true;route.first=part.indexes[part.submesh];route.count=counts[part.submesh];
  require(route.count>0&&end<=UINT32_MAX,"PC 贴图的绘制布局无效");
  route.total=uint32_t(end);
  return route;
 }
 void originalIni(const Json& doc,const texdiag::TextureMod& parsed,const LibraryPacks& libraries){
  if(doc.at("gpuIni").type==Json::Null)return;
  importRule("原始 INI",[&]{
   require(jstr(doc,"gpuIni",32)=="source.ini","INI 路径无效");
   TextureProgram::Original original;
   original.files.push_back({texdiag::str(doc,"gpuNamespace"),text(file->dir+"/source.ini")});
   const auto& includes=doc.at("gpuIncludes");
   if(includes.type!=Json::Null){
    require(includes.type==Json::Array&&includes.array.size()<32,"INI 辅助列表无效");
    size_t bytes=original.files.front().text.size();
    std::set<std::string> paths;
    for(const auto& row:includes.array){
     const auto filename="source-"+std::to_string(original.files.size())+".ini";
     require(jstr(row,"file",32)==filename,"INI 辅助文件名无效");
     auto path=jstr(row,"path",512);
     require(!path.empty()&&paths.insert(migoto::lower(path)).second,"INI 辅助路径重复或为空");
     auto contents=text(file->dir+"/"+filename);bytes+=contents.size();
     require(bytes<=2u<<20,"INI 辅助文件过大");
     const auto name=texdiag::str(row,"namespace");
     original.files.push_back({name.empty()?std::move(path):name,std::move(contents)});
    }
   }
   if(doc.at("gpuOrder").type!=Json::Null){
    std::vector<migoto::IniFile> ordered;
    std::set<size_t> used;
    for(const auto& row:jarr(doc,"gpuOrder",1,32)){
     const auto index=size_t(jnum(row,0,original.files.size()-1,"合集 INI 排序条目无效"));
     require(used.insert(index).second,"合集 INI 排序条目重复");
     ordered.push_back(original.files[index]);
    }
    require(ordered.size()==original.files.size(),"合集 INI 文件不完整");
    original.files.swap(ordered);
   }
   original.mainNs=texdiag::str(doc,"gpuNamespace");
   for(const auto& source:original.files){original.appKeyFiles.push_back(source.path);}
   std::set<std::string> needed,available;
   std::map<std::string,const IniLibraries*> componentPaths;
   for(const auto& pack:libraries){available.insert(pack.namespaces.begin(),pack.namespaces.end());}
   auto findDependencies=[&](const auto& source){
    for(const auto& ns:available){if(referencesLibrary(source.text,ns)){needed.insert(ns);}}
   };
   for(const auto& source:original.files){findDependencies(source);}
   const bool texFx=std::any_of(original.files.begin(),original.files.end(),[](const auto& f){return usesTexFx(f.text);});
   const auto effects=texFx?texFxEffects(libraries):nullptr;
   if(effects){needed.erase("texfx");original.shaderRegex=true;}
   size_t previous=0;
   while(previous!=needed.size()){
    previous=needed.size();
    for(const auto& pack:libraries){
     for(const auto& source:pack.files){if(needed.count(source.ns)){findDependencies(source.ini);}}
    }
    if(effects){needed.erase("texfx");}
   }
   if(effects){original.files.insert(original.files.end(),effects->begin(),effects->end());}
   if(effects||!needed.empty()){original.publicIni=publicIniProgram(sharedDir,libraries);}
   migoto::IniSet included;
   if(!needed.empty()){for(const auto& file:original.files){included.add(file);}}
   for(const auto& pack:libraries){
    bool used=false;
    for(const auto& source:pack.files){
     if(!needed.count(source.ns))continue;
     if(original.publicIni&&std::none_of(original.publicIni->files.begin(),original.publicIni->files.end(),[&](const auto& f){
      return f.path==source.ini.path&&f.text==source.ini.text;
     })){
      skipped.push_back(source.ini.path+"：与已加载的公共组件重复");
      continue;
     }
     const auto duplicate=std::find_if(original.files.begin(),original.files.end(),[&](const auto& existing){
      return existing.text==source.ini.text||migoto::lower(existing.path)==migoto::lower(source.ini.path);
     });
     if(duplicate!=original.files.end()){
      if(&pack!=&libraries.front()&&duplicate->text!=source.ini.text){
       skipped.push_back(source.ini.path+"：扩展组件的路径与已加载的 INI 重复");
      }
      continue;
     }
     if(&pack!=&libraries.front()){
      migoto::IniSet external;external.add(source.ini);
      const auto conflicts=std::any_of(external.sections.begin(),external.sections.end(),[&](const auto& section){
       return !section.second.ns.empty()&&included.sections.count(section.first)!=0;
      });
      if(conflicts){
       skipped.push_back(source.ini.path+"：扩展组件的段与已加载的 INI 重复");
       continue;
      }
     }
     componentPaths.emplace(source.ini.path,&pack);
     original.files.push_back(source.ini);
     included.add(source.ini);
     used=true;
    }
    if(used){skipped.insert(skipped.end(),pack.errors.begin(),pack.errors.end());}
   }
   addGimiTextureApi(original.files);
   addBuiltInShaders(original.files);
   for(const auto& symbol:unresolvedPublic(original.files,original.publicIni?&original.publicIni->declarations:nullptr)){
    skipped.push_back("缺少公共库符号 "+symbol+"，请在「第三方公共库」中安装提供它的组件");
   }
   migoto::Engine verifier;verifier.load(original.files,true);
   const auto declaredKeys=verifier.ini.withPrefix("Key");
   if(std::none_of(declaredKeys.begin(),declaredKeys.end(),[&](const auto* key){
    return std::find(original.appKeyFiles.begin(),original.appKeyFiles.end(),key->path)!=original.appKeyFiles.end();
   })){original.appKeyFiles.clear();}
   const auto indexDescriptions=[&](const auto& source,auto& target){
    for(const auto& [anchor,rules]:source){
     if(std::any_of(rules.begin(),rules.end(),[&](const auto& rule){
      const auto* section=verifier.ini.find(rule.name);
      return section&&!componentPaths.count(section->path);
     })){target.insert(anchor);}
    }
   };
   indexDescriptions(verifier.sampledOverrides,original.sampledWidths);
   indexDescriptions(verifier.heightOverrides,original.sampledHeights);
   indexDescriptions(verifier.formatOverrides,original.sampledFormats);
   indexDescriptions(verifier.bufferOverrides,original.bufferSizes);
   indexDescriptions(verifier.bufferBindOverrides,original.bufferBindings);
   if(const auto* present=verifier.ini.find("present")){
    original.presentPre=std::any_of(present->lines.begin(),present->lines.end(),[&](const auto& line){
     return !componentPaths.count(line.file)&&!migoto::startsWith(migoto::lower(line.key),"post ");
    });
   }
   for(const auto& diagnostic:verifier.diag.list){
    if(diagnostic.level==migoto::Diagnostic::Notice)continue;
    throw std::runtime_error("当前 Vulkan 解释器不支持 "+diagnostic.where+" "+diagnostic.message);
   }
   for(const auto& diagnostic:verifier.diag.list){
    if(!needed.empty()||diagnostic.message.find("找不到外部命令列表")==0||diagnostic.message.find("找不到 INI 资源")==0){
     if(skipped.size()>=32)break;
     skipped.push_back(diagnostic.where+"："+diagnostic.message);
    }
   }
   std::set<std::string> packedHashes;
   const auto& packed=doc.at("diag").at("packedHashes");
   if(packed.type==Json::Array){
    for(const auto& row:packed.array){if(row.type==Json::String)packedHashes.insert(row.string);}
   }
   size_t unmappedShaderOverrides=0;
   for(const auto& source:verifier.ini.sections){
    const auto& section=source.second;
    if(!section.lines.empty()&&section.lines.front().file.empty()){original.mainNs=section.lines.front().ns;}
    const bool texture=migoto::istarts(section.name,"TextureOverride"),shader=migoto::istarts(section.name,"ShaderOverride");
    if(!texture&&!shader)continue;
    // Public observation has one owner even when several MODs import the library.
    if(original.publicIni&&componentPaths.count(section.path)){
     if(original.publicIni->observedSections.count(source.first))continue;
     if(original.publicIni->filterSections.count(source.first)){
      original.publicOverrides.insert(section.name);continue;
     }
    }
    std::string hash,match,filter;
    for(const auto& line:section.lines){
     const auto key=migoto::lower(line.key);
     if(key=="hash"){hash=migoto::lower(line.val);}
     if(key=="match_vulkan"){match=migoto::lower(line.val);}
     if(key=="filter_index"){filter=line.val;}
    }
    if(texture&&packedHashes.count(hash))continue;
    if(shader&&match.empty()&&componentPaths.count(section.path)){
     ++unmappedShaderOverrides;continue;
    }
    const auto provider=componentPaths.find(section.path);
    if(texture&&provider!=componentPaths.end()&&provider->second==&libraries.front()&&match.empty()){
     ++unmappedShaderOverrides;continue;
    }
    if(texture&&componentPaths.count(section.path)){original.publicOverrides.insert(section.name);}
    if(texture&&match.empty()){
     if(hash.empty())continue; // Hashless rules were registered by description, or diagnosed by the INI parser.
     const auto id=vkcap::drawHash(hash);
     if(!id&&componentPaths.count(section.path))continue;
     require(bool(id),"TextureOverride 的 hash 无效");
     original.hashes.insert(*id);
    }
    if(shader||!match.empty()){
     try{
      Json row;row.type=Json::Object;
      std::optional<uint32_t> textureHash;
      if(texture&&migoto::istarts(match,"texture:")){
       const auto comma=match.find(',');
       textureHash=vkcap::drawHash(migoto::trim(match.substr(8,comma==match.npos?comma:comma-8)));
       require(bool(textureHash),"Vulkan 纹理 hash 无效");
       match=comma==match.npos?"":migoto::trim(match.substr(comma+1));
      }
      Json matchField;matchField.type=Json::String;matchField.string=match;
      row.object.emplace("matchVulkan",std::move(matchField));
      const std::map<std::string,std::string> ranges={
       {"match_first_index","first"},{"match_index_count","indexCount"},{"match_first_vertex","firstVertex"},
       {"match_vertex_count","vertexCount"},{"match_first_instance","firstInstance"},{"match_instance_count","instances"},
       {"match_base_vertex","baseVertex"}};
      for(const auto& line:section.lines){
       const auto field=ranges.find(migoto::lower(line.key));
       if(field==ranges.end())continue;
       int64_t value=0;const auto parsedValue=std::from_chars(line.val.data(),line.val.data()+line.val.size(),value);
       require(parsedValue.ec==std::errc{}&&parsedValue.ptr==line.val.data()+line.val.size(),"Vulkan 资源规则需要精确绘制范围");
       Json number;number.type=Json::Number;number.number=double(value);
       row.object.emplace(field->second,number);
      }
      auto route=textureRoute(row,false,bool(textureHash));
      if(shader){
       require(std::any_of(route.terms.begin(),route.terms.end(),[](const auto& term){
        return term.slot.kind==vkcap::ResourceKind::Shader;
       }),"ShaderOverride 需要已验证的 Vulkan Shader hash");
       if(!filter.empty()){
        char* end=nullptr;const auto value=std::strtof(filter.c_str(),&end);
        require(end==filter.c_str()+filter.size()&&std::isfinite(value),"ShaderOverride 的 filter_index 无效");
        original.shaderFilters.emplace(section.name,value);
        const auto& commands=*verifier.lists.at(migoto::lower(section.name));
        if(commands.pre.commands.empty()&&commands.post.commands.empty()){
         original.filterOnlyShaders.insert(section.name);
        }
       }
       original.shaders.emplace_back(section.name,std::move(route));
      }else{
       const auto id=vkcap::drawHash(hash);require(bool(id),"TextureOverride 的 hash 无效");
       const auto primary=std::find_if(route.terms.begin(),route.terms.end(),[](const auto& term){
        return term.slot.kind==vkcap::ResourceKind::Texture||term.slot.kind==vkcap::ResourceKind::Vertex||
               term.slot.kind==vkcap::ResourceKind::Index||term.slot.kind==vkcap::ResourceKind::Constant;
       });
       require(textureHash||(primary!=route.terms.end()&&!primary->slot.element),"TextureOverride 需要实际绑定的纹理、VB、IB 或常量缓冲区");
       const auto slot=textureHash?vkcap::ResourceSlot{vkcap::ResourceKind::Texture}:primary->slot;
       original.overrides.push_back({*id,section.name,std::move(route),slot,textureHash});
      }
     }catch(const std::exception& e){skipped.push_back(section.name+"："+e.what());}
    }
   }
   require(original.presentPre||!original.hashes.empty()||original.descriptorMatches()||!original.shaders.empty()||!original.overrides.empty(),"没有可直接匹配的资源命令");
   if(unmappedShaderOverrides){
    skipped.push_back("公共组件 "+std::to_string(unmappedShaderOverrides)+" 条资源或 Shader 覆盖缺少经验证的 Vulkan 选择器");
   }
   auto compiled=readGraphicsStages(file->dir,doc,skipped);
   for(const auto& [name,section]:verifier.ini.sections){
    if(!migoto::customShaderSection(name))continue;
    const auto path=componentPaths.find(section.path);
    const auto* provider=path==componentPaths.end()?nullptr:path->second;
    auto shader=provider?libraryShader(*provider,name,section,provider==&libraries.front()):
     parseCustomShader(name,section,doc.at("gpuShaderVersion").number==1?&compiled:nullptr);
    original.customShaders.emplace(name,std::move(shader));
   }
   original.computeImages=usesWritableImages(original.customShaders);
   original.iniParamTexture=std::any_of(original.customShaders.begin(),original.customShaders.end(),[](const auto& entry){
    const auto& shader=*entry.second;
    for(const auto& stage:{shader.vertex,shader.fragment,shader.compute}){
     if(stage&&std::any_of(stage->bindings.resources.begin(),stage->bindings.resources.end(),[](const auto& row){
      return customShader::iniParamsBinding(row.first.second,row.second);
     })){return true;}
    }
    return false;
   });
   auto resource=[&](const std::string& name){
    auto found=verifier.resources.find(name);
    if(found==verifier.resources.end()&&!original.mainNs.empty()){
     std::string key;
     if(migoto::namespacedSection(name,original.mainNs,key)){found=verifier.resources.find(migoto::lower(key));}
    }
    return found;
   };
   readShaderDeclarations(original,verifier.resources,skipped);
   readInlineBuffers(original,verifier.resources);
   auto owns=[&](const migoto::ResourceDef& definition,const IniLibraries* provider){
    const auto it=componentPaths.find(definition.path);
    return provider?it!=componentPaths.end()&&it->second==provider:it==componentPaths.end();
   };
   auto addResources=[&](const Json& manifest,const texdiag::TextureMod& pack,
                         const std::shared_ptr<const SkinImageFile>& storage,const IniLibraries* provider){
   const auto& buffers=manifest.at("gpuBuffers");
   if(buffers.type==Json::Array&&buffers.array.size()<=128){
    uint64_t bytes=0;
    for(size_t i=0;i<buffers.array.size();i++){
     const auto& row=buffers.array[i];
     const auto name=texdiag::str(row,"resource");
     importRule(name,[&]{
      const auto definition=resource(name);
      if(provider&&definition==verifier.resources.end())return;
      require(definition!=verifier.resources.end(),"没有对应的 INI Resource");
      if(!owns(definition->second,provider))return;
      const auto& fields=definition->second.values;
      auto value=[&](const char* key){
       const auto at=fields.find(key);
       return at==fields.end()?std::string{}:migoto::lower(migoto::trim(at->second));
      };
      const auto type=value("type");
      require(type.empty()||type=="buffer","不是普通 Buffer 资源");
      require(!value("filename").empty()&&value("data").empty()&&value("array").empty()&&value("byte_width").empty(),
              "独立缓冲区需要完整文件数据");
      auto format=value("format");
      if(migoto::startsWith(format,"dxgi_format_")){format.erase(0,12);}
      auto geometry=std::make_shared<IniGeometry>();
      if(format=="r16_uint"||format=="57"){geometry->indexWidth=2;}
      if(format=="r32_uint"||format=="42"){geometry->indexWidth=4;}
      if(!format.empty()&&format!="unknown"&&format!="0"){
       geometry->typedFormat=iniTypedFormat(format);
       require(geometry->typedFormat!=VK_FORMAT_UNDEFINED,"资源格式尚无已验证的 Vulkan 对应");
      }
      const auto stride=value("stride");
      if(!stride.empty()){
       const auto parsed=std::from_chars(stride.data(),stride.data()+stride.size(),geometry->stride);
       require(parsed.ec==std::errc{}&&parsed.ptr==stride.data()+stride.size()&&geometry->stride>0&&geometry->stride<=2048,
               "顶点 stride 无效");
      }else{geometry->stride=vertexFormatBytes(geometry->typedFormat);}
      geometry->texels=geometry->stride&&geometry->stride==vertexFormatBytes(geometry->typedFormat);
      require(!geometry->indexWidth||geometry->indexWidth==geometry->stride,
              "缺少已验证的 stride 或 R16_UINT / R32_UINT");
      const auto size=texdiag::num(row,"bytes",0);
      const auto filename="buffers/"+std::to_string(i)+".bin";
      require(texdiag::str(row,"file")==filename&&size>0&&size<=16<<20&&
              (!geometry->stride||size%geometry->stride==0)&&bytes+uint64_t(size)<=32u<<20&&!original.buffers.count(definition->first),
              "独立缓冲区文件或字节数无效");
      if(provider){
       const auto cached=provider->buffers.find(filename);
       if(cached!=provider->buffers.end()){
        bytes+=size;original.buffers.emplace(definition->first,cached->second);return;
       }
      }
      geometry->bytes=read(storage->dir+"/"+filename,size_t(size));
      require(geometry->bytes.size()==uint64_t(size),"独立缓冲区数据不完整");
      auto shared=internIniGeometry(std::move(geometry));
      if(provider){provider->buffers.emplace(filename,shared);}
      bytes+=size;
      original.buffers.emplace(definition->first,std::move(shared));
     });
    }
   }
   for(const auto& asset:pack.textures){
    auto found=resource(asset.resource);
    if(found==verifier.resources.end()||!owns(found->second,provider))continue;
    const bool linear=std::any_of(pack.doc.rules.begin(),pack.doc.rules.end(),[&](const auto& rule){
     return std::any_of(rule.textures.begin(),rule.textures.end(),[&](const auto& binding){
      return binding.resource==asset.resource&&(binding.role=="lightmap"||binding.role=="normal");
     });
    });
    original.images.emplace(found->first,image(asset.file,asset.width,asset.height,linear,false,0,&asset,nullptr,storage));
   }
   };
   addResources(doc,parsed,file,nullptr);
   for(const auto& pack:libraries){
    if(std::any_of(componentPaths.begin(),componentPaths.end(),[&](const auto& entry){return entry.second==&pack;})){
     addResources(pack.manifest,pack.parsed,pack.storage,&pack);
    }
   }
   if(original.publicIni){
    const auto fromPublic=[&](const auto& definition,const std::string& path){
     return definition!=verifier.resources.end()&&componentPaths.count(definition->second.path)&&
            migoto::lower(definition->second.path)==migoto::lower(path);
    };
    for(const auto& [name,buffer]:original.publicIni->buffers){
     const auto definition=resource(name);
     if(fromPublic(definition,buffer.definition)){original.buffers.emplace(definition->first,buffer.asset);}
    }
    for(const auto& [name,image]:original.publicIni->images){
     const auto definition=resource(name);
     if(!fromPublic(definition,image.definition)||original.images.count(definition->first))continue;
     const auto resourceName="resourcegibox"+std::to_string(program.images.size());
     const auto id=unsigned(imageBase+pending.size());
     pending.push_back(image.asset);
     program.images[resourceName].push_back({id,id,id});
     original.images.emplace(definition->first,resourceName);
    }
   }
   require(!needed.empty()||!original.images.empty()||!original.buffers.empty()||!original.customShaders.empty(),"没有可用的 INI 资源文件");
   original.usesLibraries=!needed.empty();
   for(const auto& [dst,src]:verifier.copySources){
    const auto input=original.images.find(src);
    if(input==original.images.end()||verifier.copySources.count(src)||
       !verifier.resources.at(dst).values.empty()||original.images.count(dst))continue;
    const auto id=program.images.at(input->second).front()[0];
    auto asset=pending.at(id-imageBase);
    // Upload a distinct immutable destination through the normal transfer/fence path.
    asset.copyTarget=dst;asset.label=dst;
    const auto copyId=unsigned(imageBase+pending.size());
    pending.push_back(std::move(asset));
    const auto key="resourcegibox"+std::to_string(program.images.size());
    program.images[key].push_back({copyId,copyId,copyId});
    const auto prepared="@copy:"+dst;
    original.images.emplace(prepared,key);
    original.copies.emplace(dst,prepared);
   }
   // Compile only unconditional, side-effect-free this bindings. Other lists use the full interpreter.
   if(original.overrides.empty()&&original.shaders.empty()&&verifier.globals.empty()&&verifier.keys.empty()&&
      std::all_of(verifier.lists.begin(),verifier.lists.end(),[](const auto& item){
       const auto& list=*item.second;
       return migoto::istarts(list.name,"TextureOverride")||(list.pre.commands.empty()&&list.post.commands.empty());
      })){
    std::map<uint32_t,unsigned> rules;
    for(const auto& [hash,overrides]:verifier.overrides){
     if(overrides.size()!=1)break;
     const auto& rule=overrides.front();
     const auto& list=*rule.list;
     if(rule.drawMatch||!rule.vulkanMatch.empty()||list.pre.commands.size()!=1||!list.post.commands.empty()||
        list.pre.commands.front()->kind()!=migoto::Kind::Bind)break;
     const auto& command=static_cast<const migoto::Bind&>(*list.pre.commands.front());
     if(command.dst!="this"||command.options!=migoto::CopyReference)break;
     const auto resource=original.images.find(command.src);
     if(resource==original.images.end())break;
     const auto& images=program.images.at(resource->second);
     if(images.size()!=1)break;
     rules.emplace(hash,images.front()[0]);
    }
    if(rules.size()==original.hashes.size()){original.staticTextures=std::move(rules);}
   }
   if(original.publicIni){
    original.files.erase(std::remove_if(original.files.begin(),original.files.end(),[](const auto& f){return f.library;}),
                         original.files.end());
   }
   program.original=std::move(original);
  });
 }
 void textureOnly(const Json& doc,const pcdb::Db& pc,const pcdb::DeviceMap& android,const LibraryPacks& libraries={}){
  auto parsed=texdiag::parseMod(text(file->dir+"/texture.json"),file->dir);
  require(parsed.generation==file->generation,"读取时纯贴图包已变化");
  if(!pc.empty()){texdiag::annotate(parsed.doc,pc);}
  program.vars=parsed.vars;program.defaults=parsed.defaults;
  if(!program.defaults.empty()){
   program.ini+="[Constants]\n";
   for(const auto& entry:program.defaults){
    require(migoto::validVariableName(entry.first),"INI 变量名无效");
    bool persist=false;
    for(const auto& source:doc.at("diag").at("variables").array){
     if(texdiag::str(source,"name")==entry.first){persist=source.at("persist").boolean;break;}
    }
    program.ini+=std::string(persist?"global persist ":"global ")+entry.first+" = "+std::to_string(entry.second)+"\n";
   }
  }
  const auto constants=program.ini;
  originalIni(doc,parsed,libraries);
  auto rules=parsed.doc.rules;
  std::stable_sort(rules.begin(),rules.end(),[](const auto& a,const auto& b){return std::tie(a.priority,a.section)<std::tie(b.priority,b.section);});
  auto append=[&](const texdiag::Rule& rule,TextureRoute route,const std::string& semanticRole){
   require(rule.kind!="glider-owner"||!route.terms.empty(),"按角色换翼需要已验证的 Vulkan 绘制上下文");
   if(route.ib&&route.first>=0){
    for(const auto& other:rules){
     if(other.hash==rule.hash&&other.first>route.first&&(route.limit<0||other.first<route.limit)){route.limit=other.first;}
    }
   }
   std::string body;
   std::set<std::string> usedImages;
   for(const auto& binding:rule.textures){
    require(binding.condition.find_first_of("\r\n")==binding.condition.npos,"INI 条件中有换行");
    std::string target=binding.slot;
    const auto& roleName=semanticRole.empty()?binding.role:semanticRole;
    if(route.semantic||target.rfind("resource",0)==0){
     const auto role=roleName=="diffuse"?0:roleName=="lightmap"?1:roleName=="normal"?2:roleName=="ramp"?3:-1;
     require(role>=0,"贴图角色没有可用的安卓着色器绑定");
     target="ps-t"+std::to_string(20+role);
    }else if(target=="this"){require(route.thisBinding!=~0u,"this 缺少唯一的采样纹理");}
    else{
     require(target.rfind("ps-t",0)==0,"纯贴图只接受像素纹理绑定");
     unsigned n=~0u;const auto result=std::from_chars(target.data()+4,target.data()+target.size(),n);
     require(result.ec==std::errc{}&&result.ptr==target.data()+target.size()&&n<tintBindings,"纹理 binding 超限");
    }
    std::string resource="null";
    if(!binding.resource.empty()){
     const auto at=std::find_if(parsed.textures.begin(),parsed.textures.end(),[&](const auto& entry){return entry.resource==binding.resource;});
     require(at!=parsed.textures.end(),"转换包缺少贴图 "+binding.resource);
     resource=image(at->file,at->width,at->height,roleName=="lightmap"||roleName=="normal",false,0,&*at);
     if(roleName=="ramp"){program.linearAlternative[resource]=image(at->file,at->width,at->height,true,false,0,&*at);}
     usedImages.insert(resource);
    }
    if(!binding.condition.empty()){body+="if "+binding.condition+"\n";}
    body+=target+" = "+resource+"\n";
    if(!binding.condition.empty()){body+="endif\n";}
   }
   std::string check=constants+"[TextureOverrideTrial]\nhash = 10000000\n"+body;
   for(const auto& imageName:usedImages){check+="["+imageName+"]\n";}
   migoto::Engine checker;checker.load({{"",check}});
   require(!checker.diag.count(migoto::Diagnostic::Warning)&&!checker.diag.count(migoto::Diagnostic::Error)&&
           !checker.diag.count(migoto::Diagnostic::Limitation),"INI 贴图命令或条件无法执行");
   appendTextureRule(program,std::move(route),body);
  };
  const auto& descriptors=doc.at("diag").at("rules").array;
  for(const auto& rule:rules){
   if(rule.textures.empty())continue;
   if(!rule.draws.empty()){
    skipped.push_back(rule.section+"：纯贴图段含几何绘制");continue;
   }
   const bool textureTarget=std::all_of(rule.textures.begin(),rule.textures.end(),[](const auto& binding){return binding.slot=="this";});
   if(rule.kind=="hash-unknown"&&program.original){
    const auto hash=vkcap::drawHash(rule.hash);
    if(hash&&program.original->hashes.count(*hash))continue;
   }
   if(rule.gpu.empty()&&rule.kind=="hash-unknown"&&!rule.pcHasIb&&!rule.pcTextures.empty()&&
      textureTarget){
    for(const auto& use:rule.pcTextures){
     importRule(rule.section+" / "+use.component+" "+use.role,[&]{append(rule,pcTextureRoute(use,android),use.role);});
    }
    continue;
   }
   importRule(rule.section,[&]{
    const auto entry=std::find_if(descriptors.begin(),descriptors.end(),[&](const auto& source){return texdiag::str(source,"section")==rule.section;});
    require(entry!=descriptors.end(),"纯贴图绘制规则缺失");
    append(rule,textureRoute(*entry,rule.kind=="glider-owner"),{});
   });
  }
 }
 void uiImage(const Json& doc){
  require(jstr(doc,"format",64)=="gibox-profile-images"&&juint(doc,"version",1,1)==1,"头像和名片格式无效");
  for(const auto* role:profileRoles){
   const auto& row=doc.at(role);if(row.type==Json::Null)continue;
   importRule(role,[&]{
    const std::string path=std::string("images/")+role+".rgba";
    require(jstr(row,"file",64)==path,"头像或名片路径无效");
    auto route=textureRoute(row.at("vulkan"),true);
    const bool avatar=std::strcmp(role,"avatar")==0;
    route.ui=avatar?vkcap::AvatarTexture:vkcap::NamecardTexture;
    auto ref=image(path,juint(row,"width",1,2048),juint(row,"height",1,2048),jbool(row,"linear",false),avatar,0,nullptr,&row);
    appendTextureRule(program,std::move(route),"this = "+ref+"\n");
   });
  }
 }
 void loading(const Json& doc){
  require(jstr(doc,"format",64)=="gibox-loading-images"&&juint(doc,"version",1,1)==1,"加载图片格式无效");
  const auto& hide=doc.at("vulkanHide");
  const bool initiallyHidden=jbool(doc,"hideUi",false);
  require(!initiallyHidden||(hide.type==Json::Array&&!hide.array.empty()),"隐藏加载提示需要单独的已验证绘制规则");
  const auto& vk=doc.at("vulkan");
  auto route=textureRoute(vk,true);
  route.ui=vkcap::LoadingTexture;
  const auto& ratio=vk.at("aspect");
  require(ratio.type==Json::Number&&ratio.number>=.25&&ratio.number<=4,"加载背景比例无效");
  const float aspect=float(ratio.number);
  std::vector<std::array<unsigned,3>> frames;
  std::string resource;
  for(const auto& row:jarr(doc,"images",1,64)){
   const auto path=jstr(row,"file",64);
   require(path.size()>12&&path.rfind("images/",0)==0&&path.substr(path.size()-5)==".rgba"&&
           path.find_first_not_of("0123456789",7)==path.size()-5,"加载图片路径无效");
   if(resource.empty()){
    resource=image(path,juint(row,"width",1,2048),juint(row,"height",1,2048),false,false,aspect,nullptr,&row);
    frames=std::move(program.images.at(resource));
   }else{
    const auto w=unsigned(juint(row,"width",1,2048)),h=unsigned(juint(row,"height",1,2048)),edge=std::max(w,h);
    std::array<unsigned,3> ids{};
    const auto variants=gpuTextureVariants(row);
    for(unsigned i=0;i<ids.size();i++){
     ids[i]=unsigned(imageBase+pending.size());
     pending.push_back({file,TexRef{w,h,0,textureBytes(edge,edge,textureMipCount(edge,edge)),1,TextureColor::Role,variants},false,path,false,aspect,int(i)});
    }
    frames.push_back(ids);
   }
  }
  program.images[resource]=std::move(frames);program.loading=true;
  if(hide.type==Json::Array&&!hide.array.empty()){
   program.defaults["$skip_ui"]=initiallyHidden?1:0;program.vars["$skip_ui"]={0,1};
   program.ini+=std::string("[Constants]\nglobal $skip_ui = ")+(initiallyHidden?"1\n":"0\n");
   for(const auto& ui:hide.array){appendTextureRule(program,textureRoute(ui,true),"if $skip_ui\nhandling = skip\nendif\n");}
  }
  appendTextureRule(program,std::move(route),"this = "+resource+"\n");
 }
};
bool pcDrawLayout(const pcdb::Component& pc,unsigned avatar,const pcdb::Mesh& mesh){
 if(avatar==1||pc.avatar!=avatar||!pcdb::startsEqual(mesh.subs,pc.indexes))return false;
 if(pc.counts.empty())return true;
 if(pc.counts.size()!=pc.indexes.size())return false;
 for(size_t i=0;i<pc.indexes.size();i++)
  if(std::none_of(mesh.subs.begin(),mesh.subs.end(),[&](const auto& sub){return sub.first==pc.indexes[i]&&sub.second==pc.counts[i];}))return false;
 return true;
}
std::set<uint32_t> pcSkinHashes(const PartSummary& part,const LogicSpec& logic,const pcdb::Mesh& mesh,
                                const pcdb::DeviceMap& device,const pcdb::Db& pc,unsigned avatar){
 std::map<std::string,std::set<size_t>> slots;
 std::set<std::string> conflicts;
 auto accept=[&](const std::string& ib,size_t slot,int64_t first,int64_t count){
  if(slot>=mesh.subs.size()||(first<0?mesh.subs.size()!=1:first!=mesh.subs[slot].first)||
     (count>=0&&count!=mesh.subs[slot].second)){conflicts.insert(ib);return;}
  slots[ib].insert(slot);
 };
 if(std::any_of(part.sourceDraws.begin(),part.sourceDraws.end(),[](const auto& rule){return !rule.gpu.empty();}))return {};
 for(const auto& rule:part.sourceDraws)accept(rule.ib,rule.slot,rule.first,rule.count);
 if(part.sourceDraws.empty()){
  for(const auto& pass:logic.passes){
   const auto ib=pass.bindings.find("ib");if(ib==pass.bindings.end())continue;
   const auto first=pass.call.find("first_index"),count=pass.call.find("index_count");
   const auto value=first==pass.call.end()?-1.0:double(first->second);
   const auto n=count==pass.call.end()?-1.0:double(count->second);
   if(value>model::maxIndices||value< -1||value!=std::floor(value)||n>model::maxIndices||n< -1||n!=std::floor(n))continue;
   const auto sub=std::find_if(mesh.subs.begin(),mesh.subs.end(),[&](const auto& row){return row.first==value;});
   if(sub==mesh.subs.end()&&(value!=-1||mesh.subs.size()!=1))continue;
   char hash[9];std::snprintf(hash,sizeof hash,"%08x",ib->second);
   accept(hash,value<0?0:size_t(sub-mesh.subs.begin()),int64_t(value),int64_t(n));
  }
 }
 std::set<uint32_t> result;
 for(const auto& entry:slots){
  if(entry.second.size()!=mesh.subs.size()||conflicts.count(entry.first))continue;
  if(const auto* mapped=device.find(entry.first)){
   if(mapped->subs!=mesh.subs||mapped->vertices!=mesh.vertices||meshName(mapped->mesh)!=meshName(mesh.mesh)||
      pcdb::lower(mapped->avatar.empty()?mapped->owner:mapped->avatar)!=pcdb::lower(mesh.avatar.empty()?mesh.owner:mesh.avatar)||
      (mapped->bones&&mesh.bones&&mapped->bones!=mesh.bones))continue;
  }else{
   if(part.sourceDraws.empty())continue;
   const auto found=pc.byIb.find(entry.first);
   if(found==pc.byIb.end()||std::none_of(found->second.begin(),found->second.end(),[&](auto i){return pcDrawLayout(pc.comps[i],avatar,mesh);}))continue;
  }
  if(auto hash=vkcap::drawHash(entry.first))result.insert(*hash);
 }
 return result;
}
std::vector<SourceDraw> legacyIniDraws(const ModelFile& model){
 // Old single-part conversions may have recorded their exact source draws in the logic program.
 if(model.parts.size()!=1)return {};
 std::map<uint32_t,std::map<int64_t,const LogicSpec::Pass*>> byHash;
 for(const auto& pass:model.logic.passes){
  const auto ib=pass.bindings.find("ib");if(ib==pass.bindings.end())continue;
  const auto first=pass.call.find("first_index");
  const double n=first==pass.call.end()?-1.0:double(first->second);
  if(n< -1||n>model::maxIndices||n!=std::floor(n)||!byHash[ib->second].emplace(int64_t(n),&pass).second)return {};
 }
 if(byHash.size()!=1)return {};
 const auto& entry=*byHash.begin();char hash[9];std::snprintf(hash,sizeof hash,"%08x",entry.first);
 std::vector<SourceDraw> out;std::set<unsigned> used;
 for(const auto& row:entry.second){
  const auto& p=*row.second;const auto tail=p.name.empty()?' ':p.name.back();
  const auto slot=tail>='A'&&tail<='Z'?unsigned(tail-'A'):unsigned(out.size());
  const auto count=p.call.find("index_count");const double n=count==p.call.end()?-1.0:double(count->second);
  if(slot>=model::maxSlot||!used.insert(slot).second||n< -1||n==0||n>model::maxIndices||n!=std::floor(n))return {};
  out.push_back({hash,slot,row.first,int64_t(n)});
 }
 for(const auto& row:model.parts.front().draws)if(row.sub.count&&!used.count(row.row.slot))return {};
 return out;
}
SkinLogicPass findSkinLogicPass(const LogicSpec& logic,const SourceDraw& draw){
 const auto hash=vkcap::drawHash(draw.gpu.empty()?draw.ib:draw.logicIb);
 if(!hash)return {};
 const LogicSpec::Pass* selected=nullptr;
 for(const auto& pass:logic.passes){
  if(!logic.parts.count(pass.name))continue;
  const auto ib=pass.bindings.find("ib");
  if(ib==pass.bindings.end()||ib->second!=*hash)continue;
  const auto first=pass.call.find("first_index");
  if(first==pass.call.end()?draw.first>=0:double(first->second)!=double(draw.first))continue;
  const auto count=pass.call.find("index_count");
  if(count!=pass.call.end()&&double(count->second)!=double(draw.count))continue;
  if(selected)return {};
  selected=&pass;
 }
 return {selected,{},draw.gpu.empty()?std::nullopt:hash,draw.gpu};
}
void readSkinInputs(SharedSkin& skin,const PartSummary& part,const LogicSpec& logic,const std::vector<SourceDraw>& draws){
 if(auto terms=vkcap::resourceMatches(part.sourceSkinVulkan)){
  bool position=false,blend=false,valid=true;
  for(const auto& term:*terms){
   const auto& slot=term.slot;
   if(slot.kind==vkcap::ResourceKind::Shader){valid=valid&&slot.binding==VK_SHADER_STAGE_COMPUTE_BIT;continue;}
   if(slot.kind!=vkcap::ResourceKind::Storage||slot.set!=0||slot.element||slot.binding>2){valid=false;continue;}
   position=position||slot.binding==0;blend=blend||slot.binding==1;
  }
  if(valid&&position&&blend){skin.gpuSkinInputs=std::move(*terms);}
 }
 const auto pos=vkcap::drawHash(part.sourcePosition),blend=vkcap::drawHash(part.sourceBlend);
 if(pos&&blend){skin.pcSkinInputs=std::make_pair(*pos,*blend);return;}
 const auto pass=std::find_if(logic.passes.begin(),logic.passes.end(),[](const auto& row){return row.name=="skin";});
 if(pass==logic.passes.end())return;
 std::optional<std::pair<uint32_t,uint32_t>> pair;
 for(const auto& rule:draws){
  const auto draw=findSkinLogicPass(logic,rule);
  if(!draw.pass)return;
  std::optional<uint32_t> position,weights;
  for(const auto& field:logic.parts.at(draw.pass->name)){
   if(field.pass!=pass->name)continue;
   auto hash=pass->bindings.find(field.slot);
   if(hash==pass->bindings.end())continue;
   if(field.name=="position"){position=hash->second;}
   if(field.name=="blend"){weights=hash->second;}
  }
  if(!position||!weights||(pair&&*pair!=std::make_pair(*position,*weights)))return;
  pair=std::make_pair(*position,*weights);
 }
 skin.pcSkinInputs=pair;
}
struct AnimationCatalogFrame {
 size_t index;
 const AnimationFrame& frame;
 const std::shared_ptr<const LogicSpec>& logic;
};
bool prepareIniSkins(const ModelSummary& summary,const ModelFile& model,const std::string& dir,
                     const std::string& name,const std::string& persistFile,Catalog& catalog,size_t& budget,
                     std::map<std::pair<uint64_t,bool>,unsigned>* animationImages=nullptr,
                     const AnimationCatalogFrame* animation=nullptr){
 auto& probes=catalog.probes;
 const auto legacy=legacyIniDraws(model);
 if(summary.parts.size()!=model.parts.size()||std::any_of(summary.parts.begin(),summary.parts.end(),[&](const auto& part){return part.sourceDraws.empty()&&legacy.empty();}))return false;
 std::vector<SharedSkin> skins;std::vector<SkinImage> pendingImages;
 std::map<uint32_t,std::vector<vkcap::IniSkinRule>> rules;
 std::vector<vkcap::ResourceRule> gpuRules;
 std::map<std::pair<uint64_t,bool>,unsigned> uniqueImages;
 auto& images=animationImages?*animationImages:uniqueImages;
 const auto file=std::make_shared<SkinImageFile>(SkinImageFile{dir,model.generation,model.blobSize});
 const auto logic=animation?animation->logic:
    !animationImages&&!model.logic.files.empty()&&model.logic.unsupported.empty()&&model.logic.assignments.size()==model.logic.choices.size()
     ?std::make_shared<const LogicSpec>(model.logic):nullptr;
 std::shared_ptr<const std::vector<migoto::IniFile>> effectLibraries;
 std::shared_ptr<const PublicIni> publicIni;
 std::shared_ptr<const ModelShaderStates> modelStates;
 std::shared_ptr<ShaderResourceAssets> shaderAssets;
 std::map<std::string,unsigned> shaderImages;
 std::vector<unsigned> presentImages;
 std::vector<std::string> shaderErrors;
 size_t shaderBytes=0;
 std::map<std::string,unsigned> effectImages;
 if(logic){
  const auto manifest=JsonParser(manifestText(dir)).parse();
  require(jstr(manifest,"generation",64)==model.generation,"模型 Vulkan 资源清单已更新，等待重新加载");
  const auto& manifestLogic=manifest.at("logic");
  migoto::Engine definitions;
  const auto definitionFiles=[&]{
   std::vector<migoto::IniFile> files;
   for(const auto& file:logic->files){files.push_back({file.ns,file.text});}
   return files;
  };
  bool haveResourceDefinitions=false;
  if(std::any_of(logic->files.begin(),logic->files.end(),[](const auto& f){return migoto::lower(f.text).find("customshader")!=std::string::npos;})){
   std::vector<std::string> errors;
   const auto modules=readGraphicsStages(dir,manifestLogic,errors);
   for(const auto& item:modules){shaderBytes+=item.second->code.size()*sizeof(uint32_t);}
   for(const auto& error:errors){catalog.notes.push_back("Vulkan "+name+" "+error);}
   definitions.load(definitionFiles(),true);
   haveResourceDefinitions=true;
   if(!modules.empty()){
    shaderAssets=std::make_shared<ShaderResourceAssets>();
    readShaderDeclarations(*shaderAssets,definitions.resources,shaderErrors);
   }
   const auto* validated=manifestLogic.at("gpuShaderVersion").number==1?&modules:nullptr;
   modelStates=std::make_shared<const ModelShaderStates>(modelShaderStates(definitions.ini,validated));
  }
  const bool indirect=std::any_of(logic->files.begin(),logic->files.end(),[](const auto& file){
   const auto source=migoto::lower(file.text);
   return source.find("drawindexedinstancedindirect")!=source.npos||source.find("drawinstancedindirect")!=source.npos||
          source.find("dispatchindirect")!=source.npos;
  });
  if((manifestLogic.at("gpuBuffers").type==Json::Array||indirect)&&!shaderAssets){
   if(!haveResourceDefinitions){
    definitions.load(definitionFiles(),true);haveResourceDefinitions=true;
   }
   shaderAssets=std::make_shared<ShaderResourceAssets>();
   readShaderDeclarations(*shaderAssets,definitions.resources,shaderErrors);
  }
  const auto shared=std::filesystem::path(dir).parent_path().parent_path().string();
  const auto& libraries=loadIniLibraries(shared,libraryStamp(shared));
  const bool effects=!model.shaderTextures.empty()||
                     std::any_of(logic->files.begin(),logic->files.end(),[](const auto& f){return usesTexFx(f.text);});
  const bool usesPublic=std::any_of(logic->files.begin(),logic->files.end(),[&](const auto& f){
   return std::any_of(libraries.begin(),libraries.end(),[&](const auto& pack){
    return std::any_of(pack.namespaces.begin(),pack.namespaces.end(),[&](const auto& ns){return referencesLibrary(f.text,ns);});
   });
  });
  if(effects){effectLibraries=texFxEffects(libraries);}
  if(effectLibraries||usesPublic){publicIni=publicIniProgram(shared,libraries);}
  for(const auto& symbol:unresolvedPublic(definitionFiles(),publicIni?&publicIni->declarations:nullptr)){
   catalog.notes.push_back("Vulkan "+name+" 缺少公共库符号 "+symbol+"，请在「第三方公共库」中安装提供它的组件");
  }
  if(publicIni){
   const bool publicShaders=std::any_of(publicIni->modelStates.begin(),publicIni->modelStates.end(),[](const auto& entry){
    return entry.second->vertex||entry.second->fragment||entry.second->compute;
   });
   if(publicShaders&&!shaderAssets){shaderAssets=std::make_shared<ShaderResourceAssets>();}
   if(shaderAssets){
    if(!haveResourceDefinitions){
     definitions.load(definitionFiles(),true);
     readShaderDeclarations(*shaderAssets,definitions.resources,shaderErrors);
    }
    readShaderDeclarations(*shaderAssets,publicIni->definitions,shaderErrors,&definitions);
    for(const auto& [name,buffer]:publicIni->buffers){
     if(!definitions.resources.count(name)){shaderAssets->buffers.try_emplace(name,buffer.asset);}
    }
    for(const auto& [name,image]:publicIni->images){
     if(definitions.resources.count(name))continue;
     shaderImages.emplace(name,unsigned(catalog.images.size()+pendingImages.size()));
     pendingImages.push_back(image.asset);
    }
   }
  }
  if(shaderAssets){
   readInlineBuffers(*shaderAssets,definitions.resources);
   readModelBuffers(*shaderAssets,definitions.resources,manifestLogic,dir,shaderErrors);
   shaderAssets->computeImages=(modelStates&&usesWritableImages(*modelStates))||(publicIni&&usesWritableImages(publicIni->modelStates));
   for(const auto& [name,ref]:model.presentTextures){
    const bool linear=ref.linear(false);
    const auto entry=images.try_emplace(std::make_pair(ref.off,linear),unsigned(catalog.images.size()+pendingImages.size()));
    shaderImages.emplace(name,entry.first->second);
    presentImages.push_back(entry.first->second);
    if(entry.second){pendingImages.push_back({file,ref,linear});}
   }
  }
  for(const auto& error:shaderErrors){catalog.notes.push_back("Vulkan "+name+" "+error);}
  if(effectLibraries)for(const auto& [name,ref]:model.shaderTextures){
   const bool linear=ref.linear(name.rfind("69:",0)==0);
   auto entry=images.try_emplace(std::make_pair(ref.off,linear),unsigned(catalog.images.size()+pendingImages.size()));
   effectImages.emplace(name,entry.first->second);
   if(entry.second){pendingImages.push_back({file,ref,linear});}
  }
 }
 size_t bytes=shaderBytes,withLayers=shaderBytes;
 const auto meshSize=[&](size_t part,const TransparencyFile* layers){
  const auto& geo=model.parts[part].geo;
  const size_t n=geo.n+(layers?layers->geo.n:0),ni=geo.ni+(layers?layers->geo.ni:0);
  const auto& summaryPart=summary.parts[part];
  const bool rigid=summaryPart.rigid;
  return n*(rigid?60:92)+ni*(n>65535?4:2);
 };
 if(effectLibraries){
  for(size_t i=0;i<model.parts.size();++i){withLayers+=meshSize(i,model.parts[i].transparency.get());}
  if(withLayers>budget&&std::any_of(model.parts.begin(),model.parts.end(),[](const auto& part){return bool(part.transparency);})){
   catalog.notes.push_back("Vulkan "+name+" 独立 TexFx 透明几何超过预加载预算，使用已转换的普通绘制");
  }
 }
 for(size_t i=0;i<model.parts.size();i++){
  const auto& part=model.parts[i];const auto& explicitRules=summary.parts[i].sourceDraws;const auto& source=explicitRules.empty()?legacy:explicitRules;
  const auto profile=unsigned(catalog.skins.size()+skins.size());
  std::set<unsigned> slots;unsigned count=0;
  for(const auto& r:source){
   require(r.slot<model::maxSlot&&slots.insert(r.slot).second,"原始 INI 的绘制槽有歧义");
   count=std::max(count,r.slot+1);
  }
  SharedSkin skin;skin.resourceVersion=nextResourceVersion.fetch_add(1,std::memory_order_relaxed);skin.variants=summary.variants;skin.replaceWhen=summary.replaceWhen;
  skin.presentDrivenGeometry=!part.runtimeDraws.empty();
  if(logic){
   skin.logicPasses.resize(count);
   for(const auto& rule:source){skin.logicPasses[rule.slot]=findSkinLogicPass(*logic,rule);}
   if(std::any_of(skin.logicPasses.begin(),skin.logicPasses.end(),[](const auto& pass){return pass.pass!=nullptr;})){
    skin.logic=logic;skin.persistFile=persistFile;
    skin.publicIni=publicIni;skin.modelStates=modelStates;
    skin.shaderAssets=shaderAssets;skin.shaderImages=shaderImages;
    skin.presentImages=presentImages;
    skin.effectLibraries=effectLibraries;skin.effectImages=effectImages;
   }
  }
   require((!model.logic.driven&&part.runtimeDraws.empty())||(skin.logic&&std::all_of(source.begin(),source.end(),[&](const auto& rule){
    return skin.logicPasses[rule.slot].pass!=nullptr;
   })),"实时 INI 款式缺少完整的 Vulkan 绘制入口，请重新转换");
  const auto* layers=skin.effectLibraries?part.transparency.get():nullptr;
  if(animation&&skin.logic&&effectLibraries){
   skin.frameState=animation->frame.state;
   skin.animationFrame=animation->index;
   for(const auto& ref:animation->frame.texFxTextures){
    bool found=false;
    for(const auto& suffix:{"",":flip"}){
     const auto image=skin.effectImages.find(ref+suffix);
     if(image!=skin.effectImages.end()){skin.frameEffectImages.insert(image->second);found=true;}
    }
    skin.frameEffectsMissing|=!found;
   }
   if(skin.frameEffectsMissing){catalog.notes.push_back("Vulkan "+name+" TexFx 动画帧 "+std::to_string(animation->index)+" 缺少效果贴图，保留上一有效帧");}
  }
  bool registered=false,missingLayers=false;
  for(const auto& r:source){
   if(r.texFxOnly&&(!layers||!skin.logicPasses[r.slot].pass)){missingLayers=true;continue;}
   const vkcap::IniSkinRule draw{profile,r.slot,r.first,r.count};
   if(!r.gpu.empty()){
    auto match=vkcap::resourceMatches(r.gpu);require(bool(match)&&r.first>=0&&r.count>0,"match_vulkan 规则无效，须同时提供绘制起点和索引数量");
    gpuRules.push_back({draw,std::move(*match)});
   }else{auto h=vkcap::drawHash(r.ib);require(bool(h),"原始 INI 的索引哈希无效");rules[*h].push_back(draw);}
   registered=true;
  }
  if(missingLayers){catalog.notes.push_back("Vulkan "+name+" 独立 TexFx 绘制缺少实时 INI 或公共组件，保留对应原绘制");}
  if(!registered)continue;
  const bool useLayerGeometry=layers&&layers->geo.n&&withLayers<=budget;
  if(skin.frameState&&layers&&!useLayerGeometry){
   skin.frameEffectsMissing|=std::any_of(layers->draws.begin(),layers->draws.end(),[](const auto& row){return row.extra;});
  }
  skin.iniDraws.resize(count);skin.liveVertexBounds.resize(count);*skin.mesh=packVulkanSkin(part,{},count,{},true,useLayerGeometry);
  skin.rigid=summary.parts[i].rigid;
  skin.requireInputEvidence=summary.resourceOnly&&!skin.rigid;
  if(skin.rigid)skin.mesh->weights.clear();
  else{readSkinInputs(skin,summary.parts[i],logic?*logic:model.logic,source);}
  bytes+=skin.mesh->rest.size()+skin.mesh->weights.size()+skin.mesh->attributes.size()+skin.mesh->indices.size();
  const auto packedDraw=[&](Submesh range,const std::string& name,const When& when){
   const auto& material=model.materials.at(name);
   const TexRef refs[]{material.mainRef,material.lightRef,material.normalRef};
   SkinTextureSlots slotsForDraw{~0u,~0u,~0u};
   for(size_t role=0;role<std::size(refs);role++){
    const auto& ref=refs[role];if(!ref.present())continue;
    const bool isLinear=ref.linear(role!=0);
    auto entry=images.try_emplace(std::make_pair(ref.off,isLinear),unsigned(catalog.images.size()+pendingImages.size()));
    slotsForDraw[role]=entry.first->second;if(!entry.second)continue;
    pendingImages.push_back({file,ref,isLinear});
   }
   return SharedSkinDraw{range,when,slotsForDraw,skin.rigid||material.mainRef.present()};
  };
  std::map<std::pair<uint32_t,uint32_t>,SkinVertices> ranges;
  const auto rowVertices=[&](Submesh range){
   auto [at,inserted]=ranges.try_emplace({range.start,range.count});
   if(inserted)at->second=packedRowVertices(*skin.mesh,range);
   return at->second;
  };
  const auto& geometryRows=part.runtimeDraws.empty()?part.draws:part.runtimeDraws;
  for(const auto& draw:geometryRows){
   if(!draw.sub.count)continue;
   const int slot=explicitRules.empty()?int(draw.row.slot):draw.sourceSlot;
   require(slot>=0&&slots.count(unsigned(slot)),"存在无法匹配原版绘制的 MOD 绘制段，请重新转换或使用兼容路径");
   auto row=packedDraw(draw.sub,draw.row.name,draw.when);
   row.resourceKeys=draw.resourceKeys;
   if(!skin.rigid){
    row.vertices=rowVertices(row.range);
    skin.liveVertexBounds[size_t(slot)].include(row.vertices);
   }
   skin.iniDraws[size_t(slot)].push_back(std::move(row));
  }
  if(layers)for(const auto& layer:layers->draws){
   if(layer.extra&&!useLayerGeometry)continue;
   require(slots.count(layer.sourceSlot),"独立 TexFx 透明绘制没有对应的原始 INI 入口");
   auto& route=skin.logicPasses[layer.sourceSlot];
   if(route.pass){
    auto row=packedDraw({(layer.extra?part.geo.ni:0)+layer.range.start,layer.range.count},layer.material,{});
    row.vertices=rowVertices(row.range);
    skin.liveVertexBounds[layer.sourceSlot].include(row.vertices);
    route.convertedLayers.emplace(layer.key,std::move(row));
   }
  }
  if(!skin.rigid){
   auto& demand=skin.allLiveVertices.emplace();
   for(const auto range:skin.liveVertexBounds)demand.include(range);
  }
  if(skin.logic){
   for(size_t slot=0;slot<skin.logicPasses.size();slot++){
    skin.logicPasses[slot].resourceRowsOnly=!part.runtimeDraws.empty();
    const auto frame=animation?std::optional<size_t>(animation->index):std::nullopt;
    indexLogicRows(skin.logicPasses[slot],*skin.logic,skin.iniDraws[slot],bool(skin.effectLibraries),frame);
   }
  }
  skins.push_back(std::move(skin));
 }
 require(bytes<=budget,"超过 Vulkan 网格预加载预算");
 budget-=bytes;
 for(auto& rule:gpuRules)catalog.resourceRules.push_back(std::move(rule));
 for(const auto& r:rules){
  if(std::find(probes.begin(),probes.end(),r.first)==probes.end())probes.push_back(r.first);
  auto& dst=catalog.iniSkinRules[r.first];dst.insert(dst.end(),r.second.begin(),r.second.end());
 }
 for(auto& skin:skins){
  if(skin.logic){catalog.logicResources=true;}
  catalog.skins.push_back(std::move(skin));catalog.skinMods.push_back(name);
 }
 catalog.images.insert(catalog.images.end(),pendingImages.begin(),pendingImages.end());
 return true;
}
Catalog prepareAnimation(const ModelSummary& summary,const ModelFile& model,const std::string& dir,
                         const std::string& name,const std::string& persistFile,size_t& budget){
 Catalog prepared;
 auto spec=std::make_shared<AnimationSpec>(model.animation);
 require(spec->present()&&!model.logic.driven,"当前动画需要额外的实时几何命令");
 constexpr size_t maxAnimationGeometry=64u<<20;
 const auto reserved=std::min(budget,maxAnimationGeometry);
 auto remaining=reserved;
 auto manifest=JsonParser(manifestText(dir)).parse();
 require(jstr(manifest,"generation",64)==summary.generation,"读取动画时转换包已更新");
 std::map<std::pair<uint64_t,bool>,unsigned> images;
 const auto logic=!model.logic.files.empty()&&model.logic.unsupported.empty()&&model.logic.choices.size()==spec->frames.size()
     ?std::make_shared<const LogicSpec>(model.logic):nullptr;
 SkinAnimation animation;animation.spec=spec;
 require(!spec->liveEffects||logic,"TexFx 动画缺少可用的实时 INI，请重新转换");
 auto sourceKey=[](const SourceDraw& rule){return std::tie(rule.slot,rule.ib,rule.first,rule.count,rule.gpu,rule.logicIb,rule.texFxOnly);};
 for(size_t frame=0;frame<spec->frames.size();frame++){
  manifest.object["parts"]=spec->frames[frame].parts;
  const auto frameSummary=summaryOf(manifest);
  for(size_t i=0;i<summary.parts.size();i++){
   const auto& base=summary.parts[i].sourceDraws;
   const auto& next=frameSummary.parts[i].sourceDraws;
   require(!base.empty()&&base.size()==next.size()&&std::equal(base.begin(),base.end(),next.begin(),
           [&](const auto& a,const auto& b){return sourceKey(a)==sourceKey(b);}),
           "动画各帧的原始 INI 绘制入口不同或缺失");
  }
  const auto cached=frame?loadModelFile(dir,false,false,int(frame),summary.generation,false,spec->liveEffects):std::shared_ptr<ModelFile>{};
  const auto start=prepared.skins.size();
  const AnimationCatalogFrame context{frame,spec->frames[frame],logic};
  require(prepareIniSkins(frameSummary,cached?*cached:model,dir,name,"",prepared,remaining,&images,
                         spec->liveEffects?&context:nullptr),"动画帧缺少可验证的绘制入口");
  std::vector<unsigned> parts;
  for(unsigned i=unsigned(start);i<prepared.skins.size();i++){
   auto& skin=prepared.skins[i];skin.animated=true;
   skin.logic=logic;
   if(logic){skin.persistFile=persistFile;}
   if(frame){
    const auto& first=prepared.skins[animation.profiles.front()[i-start]];
    require(!skin.mesh->pcMatrixView||(skin.pcSkinInputs&&skin.pcSkinInputs==first.pcSkinInputs),
            "动画帧的 PC 蒙皮输入身份不同，无法确认越界读取语义");
    skin.pcSkinInputs=first.pcSkinInputs;skin.gpuSkinInputs=first.gpuSkinInputs;skin.requireInputEvidence=first.requireInputEvidence;
   }
   parts.push_back(i);
  }
  require(!parts.empty()&&(frame==0||parts.size()==animation.profiles.front().size()),"动画帧的部件数不同");
  animation.profiles.push_back(std::move(parts));
  spec->frames[frame].parts={};
 }
 // Only the base entries participate in resource matching. Their profile ids are remapped once per Present.
 const auto partCount=animation.profiles.front().size();
 for(auto& entry:prepared.iniSkinRules){
  auto& rules=entry.second;
  rules.erase(std::remove_if(rules.begin(),rules.end(),[&](const auto& rule){return rule.profile>=partCount;}),rules.end());
 }
 auto& gpu=prepared.resourceRules;
 gpu.erase(std::remove_if(gpu.begin(),gpu.end(),[&](const auto& rule){return rule.draw.profile>=partCount;}),gpu.end());
 budget-=reserved-remaining;
 prepared.animations.push_back(std::move(animation));
 return prepared;
}
}
#endif
std::string missingPublicLibraries(const std::string& shared,const std::string& converted){
#ifdef GIBOX_VK_TINT
 if(exists(converted+"/bundle.json")){
  std::set<std::string> missing;
  for(const auto& part:modelBundleParts(converted)){
   std::istringstream rows(missingPublicLibraries(shared,part));
   for(std::string line;std::getline(rows,line);){if(!line.empty())missing.insert(std::move(line));}
  }
  std::string result;
  for(const auto& line:missing){if(!result.empty())result+='\n';result+=line;}
  return result;
 }
 std::vector<migoto::IniFile> files;
 if(exists(converted+"/model.json")){
  const auto manifest=JsonParser(manifestText(converted)).parse();
  if(manifest.at("logic").at("signature").type==Json::Null)return {};
  const auto logic=logicOf(manifest,converted,animationOf(manifest),variantsOf(manifest.at("variants"),unsigned(juint(manifest,"version",1,6))));
  for(const auto& file:logic.files){files.push_back({file.ns,file.text});}
 }else if(exists(converted+"/texture.json")){
  const auto manifest=JsonParser(text(converted+"/texture.json")).parse();
  if(manifest.at("gpuIni").string!="source.ini")return {};
  files.push_back({"",text(converted+"/source.ini")});
  for(const auto& item:manifest.at("gpuIncludes").array){
   if(files.size()>=32)break;
   const auto path=jstr(item,"path",512);
   const auto filename="source-"+std::to_string(files.size())+".ini";
   if(filename!=jstr(item,"file",32))break;
   files.push_back({path,text(converted+"/"+filename)});
  }
 }
 if(files.empty())return {};
 addGimiTextureApi(files);
 addBuiltInShaders(files);
 const auto& libraries=loadIniLibraries(shared,libraryStamp(shared));
 const auto program=publicIniProgram(shared,libraries);
 std::string result;
 for(const auto& symbol:unresolvedPublic(files,program?&program->declarations:nullptr)){
  if(!result.empty()){result+='\n';}
  result+=symbol;
 }
 return result;
#else
 (void)shared;(void)converted;return {};
#endif
}
#ifdef GIBOX_VK_TINT
static void appendPackage(Catalog& dst,const Catalog& pkg);
static std::vector<std::string> prepareVulkanTextures(const std::string& shared,const std::vector<std::string>& selected,Catalog& catalog,
                                                       const std::string& componentDir={},const std::string& session={}){
 std::vector<std::string> notes;
 auto& probes=catalog.probes;
 std::set<std::string> visited;
 pcdb::Db pc;
 pcdb::DeviceMap android,learned;learned.base=&android;
 bool readPc=false,readDevice=false;
 for(const auto& name:selected){
  if(name.empty()||name=="."||name==".."||name.find_first_of("/\\")!=name.npos||!visited.insert(name).second)continue;
  const auto dir=componentDir.empty()?shared+"/models/"+name:componentDir;
  if(exists(dir+"/model.json"))continue;
  const auto manifest=exists(dir+"/texture.json")?"texture.json":exists(dir+"/profile.json")?"profile.json":exists(dir+"/loading.json")?"loading.json":nullptr;
  if(!manifest)continue;
  try{
   const auto doc=JsonParser(text(dir+"/"+manifest)).parse();
   TextureImport in(shared,name,dir,manifest,doc,unsigned(catalog.images.size()));
   if(std::strcmp(manifest,"texture.json")==0){
    if(doc.at("gpuIni").type==Json::Null&&std::any_of(doc.at("diag").at("rules").array.begin(),doc.at("diag").at("rules").array.end(),
       [](const auto& row){return !row.at("textures").array.empty()&&texdiag::str(row,"kind")=="hash-unknown"&&texdiag::str(row,"matchVulkan").empty();})){
     if(!readPc){
      readPc=true;
      try{pc=pcdb::parse(text(shared+"/pc-hashes.json"));}catch(const std::exception&){}
     }
     const auto& rows=doc.at("diag").at("rules").array;
     const bool needsDeviceLayout=!readDevice&&std::any_of(rows.begin(),rows.end(),[&](const auto& row){
      if(texdiag::str(row,"kind")!="hash-unknown"||!texdiag::str(row,"matchVulkan").empty())return false;
      const auto uses=pc.byTexture.find(pcdb::lower(texdiag::str(row,"hash")));
      if(uses==pc.byTexture.end())return false;
      return std::any_of(uses->second.begin(),uses->second.end(),[&](const auto& use){
       const auto& part=pc.comps[use.component];
       return !part.ib.empty()&&!part.indexes.empty()&&part.counts.size()!=part.indexes.size();
      });
     });
     if(needsDeviceLayout){
      readDevice=true;
      auto readMap=[&](const char* name,size_t limit){
       const auto bytes=read(shared+"/"+name,limit);
       return pcdb::parseMap(std::string(bytes.begin(),bytes.end()));
      };
      try{android=readMap("device-hashes.json",32u<<20);}catch(const std::exception&){}
      try{learned=readMap("hash-map.json",16u<<20);learned.base=&android;}catch(const std::exception&){}
     }
    }
    in.textureOnly(doc,pc,learned,loadIniLibraries(shared,libraryStamp(shared)));
   }
   else if(std::strcmp(manifest,"profile.json")==0){in.uiImage(doc);}
   else{in.loading(doc);}
   const auto partiallyRegistered=(in.program.original&&(in.program.original->presentPre||in.program.original->usesLibraries||!in.program.original->buffers.empty()||
                                   !in.program.original->customShaders.empty()))||
                                  ((in.program.original||!in.program.rules.empty())&&!in.pending.empty());
   for(const auto& reason:in.skipped){
    notes.push_back(name+" / "+reason+(in.program.original?"，由原始 INI 的已识别绑定决定":
                    partiallyRegistered?"，该规则保留原版":"，由原兼容路径处理"));
   }
   require(partiallyRegistered,"没有可用的 Vulkan 贴图规则");
   for(const auto& image:in.pending){
    std::error_code ec;
    const auto size=std::filesystem::file_size(image.file->dir+"/"+image.raw,ec);
    require(!ec&&size==4ull*image.ref.w*image.ref.h,"RGBA 贴图尚未就绪："+image.raw);
   }
   for(const auto& resource:in.program.images){in.program.ini+="["+resource.first+"]\n";}
   migoto::Engine checker;checker.load({{"",in.program.ini}});
   require(!checker.diag.count(migoto::Diagnostic::Warning),"INI 贴图命令无法完整执行");
   auto registered=probes;
   auto add=[&](uint32_t hash){
    if(std::find(registered.begin(),registered.end(),hash)==registered.end()){registered.push_back(hash);}
   };
   for(const auto& rule:in.program.rules){
    if(rule.ib){add(*rule.ib);}
    for(const auto& term:rule.terms){if(term.slot.kind==vkcap::ResourceKind::Index){add(term.hash);}}
   }
   try{T().rememberLogic(in.program.persistFile,{"",readLogicPersist(in.program.persistFile,"")},false);}catch(const std::exception&){}
   probes.swap(registered);
   const auto program=unsigned(catalog.textures.size());
   if(in.program.original){
    catalog.renderResourceContexts=true;
    auto registerIndex=[&](uint32_t hash){
     if(std::find(probes.begin(),probes.end(),hash)==probes.end()){probes.push_back(hash);}
     catalog.renderIndexPrograms[hash].insert(program);
    };
    for(auto hash:in.program.original->hashes){registerIndex(hash);}
    for(const auto& rule:in.program.original->overrides){
     for(const auto& term:rule.route.terms){if(term.slot.kind==vkcap::ResourceKind::Index){registerIndex(term.hash);}}
    }
   }
   for(const auto& rule:in.program.rules){
    if(rule.ib){
     catalog.textureIB[*rule.ib].insert(program);catalog.renderIndexPrograms[*rule.ib].insert(program);
     if(rule.total){catalog.renderIndexLengths[*rule.ib]=rule.total;}
    }
    else{
     catalog.renderResourceContexts=true;
     for(const auto& term:rule.terms){if(term.slot.kind==vkcap::ResourceKind::Index){catalog.renderIndexPrograms[term.hash].insert(program);}}
    }
   }
   catalog.images.insert(catalog.images.end(),in.pending.begin(),in.pending.end());
   in.program.resourceVersion=nextResourceVersion.fetch_add(1,std::memory_order_relaxed);
   if(in.program.original&&doc.at("gpuOrder").type==Json::Array){in.program.bundleSession=session;}
   catalog.renderMods.push_back(name);catalog.textures.push_back(std::move(in.program));
   if(catalog.textures.back().original&&catalog.textures.back().original->shaderRegex){
    notes.push_back(name+"："+texFxTransparencyStatus);
   }
   notes.push_back(name+"：已登记 "+std::to_string(catalog.textures.back().rules.size())+" 条 Vulkan 贴图规则"+
                   (catalog.textures.back().original?"，已启用原始 INI 资源匹配":"")+
                   (in.skipped.empty()?"":"，未确认的规则保留原版"));
  }catch(const std::exception& e){notes.push_back(name+"："+e.what()+"，使用原兼容路径");}
 }
 return notes;
}
static std::vector<std::string> prepareVulkanSkins(const std::string& shared,const std::vector<std::string>& selected,Catalog& catalog,
                                          const std::vector<std::string>& compatibility,const std::string& componentDir={},
                                          const std::string& session={}){
 std::vector<std::string> notes;
 auto& probes=catalog.probes;
 struct Offline {
  std::ifstream in;std::vector<std::streampos> offsets;
  std::map<std::string,std::vector<std::pair<std::string,size_t>>> owners;
  Offline(const std::string& path,const std::set<std::string>& wanted):in(path){
   std::string line;require(std::getline(in,line)&&line.find("\"format\":\"gibox-offline-skeletons\"")!=line.npos,"离线骨骼表不可读");
   auto at=in.tellg();while(std::getline(in,line)&&line!="],\"prefabs\":["){offsets.push_back(at);at=in.tellg();}
   require(!offsets.empty(),"离线骨骼表没有网格");
   while(std::getline(in,line)&&line!="]}"){
    if(line.empty())continue;
    if(line.back()==',')line.pop_back();
    auto q=JsonParser(line).parse();const auto owner=pcdb::lower(q.at("owner").string);if(!wanted.count(owner))continue;
    auto& out=owners[owner];for(const auto& r:q.at("renderers").array)if(r.type==Json::Array&&r.array.size()==2)out.emplace_back(r.array[0].string,size_t(jnum(r.array[1],0,offsets.size()-1,"离线骨骼索引")));
   }
  }
  Json read(size_t i){std::string line;in.clear();in.seekg(offsets.at(i));require(bool(std::getline(in,line)),"离线骨骼表无法读取网格");if(!line.empty()&&line.back()==',')line.pop_back();return JsonParser(line).parse();}
 };
 constexpr size_t maxPreload=192u<<20;size_t budget=maxPreload;
 std::vector<std::string> fallback;std::set<std::string> visited;
 for(const auto& name:selected){
  if(name.empty()||name=="."||name==".."||name.find_first_of("/\\")!=name.npos||!visited.insert(name).second)continue;
  const auto dir=componentDir.empty()?shared+"/models/"+name:componentDir;if(!exists(dir+"/model.json"))continue;
  bool needsLive=false;
  if(std::find(compatibility.begin(),compatibility.end(),name)==compatibility.end())try{
   const auto summary=readSummary(dir);
   auto m=loadModelFile(dir,false,true,-1,summary.generation,true,!summary.animated||summary.animationEffects);
   needsLive=m->logic.driven;
   const auto persistFile=logicPersistFile(shared,name);
   auto restore=[&]{
    try{
     vkcap::LogicPersist state;state.main=session.empty()?m->logic.mainNs:"";
     state.values=readLogicPersist(persistFile,state.main,nullptr,&state.appEdits);
     T().rememberLogic(persistFile,std::move(state),false);
    }
    catch(const std::exception& e){notes.push_back(name+"：读取 INI 持久变量失败，"+e.what());}
   };
   if(summary.animated){
    try{
     auto animation=prepareAnimation(summary,*m,dir,name,persistFile,budget);
     const bool live=!animation.skins.empty()&&animation.skins.front().logic;
     if(live){restore();}
     for(auto& skin:animation.skins){if(skin.logic)skin.bundleSession=session;}
     appendPackage(catalog,animation);
     notes.push_back(name+"：已登记 Vulkan 逐帧网格，"+std::to_string(m->animation.frames.size())+" 帧，"+
                     (live?"使用原始 INI 选帧":"使用转换包帧序列，可重新转换以启用原始 INI"));
    }catch(const std::exception& e){notes.push_back(name+"："+e.what()+"，保留游戏原模");}
    continue;
   }
   const auto at=catalog.skins.size(),gpuAt=catalog.resourceRules.size();
   if(prepareIniSkins(summary,*m,dir,name,persistFile,catalog,budget)){
    for(auto i=at;i<catalog.skins.size();++i){if(catalog.skins[i].logic)catalog.skins[i].bundleSession=session;}
    notes.push_back(name+(gpuAt==catalog.resourceRules.size()?"：已登记 INI 索引规则，":"：已登记 Vulkan 资源规则，")+
                    std::to_string(catalog.skins.size()-at)+" 个部件，等待 Vulkan 绘制与实时骨骼");
    if(std::any_of(catalog.skins.begin()+at,catalog.skins.end(),[](const auto& skin){return bool(skin.logic);})){
     restore();
     notes.push_back(name+"：默认执行 Vulkan 原始 INI");
    }else{
     notes.push_back(name+"：缺少完整的 Vulkan 实时 INI 数据，使用静态兼容路径，可重新转换");
    }
    const bool effects=std::any_of(catalog.skins.begin()+at,catalog.skins.end(),[](const auto& skin){return bool(skin.effectLibraries);});
    if(effects){
     notes.push_back(name+"：已登记 ShaderRegex 贴图和 TexFx 参数");
     notes.push_back(name+"："+texFxTransparencyStatus);
    }
    else if(!m->shaderTextures.empty()){
     notes.push_back(name+"：ShaderRegex 缺少可用的实时 INI 或 TexFx 公共组件，可重新转换");
    }
    continue;
   }
   if(m->logic.driven){notes.push_back(name+"：实时 INI 款式缺少 Vulkan 绘制记录，保留游戏原模");continue;}
   notes.push_back(name+"：旧包缺少完整的 INI 绘制记录，可重新转换");
  }catch(const std::exception& e){
   notes.push_back(name+"："+e.what()+(needsLive?"，请重新转换；保留游戏原模":""));
   if(needsLive)continue;
  }
  fallback.push_back(name);
 }
 if(fallback.empty()||!componentDir.empty())return notes;
 auto mapFile=[](const std::string& path,size_t limit){auto bytes=read(path,limit);return pcdb::parseMap(std::string(bytes.begin(),bytes.end()));};
 pcdb::DeviceMap table,local;
 if(exists(shared+"/device-hashes.json"))try{table=mapFile(shared+"/device-hashes.json",32u<<20);}catch(const std::exception& e){notes.push_back(e.what());}
 if(exists(shared+"/hash-map.json"))try{local=mapFile(shared+"/hash-map.json",16u<<20);}catch(const std::exception& e){notes.push_back(e.what());}
 table.base=&local;
 if(table.empty()||!exists(shared+"/offline-skeletons.json")){
  for(const auto& name:fallback)notes.push_back(name+"：Vulkan 兼容资料不可用，保留游戏原模");
  return notes;
 }
 struct Candidate {std::string name,dir;ModelSummary summary;std::vector<std::vector<pcdb::Mesh>> refs;};
 std::vector<Candidate> candidates;std::set<std::string> rigOwners;
 for(const auto& name:fallback){
  if(name.empty()||name=="."||name==".."||name.find_first_of("/\\")!=name.npos)continue;
  const auto dir=shared+"/models/"+name;if(!exists(dir+"/model.json"))continue;
  try{Candidate x{name,dir,readSummary(dir),{}};if(x.summary.animated)throw std::runtime_error("自定义逐帧网格暂未接入");
   auto& parts=x.summary.parts;
   parts.erase(std::remove_if(parts.begin(),parts.end(),[](const auto& part){return !staticModelPart(part);}),parts.end());
   if(parts.empty()){notes.push_back(name+"：独立 TexFx 绘制需要原始 INI Vulkan 路径，保留游戏原模");continue;}
   for(const auto& part:x.summary.parts){
    const auto& t=part.target;require(part.hasTarget&&t.bones&&t.submeshes<=model::maxSlot,"没有带骨骼的完整网格指纹");
    std::set<std::string> owners;
    if(x.summary.id==1){for(const auto& st:x.summary.sceneTargets)if(matches(st.target,t))owners.insert(st.owners.begin(),st.owners.end());}
    else if(!x.summary.outfit.empty())owners.insert(x.summary.outfit);
    std::vector<pcdb::Mesh> list;table.each([&](const auto& p){const auto owner=pcdb::lower(p.avatar.empty()?p.owner:p.avatar);
     if(owner.empty()||(!owners.empty()&&!owners.count(owner))||p.variant.rfind("as uploaded,",0)!=0||meshName(p.mesh)!=meshName(t.mesh)||
        p.vertices!=t.vertices||p.subs.size()!=t.submeshes||(p.bones&&p.bones!=t.bones))return;
     if(x.summary.id!=1&&p.avatar.empty())return;
     list.push_back(p);});
    require(!list.empty(),"设备哈希表没有 "+t.mesh+" 的布局");
    const auto& base=list.front();for(auto& p:list){require(p.subs==base.subs&&pcdb::lower(p.avatar.empty()?p.owner:p.avatar)==pcdb::lower(base.avatar.empty()?base.owner:base.avatar),"哈希对应多个原网格布局或归属");}
    rigOwners.insert(pcdb::lower(base.avatar.empty()?base.owner:base.avatar));x.refs.push_back(std::move(list));
   }
   candidates.push_back(std::move(x));
  }catch(const std::exception& e){notes.push_back(name+"："+e.what());}}
 if(candidates.empty())return notes;
 pcdb::Db pc;
 if(exists(shared+"/pc-hashes.json"))try{
  const auto data=read(shared+"/pc-hashes.json",4u<<20);pc=pcdb::parse(std::string(data.begin(),data.end()));
 }catch(const std::exception& e){notes.push_back(std::string("PC 哈希表不可用：")+e.what());}
 std::optional<Offline> rigTable;
 try{rigTable.emplace(shared+"/offline-skeletons.json",rigOwners);}catch(const std::exception& e){notes.push_back(e.what());return notes;}
 auto& rigs=*rigTable;
 std::vector<vkcap::SkinRoute> optionalRoutes;
 for(auto& c:candidates)try{
  auto m=loadModelFile(c.dir,false,true,-1,c.summary.generation,true,false,true);
  std::vector<SharedSkin> pending;std::vector<SkinImage> pendingImages;
  const auto file=std::make_shared<SkinImageFile>(SkinImageFile{c.dir,m->generation,m->blobSize});
  std::map<std::pair<uint64_t,bool>,unsigned> imageIds;
  std::vector<vkcap::SkinRoute> routes,aliases;
  size_t extra=0;
  for(size_t i=0;i<m->parts.size();i++){
   const auto& part=m->parts[i];const auto& t=c.summary.parts[i].target;const auto& p=c.refs.at(i).front();
   const auto owner=pcdb::lower(p.avatar.empty()?p.owner:p.avatar);auto matchesOwner=rigs.owners.find(owner);
   require(matchesOwner!=rigs.owners.end(),"离线骨骼表没有 "+owner);
   std::vector<int> mapping;unsigned matchCount=0;
   for(const auto& row:matchesOwner->second){if(meshName(row.first)!=meshName(t.mesh)&&normalize(row.first)!=normalize(t.renderer))continue;
    const auto q=rigs.read(row.second);const auto& bones=q.at("bones").array;const auto& binds=q.at("bindposes").array;
    if(meshName(q.at("mesh").string)!=meshName(t.mesh)||q.at("vertices").number!=t.vertices||q.at("submeshes").number!=t.submeshes||bones.size()!=t.bones||binds.size()!=t.bones*16u)continue;
    try{std::vector<std::string> names;std::vector<int> parents;Bytes tb(binds.size()*4);
     for(const auto& b:bones)names.push_back(b.string);
     for(const auto& pa:q.at("parents").array){const int j=jint(pa,"离线骨骼父节点");require(j>=-1&&j<int(bones.size()),"离线骨骼父节点无效");parents.push_back(j);}
     for(size_t j=0;j<binds.size();j++){float v=float(binds[j].number);require(binds[j].type==Json::Number&&std::isfinite(v),"离线矩阵无效");std::memcpy(tb.data()+4*j,&v,4);}
     auto map=mapBones(part.sourceBones,names,part.sourceBinds,tb,part.used,part.sourceParents,parents).target;
     require(matchCount==0||map==mapping,"骨骼映射有歧义");mapping=std::move(map);++matchCount;
    }catch(const std::exception&){if(matchCount)throw;}}
   require(matchCount>0,"离线骨骼没有验证过 "+owner+" / "+t.mesh);
   SharedSkin skin;skin.resourceVersion=nextResourceVersion.fetch_add(1,std::memory_order_relaxed);skin.originalVertices=t.vertices;skin.bones=t.bones;*skin.mesh=packVulkanSkin(part,m->variants.defaults,t.submeshes,mapping);
   extra+=skin.mesh->rest.size()+skin.mesh->weights.size()+skin.mesh->attributes.size()+skin.mesh->indices.size();
   skin.images.resize(t.submeshes,~0u);std::vector<Submesh> active;std::vector<Material> materials;activeDraws(part.draws,m->variants.defaults,active,materials);
   std::map<unsigned,std::string> slots;for(size_t j=0;j<materials.size();j++)if(active[j].count){auto& n=slots[materials[j].slot];require(n.empty()||n==materials[j].name,"同一槽位存在不同材质");n=materials[j].name;}
   for(const auto& slot:slots){const auto mt=m->materials.find(slot.second);require(slot.first<t.submeshes&&mt!=m->materials.end(),"材质槽无效");
    const auto& ref=mt->second.mainRef;if(!ref.present())continue;
    const auto [entry,inserted]=imageIds.try_emplace({ref.off,ref.linear(false)},unsigned(catalog.images.size()+pendingImages.size()));
    skin.images[slot.first]=entry->second;
    if(inserted){pendingImages.push_back({file,ref,false});}
   }
   auto pcHashes=pcSkinHashes(c.summary.parts[i],m->logic,p,table,pc,c.summary.id);
   const auto total=pcdb::indices(p.subs);require(total&&total<=model::maxIndices,"原网格索引超限");
   const unsigned profile=unsigned(catalog.skins.size()+pending.size());
   for(const auto& v:c.refs[i]){auto hash=vkcap::drawHash(v.ib);require(bool(hash),"哈希无效");
    require(!catalog.skinRoutes.count(*hash)&&std::none_of(routes.begin(),routes.end(),[&](const auto& r){return r.hash==*hash;}),"同一原网格已有优先 MOD");
    routes.push_back({*hash,uint32_t(total),profile,p.subs,pcHashes.erase(*hash)!=0});}
   for(uint32_t hash:pcHashes)aliases.push_back({hash,uint32_t(total),profile,p.subs,true});
   pending.push_back(std::move(skin));
  }
  require(!pending.empty()&&extra<=budget,"超过 Vulkan 网格预加载预算");
  const auto pcCount=std::count_if(routes.begin(),routes.end(),[](const auto& route){return route.pcRule;});
  budget-=extra;for(auto& r:routes){if(std::find(probes.begin(),probes.end(),r.hash)==probes.end())probes.push_back(r.hash);catalog.skinRoutes.emplace(r.hash,std::move(r));}
  optionalRoutes.insert(optionalRoutes.end(),std::make_move_iterator(aliases.begin()),std::make_move_iterator(aliases.end()));
  for(auto& p:pending){catalog.skins.push_back(std::move(p));catalog.skinMods.push_back(c.name);}
  catalog.images.insert(catalog.images.end(),pendingImages.begin(),pendingImages.end());
  notes.push_back(c.name+"：Vulkan 就绪，"+std::to_string(pending.size())+" 个部件，"+std::to_string(pcCount)+" 个已验证 PC 索引哈希，等待游戏绘制确认");
 }catch(const std::exception& e){notes.push_back(c.name+"："+e.what());}
 // Allocate remaining probes to unambiguous PC aliases after all Android routes have been registered.
 std::map<uint32_t,unsigned> aliasCounts;
 for(const auto& route:optionalRoutes)++aliasCounts[route.hash];
 for(auto& route:optionalRoutes){
  if(aliasCounts[route.hash]!=1||catalog.skinRoutes.count(route.hash))continue;
  if(std::find(probes.begin(),probes.end(),route.hash)==probes.end()){
   probes.push_back(route.hash);
  }
  char hash[9];std::snprintf(hash,sizeof hash,"%08x",route.hash);
  notes.push_back(catalog.skinMods[route.profile]+"：启用 PC 索引哈希 "+hash);
  catalog.skinRoutes.emplace(route.hash,std::move(route));
 }
 return notes;
}
static uint64_t catalogMeshBytes(const Catalog& catalog,std::set<const IniGeometry*>& buffers,
                                 std::set<const customShader::Stage*>& shaders){
 uint64_t bytes=0;
 const auto addStages=[&](const auto& definitions){
  for(const auto& entry:definitions){
   for(const auto& stage:{entry.second->vertex,entry.second->fragment,entry.second->compute}){
    if(stage&&shaders.insert(stage.get()).second){bytes+=stage->code.size()*sizeof(uint32_t);}
   }
  }
 };
 for(const auto& skin:catalog.skins){
  bytes+=skin.mesh->rest.size()+skin.mesh->weights.size()+skin.mesh->attributes.size()+skin.mesh->indices.size();
  if(skin.modelStates){addStages(*skin.modelStates);}
  if(skin.shaderAssets){
   for(const auto& entry:skin.shaderAssets->buffers){
    if(buffers.insert(entry.second.get()).second){bytes+=entry.second->bytes.size()+entry.second->indexBlocks.size()*sizeof(IniGeometry::Range);}
   }
  }
  if(skin.publicIni){addStages(skin.publicIni->modelStates);}
 }
 for(const auto& program:catalog.textures)if(program.original){
  for(const auto& entry:program.original->buffers){
   if(buffers.insert(entry.second.get()).second){
    bytes+=entry.second->bytes.size()+entry.second->indexBlocks.size()*sizeof(IniGeometry::Range);
   }
  }
  addStages(program.original->customShaders);
 }
 return bytes;
}
static void appendPackage(Catalog& dst,const Catalog& pkg){
 const auto skinBase=unsigned(dst.skins.size()),textureBase=unsigned(dst.textures.size()),imageBase=unsigned(dst.images.size());
 auto rebaseImage=[&](unsigned& id){if(id!=~0u){id+=imageBase;}};
 for(auto animation:pkg.animations){
  for(auto& frame:animation.profiles)for(auto& part:frame){part+=skinBase;}
  dst.animations.push_back(std::move(animation));
 }
 for(auto skin:pkg.skins){
  for(auto& image:skin.images){rebaseImage(image);}
  for(auto& image:skin.effectImages){rebaseImage(image.second);}
  for(auto& image:skin.shaderImages){rebaseImage(image.second);}
  for(auto& image:skin.presentImages){rebaseImage(image);}
  for(auto& draw:skin.iniDraws)for(auto& row:draw)for(auto& image:row.images){rebaseImage(image);}
  for(auto& pass:skin.logicPasses)for(auto& [key,row]:pass.convertedLayers){
   for(auto& image:row.images){rebaseImage(image);}
  }
  dst.skins.push_back(std::move(skin));
 }
 for(auto texture:pkg.textures){
  for(auto& resource:texture.images)for(auto& frame:resource.second)for(auto& image:frame){rebaseImage(image);}
  if(texture.original){
   for(auto& rule:texture.original->staticTextures){rebaseImage(rule.second);}
  }
  dst.textures.push_back(std::move(texture));
 }
 dst.skinMods.insert(dst.skinMods.end(),pkg.skinMods.begin(),pkg.skinMods.end());
 dst.renderMods.insert(dst.renderMods.end(),pkg.renderMods.begin(),pkg.renderMods.end());
 dst.images.insert(dst.images.end(),pkg.images.begin(),pkg.images.end());
 dst.probes.insert(dst.probes.end(),pkg.probes.begin(),pkg.probes.end());
 dst.notes.insert(dst.notes.end(),pkg.notes.begin(),pkg.notes.end());
 for(auto route:pkg.resourceRules){route.draw.profile+=skinBase;dst.resourceRules.push_back(std::move(route));}
 for(const auto& entry:pkg.iniSkinRules)for(auto route:entry.second){
  route.profile+=skinBase;dst.iniSkinRules[entry.first].push_back(route);
 }
 for(auto entry:pkg.skinRoutes){entry.second.profile+=skinBase;dst.skinRoutes.try_emplace(entry.first,std::move(entry.second));}
 for(const auto& entry:pkg.textureIB)for(unsigned profile:entry.second){dst.textureIB[entry.first].insert(textureBase+profile);}
 for(const auto& entry:pkg.renderIndexPrograms)for(unsigned profile:entry.second){dst.renderIndexPrograms[entry.first].insert(textureBase+profile);}
 dst.renderIndexLengths.insert(pkg.renderIndexLengths.begin(),pkg.renderIndexLengths.end());
 dst.logicResources=dst.logicResources||pkg.logicResources;
 dst.renderResourceContexts=dst.renderResourceContexts||pkg.renderResourceContexts;
}
#endif
void configureVulkanProbes(std::vector<uint32_t> probes){
#ifdef GIBOX_VK_TINT
 std::lock_guard<std::mutex> lock(catalogBuildMutex);configuredProbes=std::move(probes);
#else
 (void)probes;
#endif
}
void stageVulkanRegistry(const std::string& shared,const std::vector<std::string>& selected,const std::vector<std::string>& compatibility){
#ifdef GIBOX_VK_TINT
 if(!T().hotReload||!T().enabled)return;
 std::lock_guard<std::mutex> lock(catalogBuildMutex);
 auto signatureOf=[&]{
  std::vector<std::string> signature{shared,libraryStamp(shared)};
  signature.insert(signature.end(),compatibility.begin(),compatibility.end());
  signature.emplace_back();
  for(const auto& name:selected){
   if(name.empty()||name=="."||name==".."||name.find_first_of("/\\")!=name.npos)continue;
   signature.push_back(name);
   for(const auto* manifest:{"model.json","texture.json","profile.json","loading.json","bundle.json"}){
    struct stat info{};
    const auto path=shared+"/models/"+name+"/"+manifest;
    if(stat(path.c_str(),&info)!=0){signature.emplace_back();continue;}
    signature.push_back(std::to_string(info.st_ino)+":"+std::to_string(info.st_size)+":"+
                        std::to_string(info.st_mtim.tv_sec)+":"+std::to_string(info.st_mtim.tv_nsec));
   }
  }
  return signature;
 };
 auto signature=signatureOf();
 if(signature==catalogSignature)return;
 auto next=std::make_shared<StagedCatalog>();
 next->selected=selected;next->compatibility=compatibility;next->probes=configuredProbes;
 uint64_t budget=192ull<<20;
 std::set<const IniGeometry*> sharedBuffers;
 std::set<const customShader::Stage*> sharedStages;
 std::set<std::string> visited;
 const auto first=2+compatibility.size()+1;
 for(size_t i=first;i+5<signature.size();i+=6){
  const auto& name=signature[i];
  if(!visited.insert(name).second)continue;
  std::vector<std::string> files(signature.begin()+i,signature.begin()+i+6);
  files.push_back(shared);
  files.push_back(std::find(compatibility.begin(),compatibility.end(),name)==compatibility.end()?"":"compatibility");
  if(!files[1].empty()||!files[2].empty()||!files[5].empty()){files.push_back(signature[1]);}
  auto& cached=parsedPackages[name];
  if(cached.signature!=files){
   CachedPackage prepared;prepared.signature=std::move(files);
   auto registerPart=[&](const std::string& path,const std::string& session){
    for(auto& note:prepareVulkanSkins(shared,{name},prepared.content,compatibility,path,session)){
     prepared.content.notes.push_back("vulkan-skin-model "+std::move(note));
    }
    for(auto& note:prepareVulkanTextures(shared,{name},prepared.content,path,session)){
     prepared.content.notes.push_back("vulkan-texture-mod "+std::move(note));
    }
   };
   try{
    const auto dir=shared+"/models/"+name;
    if(!exists(dir+"/bundle.json")){registerPart({},{});}
    else{
     const auto session=name+"@"+jstr(JsonParser(text(dir+"/bundle.json")).parse(),"generation",64);
     for(const auto& part:modelBundleParts(dir)){registerPart(part,session);}
    }
   }catch(const std::exception& e){prepared.content.notes.push_back("vulkan-reload-error "+name+"："+e.what());}
   cached=std::move(prepared);
  }
  auto buffers=sharedBuffers;
  auto shaderStages=sharedStages;
  const auto bytes=catalogMeshBytes(cached.content,buffers,shaderStages);
  if(bytes>budget){
   next->notes.push_back("vulkan-skin-model "+name+"：达到模型数据预算，保留原版绘制");
   parsedPackages.erase(name);continue;
  }
  budget-=bytes;sharedBuffers=std::move(buffers);sharedStages=std::move(shaderStages);
  appendPackage(*next,cached.content);
 }
 for(auto it=parsedPackages.begin();it!=parsedPackages.end();){
  if(visited.count(it->first)){++it;}else{it=parsedPackages.erase(it);}
 }
 // Register the installed libraries once, independently of selected scene
 // packages. IB is one possible identity for an untyped hash, not a requirement.
 if(auto program=publicIniProgram(shared,loadIniLibraries(shared,signature[1]));program&&!program->observedSections.empty()){
  next->observers=program;
  for(const auto& [hash,routes]:program->indexObservers)next->probes.push_back(hash);
  for(const auto& [hash,routes]:program->resourceObservers){
   for(const auto& route:routes){
    if(!route.slot&&!route.textureOnly)next->probes.push_back(hash);
    for(const auto& term:route.terms)if(term.slot.kind==ResourceKind::Index)next->probes.push_back(term.hash);
   }
  }
 }
 std::sort(next->probes.begin(),next->probes.end());
 next->probes.erase(std::unique(next->probes.begin(),next->probes.end()),next->probes.end());
 if(signature!=signatureOf())return;
 {
  std::shared_lock<std::shared_mutex> lock(T().registryMutex);
  auto replaced=[&](const auto& previous,const auto& names,const auto& current,const auto& later,auto& out){
   std::set<std::pair<std::string,uint64_t>> versions;
   std::set<std::string> installed(previous.begin(),previous.end());
   for(size_t i=0;i<previous.size();i++){versions.emplace(previous[i],current[i].resourceVersion);}
   for(unsigned i=0;i<later.size();i++){
    if(installed.count(names[i])&&!versions.count({names[i],later[i].resourceVersion})){out.insert(i);}
   }
  };
  replaced(T().skinMods,next->skinMods,sharedSkins,next->skins,next->replaceSkins);
  replaced(T().renderMods,next->renderMods,texturePrograms,next->textures,next->replaceTextures);
 }
 catalogSignature=std::move(signature);std::atomic_store(&stagedCatalog,std::move(next));
#else
 (void)shared;(void)selected;(void)compatibility;
#endif
}
std::vector<std::string> publishVulkanRegistry(bool enabled,const std::vector<std::string>& selected,
                                             const std::vector<std::string>& compatibility,const std::string& fit){
#ifdef GIBOX_VK_TINT
 auto next=std::atomic_load(&stagedCatalog);
 if(!next||next->selected!=selected||next->compatibility!=compatibility)return {};
 const bool gpuReplacement=!next->replaceSkins.empty()||!next->replaceTextures.empty();
 if(enabled&&gpuReplacement&&T().textureUpload.load(std::memory_order_relaxed)==1&&
    !next->gpuPrepared.load(std::memory_order_acquire))return {};
 std::unique_lock<std::shared_mutex> lock(T().registryMutex);
 // The worker may already have staged a newer conversion. Leave that publication for the next tick.
 auto expected=next;
 if(!std::atomic_compare_exchange_strong(&stagedCatalog,&expected,std::shared_ptr<StagedCatalog>{}))return {};
 const bool sameGeometry=sharedSkins.size()==next->skins.size()&&std::equal(sharedSkins.begin(),sharedSkins.end(),next->skins.begin(),
  [](const auto& a,const auto& b){return a.mesh==b.mesh;});
 if(!sameGeometry){++T().skinVersion;}
 next->notes.insert(next->notes.begin(),"vulkan-reload 规则版本 "+std::to_string(T().registryVersion+1)+
  "，模型部件 "+std::to_string(next->skins.size())+"，贴图 MOD "+std::to_string(next->textures.size())+
  "，索引哈希 "+std::to_string(next->probes.size()));
 T().publishRegistration(std::move(static_cast<vkcap::Registration&>(*next)),next->probes);
 const bool resetAnimation=!skinAnimations.empty()||!next->animations.empty();
 sharedSkins.swap(next->skins);sharedImages.swap(next->images);skinAnimations.swap(next->animations);
 pcSkinProfiles.clear();explicitSkinProfiles.clear();
 for(unsigned i=0;i<sharedSkins.size();i++){
  if(const auto& pair=sharedSkins[i].pcSkinInputs){pcSkinProfiles[*pair].insert(i);}
  if(!sharedSkins[i].gpuSkinInputs.empty()){explicitSkinProfiles.insert(i);}
 }
 texturePrograms.swap(next->textures);textureIBPrograms.swap(next->textureIB);
 indexTextureHashes();
 publicObservers=std::move(next->observers);
 ++T().registryVersion;
 T().setSkinReplacement(enabled,true,selected);T().setRenderReplacement(enabled,selected,fit);
 if(resetAnimation){
  selectSkinFrames(nullptr);
  tintObserve([&](auto& state){
   for(auto& [handle,device]:state.devices){
    (void)handle;
    if(device.upload.queued){selectSkinFrames(&device);break;}
   }
  });
 }
 return std::move(next->notes);
#else
 (void)enabled;(void)selected;(void)compatibility;(void)fit;return {};
#endif
}
void preparePaimonTextures(const std::string& modelDir,bool skin){
#ifdef GIBOX_VK_TINT
 const auto summary=readSummary(modelDir);
 require(summary.id==1&&summary.parts.size()==1&&std::any_of(summary.sceneTargets.begin(),summary.sceneTargets.end(),[](const auto& target){
  return target.target.mesh=="Body"&&target.target.vertices==8397&&target.target.submeshes==2&&
   std::find(target.owners.begin(),target.owners.end(),"npc_kanban_paimon")!=target.owners.end();}),"需要与原版派蒙 Body 匹配的已转换场景 MOD");
 const auto m=loadModelFile(modelDir,false,true,-1,summary.generation);
 std::array<std::string,2> material;
 for(const auto& draw:m->parts[0].draws)if(draw.row.slot<material.size()){
  auto& name=material[draw.row.slot];require(name.empty()||name==draw.row.name,"派蒙槽位包含多种材质，无法预加载单一贴图");name=draw.row.name;
 }
 std::map<std::string,MaterialFile> inputs;std::set<std::string> wanted;
 for(const auto& name:material){const auto i=m->materials.find(name);require(i!=m->materials.end(),"派蒙缺少槽 0 或槽 1 的材质");
  const auto& ref=i->second.mainRef;require(ref.present()&&ref.w<=2048&&ref.h<=2048,"派蒙主贴图缺失或超过 2048×2048");
  MaterialFile x;x.original=false;x.mainRef=ref;inputs[name]=x;wanted.insert(name);
 }
 readTextures(modelDir,m->generation,m->blobSize,inputs,wanted);
 if(skin){require(!m->animation.present(),"Vulkan 派蒙：暂不接管 MOD 自定义逐帧网格");paimonSkin=packPaimonSkin(m->parts[0],m->variants.defaults);}
 for(size_t i=0;i<material.size();i++)paimonPixels[i]=inputs.at(material[i]).main;
#else
 (void)modelDir;(void)skin;
#endif
}
// Hooks the loader's two lookup functions; the result and the reason when it cannot are kept in the tracker's stats.
bool install(std::string& detail){
 void* lib=dlopen("libvulkan.so",RTLD_NOW);if(!lib){detail="无法加载 libvulkan.so";vkcap::tracker().installed(false,detail);return false;}
 void* gipa=dlsym(lib,"vkGetInstanceProcAddr");void* gdpa=dlsym(lib,"vkGetDeviceProcAddr");
 if(!gipa||!gdpa){detail="libvulkan.so 没有导出 vkGetInstanceProcAddr / vkGetDeviceProcAddr";vkcap::tracker().installed(false,detail);return false;}
 // The loader's trampolines the wrappers call (see wrap).
 auto get=[lib](auto& slot,const char* name){slot.store(reinterpret_cast<typename std::remove_reference_t<decltype(slot)>::value_type>(dlsym(lib,name)));};
 get(createBuffer,"vkCreateBuffer");get(destroyBuffer,"vkDestroyBuffer");get(bindBufferMemory,"vkBindBufferMemory");get(bindBufferMemory2,"vkBindBufferMemory2");get(bindBufferMemory2KHR,"vkBindBufferMemory2KHR");
 get(mapMemory,"vkMapMemory");get(unmapMemory,"vkUnmapMemory");get(freeMemory,"vkFreeMemory");get(cmdCopyBuffer,"vkCmdCopyBuffer");get(cmdBindIndexBuffer,"vkCmdBindIndexBuffer");
 get(beginCommandBuffer,"vkBeginCommandBuffer");get(cmdDrawIndexed,"vkCmdDrawIndexed");
 if(!createBuffer.load()||!bindBufferMemory.load()||!mapMemory.load()||!cmdCopyBuffer.load()||!cmdBindIndexBuffer.load()){detail="libvulkan.so 没有导出缓冲相关函数";vkcap::tracker().installed(false,detail);return false;}
 if(vkcap::tracker().probing()&&(!beginCommandBuffer.load()||!cmdDrawIndexed.load())){detail="libvulkan.so 没有导出绘制探针入口";vkcap::tracker().installed(false,detail);return false;}
#ifdef GIBOX_VK_TINT
 if(vkcap::tracker().tintHooks||vkcap::tracker().gpuEnabled()){
  if(vkcap::tracker().allSkins||vkcap::tracker().renderTextures){
   get(logicQueuePresent,"vkQueuePresentKHR");
   get(gpuCreateSemaphore,"vkCreateSemaphore");get(gpuDestroySemaphore,"vkDestroySemaphore");
  }
#define TINT_LOAD(F) get(tint##F,"vk" #F);if(vkcap::tracker().tintHooks&&!tint##F.load()){detail="Vulkan 替换缺少 vk" #F;vkcap::tracker().installed(false,detail);return false;}
  TINT_FUNCTIONS(TINT_LOAD)
  TINT_LOAD(CreateDescriptorPool)
#undef TINT_LOAD
#ifdef VK_KHR_maintenance6
  get(tintCmdBindDescriptorSets2,"vkCmdBindDescriptorSets2");
  get(tintCmdBindDescriptorSets2KHR,"vkCmdBindDescriptorSets2KHR");
#endif
  get(tintCmdSetViewportWithCount,"vkCmdSetViewportWithCount");
  get(tintCmdSetViewportWithCountEXT,"vkCmdSetViewportWithCountEXT");
  get(tintUpdateDescriptorSetWithTemplate,"vkUpdateDescriptorSetWithTemplate");
  get(tintUpdateDescriptorSetWithTemplateKHR,"vkUpdateDescriptorSetWithTemplateKHR");
  if(!vkcap::tracker().paimonTextureMod.empty()||vkcap::tracker().allSkins||vkcap::tracker().renderTextures){
#define UPLOAD_LOAD(F) get(up##F,"vk" #F);if(!up##F.load()){detail="派蒙贴图上传缺少 vk" #F;vkcap::tracker().installed(false,detail);return false;}
   UPLOAD_API(UPLOAD_LOAD)
   UPLOAD_HOOKS(UPLOAD_LOAD)
   if(vkcap::tracker().skinnedModel||vkcap::tracker().allSkins||vkcap::tracker().renderTextures){SKIN_HOOKS(UPLOAD_LOAD)}
#undef UPLOAD_LOAD
  }
  else if(vkcap::tracker().gpuEnabled()){
   get(upQueueSubmit,"vkQueueSubmit");
#define GPU_SKIN_LOAD(F) get(up##F,"vk" #F);
   SKIN_HOOKS(GPU_SKIN_LOAD)
#undef GPU_SKIN_LOAD
  }
 }
#define RESOURCE_LOAD(F) get(gpu##F,"vk" #F);
 if(vkcap::tracker().gpuEnabled()){RESOURCE_HOOKS(RESOURCE_LOAD)}
 if(vkcap::tracker().gpuBuffersEnabled()){RESOURCE_BUFFER_HOOKS(RESOURCE_LOAD)}
 if(vkcap::tracker().allSkins){SKIN_HOST_ACCESS(RESOURCE_LOAD) SKIN_EVENT_WAITS(RESOURCE_LOAD)}
 if(vkcap::tracker().renderTextures||vkcap::tracker().allSkins){
  ATTACHMENT_HOOKS(RESOURCE_LOAD)
  SHADER_PASS_HOOKS(RESOURCE_LOAD)
  get(gpuCmdDraw,"vkCmdDraw");
  get(gpuCmdSetScissorWithCount,"vkCmdSetScissorWithCount");
  get(gpuCmdSetScissorWithCountEXT,"vkCmdSetScissorWithCountEXT");
  get(upCreateComputePipelines,"vkCreateComputePipelines");
  get(upCmdDispatch,"vkCmdDispatch");
 }
 if(vkcap::tracker().renderTextures){
  get(gpuCmdBindIndexBuffer2,"vkCmdBindIndexBuffer2");
  get(gpuCmdBindIndexBuffer2KHR,"vkCmdBindIndexBuffer2KHR");
 }
#undef RESOURCE_LOAD
#undef TINT_FUNCTIONS
#undef UPLOAD_API
#undef UPLOAD_HOOKS
#undef SKIN_HOOKS
#undef RESOURCE_HOOKS
#undef RESOURCE_BUFFER_HOOKS
#undef SKIN_HOST_ACCESS
#undef SKIN_EVENT_WAITS
#undef SHADER_PASS_HOOKS
#undef ATTACHMENT_HOOKS
#endif
 // Both stubs are checked before either is written: one of another shape leaves libvulkan.so untouched.
 auto shape=[](void* at){uint32_t w0,w1;std::memcpy(&w0,at,4);std::memcpy(&w1,static_cast<const char*>(at)+4,4);return isB(w0)||(isLanding(w0)&&isB(w1));};
 if(!shape(gipa)||!shape(gdpa)){detail="libvulkan.so 的入口不是 [bti] + b 形式（vkGetInstanceProcAddr "+instructionWords(reinterpret_cast<uintptr_t>(gipa))+"，vkGetDeviceProcAddr "+instructionWords(reinterpret_cast<uintptr_t>(gdpa))+"），未写入";vkcap::tracker().installed(false,detail);return false;}
 uint32_t* island=islandNear(reinterpret_cast<uintptr_t>(gipa));if(!island){detail="在 libvulkan.so 的跳转范围内没有可用的 GIBox 页，未写入";vkcap::tracker().installed(false,detail);return false;}
 Redirect gi,gd;std::string why;
 if(!prepare(reinterpret_cast<uintptr_t>(gipa),reinterpret_cast<void*>(&onGetInstanceProcAddr),island,gi,why)||!prepare(reinterpret_cast<uintptr_t>(gdpa),reinterpret_cast<void*>(&onGetDeviceProcAddr),island+8,gd,why)){
  detail=why+"，未写入";vkcap::tracker().installed(false,detail);return false;}
 instanceProcOriginal=reinterpret_cast<GetProc>(gi.original);deviceProcOriginal=reinterpret_cast<GetProc>(gd.original);
 vkcap::tracker().installed(true,"");   // before the stubs change: a lookup through them already wraps
 if(!patch(island,{&gi,&gd},why)){detail=why;vkcap::tracker().installed(false,detail);return false;}
 detail="vkGetInstanceProcAddr："+gi.what+"；vkGetDeviceProcAddr："+gd.what+"；包装函数调用加载器自己的导出";return true;}
}
