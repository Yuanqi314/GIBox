// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ms::vkattachments {

struct Image {
 VkFormat format;
 VkExtent2D size;
 VkImageUsageFlags usage;
 VkSampleCountFlagBits samples;
 uint32_t mips,layers;
 uint64_t generation;
 bool exclusive=false,cube=false;
};
struct View {
 VkImage image;
 VkFormat format;
 VkImageSubresourceRange range;
 uint64_t generation,imageGeneration;
 VkImageViewType type=VK_IMAGE_VIEW_TYPE_2D;
};
struct ImageSpec {
 VkFormat format;
 VkExtent2D size;
 VkSampleCountFlagBits samples;
 VkImageUsageFlags usage;
 uint32_t mips,layers;
 VkImageSubresourceRange range;
 VkImageViewType type=VK_IMAGE_VIEW_TYPE_2D;
 auto key()const{
  return std::tie(format,size.width,size.height,samples,usage,mips,layers,range.aspectMask,
                  range.baseMipLevel,range.levelCount,range.baseArrayLayer,range.layerCount,type);
 }
 bool operator<(const ImageSpec& other)const{return key()<other.key();}
 VkImageCreateInfo create()const{
  const VkImageCreateFlags flags=type==VK_IMAGE_VIEW_TYPE_CUBE?VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT:0;
  return {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,nullptr,flags,VK_IMAGE_TYPE_2D,format,{size.width,size.height,1},mips,layers,
          samples,VK_IMAGE_TILING_OPTIMAL,usage,VK_SHARING_MODE_EXCLUSIVE,0,nullptr,VK_IMAGE_LAYOUT_UNDEFINED};
 }
};
struct Reference {
 uint32_t attachment=VK_ATTACHMENT_UNUSED;
 VkImageLayout layout=VK_IMAGE_LAYOUT_UNDEFINED;
};
struct Subpass {
 std::array<Reference,8> color{};
 Reference depth{};
 unsigned colorCount=0;
 bool simpleOutputs=false;
};
struct RenderPass {
 std::vector<Subpass> subpasses;
 std::vector<VkAttachmentDescription> attachments;
 uint64_t generation=0;
 std::vector<VkSubpassDependency> dependencies{};
 bool resumeCompatible=false;
};
struct Framebuffer {
 std::vector<std::pair<VkImageView,uint64_t>> views;
 VkExtent2D size{};
 uint32_t layers=0;
 uint64_t generation=0;
};
struct Recording {
 VkRenderPass pass{};
 VkFramebuffer framebuffer{};
 VkRect2D area{};
 uint64_t passGeneration=0,framebufferGeneration=0;
 uint32_t subpass=0;
 bool inlineCommands=false;
 bool legacy=true;
};
struct Target {
 VkImage image;
 VkImageView view;
 VkFormat format;
 VkExtent2D size;
 VkExtent2D imageSize;
 VkImageLayout layout;
 VkImageSubresourceRange range;
 VkImageUsageFlags usage;
 VkSampleCountFlagBits samples;
 uint64_t viewGeneration;
 uint32_t attachmentIndex;
};
struct ResumePass {
 std::vector<VkAttachmentDescription> definitions;
 std::vector<VkSubpassDependency> dependencies;
 std::array<VkAttachmentReference,8> color{};
 VkAttachmentReference depth{VK_ATTACHMENT_UNUSED,VK_IMAGE_LAYOUT_UNDEFINED};
 uint32_t colorCount=0;
 VkSubpassDescription subpass()const{
  return {0,VK_PIPELINE_BIND_POINT_GRAPHICS,0,nullptr,colorCount,color.data(),nullptr,
          depth.attachment==VK_ATTACHMENT_UNUSED?nullptr:&depth,0,nullptr};
 }
 VkRenderPassCreateInfo info(const VkSubpassDescription& sub)const{
  return {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,nullptr,0,uint32_t(definitions.size()),definitions.data(),
          1,&sub,uint32_t(dependencies.size()),dependencies.data()};
 }
 VkResult create(VkDevice device,PFN_vkCreateRenderPass createPass,VkRenderPass& pass)const{
  const auto sub=subpass();
  const auto definition=info(sub);
  return createPass(device,&definition,nullptr,&pass);
 }
};
struct PreservedPasses {
 ResumePass first, resume, final;
};
struct Clear {
 VkClearAttachment attachment{};
 VkClearRect rect{};
 void record(PFN_vkCmdClearAttachments command,VkCommandBuffer buffer)const{command(buffer,1,&attachment,1,&rect);}
};
inline VkImageAspectFlags imageAspects(VkFormat format){
 switch(format){
  case VK_FORMAT_D16_UNORM:case VK_FORMAT_X8_D24_UNORM_PACK32:case VK_FORMAT_D32_SFLOAT:return VK_IMAGE_ASPECT_DEPTH_BIT;
  case VK_FORMAT_S8_UINT:return VK_IMAGE_ASPECT_STENCIL_BIT;
  case VK_FORMAT_D16_UNORM_S8_UINT:case VK_FORMAT_D24_UNORM_S8_UINT:case VK_FORMAT_D32_SFLOAT_S8_UINT:
   return VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
  default:return VK_IMAGE_ASPECT_COLOR_BIT;
 }
}
inline VkExtent2D mipExtent(VkExtent2D image,uint32_t level){
 const auto shift=std::min(level,31u);
 return {std::max(image.width>>shift,1u),std::max(image.height>>shift,1u)};
}
inline bool floatClearFormat(VkFormat format){
 switch(format){
  case VK_FORMAT_R8_UNORM:case VK_FORMAT_R8_SNORM:case VK_FORMAT_R8_SRGB:
  case VK_FORMAT_R8G8_UNORM:case VK_FORMAT_R8G8_SNORM:case VK_FORMAT_R8G8_SRGB:
  case VK_FORMAT_R8G8B8_UNORM:case VK_FORMAT_R8G8B8_SNORM:case VK_FORMAT_R8G8B8_SRGB:
  case VK_FORMAT_B8G8R8_UNORM:case VK_FORMAT_B8G8R8_SNORM:case VK_FORMAT_B8G8R8_SRGB:
  case VK_FORMAT_R8G8B8A8_UNORM:case VK_FORMAT_R8G8B8A8_SNORM:case VK_FORMAT_R8G8B8A8_SRGB:
  case VK_FORMAT_B8G8R8A8_UNORM:case VK_FORMAT_B8G8R8A8_SNORM:case VK_FORMAT_B8G8R8A8_SRGB:
  case VK_FORMAT_A8B8G8R8_UNORM_PACK32:case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
  case VK_FORMAT_A2R10G10B10_UNORM_PACK32:case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
  case VK_FORMAT_R16_UNORM:case VK_FORMAT_R16_SNORM:case VK_FORMAT_R16_SFLOAT:
  case VK_FORMAT_R16G16_UNORM:case VK_FORMAT_R16G16_SNORM:case VK_FORMAT_R16G16_SFLOAT:
  case VK_FORMAT_R16G16B16_UNORM:case VK_FORMAT_R16G16B16_SNORM:case VK_FORMAT_R16G16B16_SFLOAT:
  case VK_FORMAT_R16G16B16A16_UNORM:case VK_FORMAT_R16G16B16A16_SNORM:case VK_FORMAT_R16G16B16A16_SFLOAT:
  case VK_FORMAT_R32_SFLOAT:case VK_FORMAT_R32G32_SFLOAT:case VK_FORMAT_R32G32B32_SFLOAT:case VK_FORMAT_R32G32B32A32_SFLOAT:
  case VK_FORMAT_B10G11R11_UFLOAT_PACK32:case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32:return true;
  default:return false;
 }
}

struct Catalog {
 struct Swapchain {
  VkFormat format;
  VkExtent2D size;
  VkImageUsageFlags usage;
  VkPresentModeKHR mode;
  std::vector<VkImage> images;
 };
 std::unordered_map<VkImage,Image> images;
 std::unordered_map<VkImageView,View> views;
 std::unordered_map<VkRenderPass,RenderPass> passes;
 std::unordered_map<VkFramebuffer,Framebuffer> framebuffers;
 std::unordered_map<VkSwapchainKHR,Swapchain> swapchains;
 uint64_t generation=0;

 void image(VkImage handle,const VkImageCreateInfo& info){
  images.erase(handle);
  if(info.imageType!=VK_IMAGE_TYPE_2D||(info.flags&~VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT)||info.pNext||
     !(info.usage&(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)))return;
  images.insert_or_assign(handle,Image{info.format,{info.extent.width,info.extent.height},info.usage,info.samples,
                                       info.mipLevels,info.arrayLayers,++generation,info.sharingMode==VK_SHARING_MODE_EXCLUSIVE,
                                       bool(info.flags&VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT)});
 }
 void swapchain(VkSwapchainKHR handle,const VkSwapchainCreateInfoKHR& info){
  if(info.flags||info.pNext||info.imageArrayLayers!=1||!(info.imageUsage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))return;
  swapchains.emplace(handle,Swapchain{info.imageFormat,info.imageExtent,info.imageUsage,info.presentMode,{}});
 }
 void swapchainImages(VkSwapchainKHR handle,const VkImage* handles,uint32_t count){
  const auto found=swapchains.find(handle);
  if(found==swapchains.end()||!handles)return;
  auto& swap=found->second;
  for(uint32_t i=0;i<count;++i){
   const auto image=handles[i];
   if(!image||std::find(swap.images.begin(),swap.images.end(),image)!=swap.images.end())continue;
   swap.images.push_back(image);
   images.insert_or_assign(image,Image{swap.format,swap.size,swap.usage,VK_SAMPLE_COUNT_1_BIT,1,1,++generation,false});
  }
 }
 void forgetSwapchain(VkSwapchainKHR handle){
  const auto found=swapchains.find(handle);
  if(found==swapchains.end())return;
  for(const auto image:found->second.images){images.erase(image);}
  swapchains.erase(found);
 }
 void view(VkImageView handle,const VkImageViewCreateInfo& info){
  views.erase(handle);
  const auto image=images.find(info.image);
  if(image==images.end()||info.flags||info.pNext||info.format!=image->second.format)return;
  if(info.viewType!=VK_IMAGE_VIEW_TYPE_2D&&info.viewType!=VK_IMAGE_VIEW_TYPE_2D_ARRAY&&
     !(info.viewType==VK_IMAGE_VIEW_TYPE_CUBE&&image->second.cube))return;
  auto range=info.subresourceRange;
  if(range.baseMipLevel>=image->second.mips||range.baseArrayLayer>=image->second.layers)return;
  if(range.levelCount==VK_REMAINING_MIP_LEVELS){range.levelCount=image->second.mips-range.baseMipLevel;}
  if(range.layerCount==VK_REMAINING_ARRAY_LAYERS){range.layerCount=image->second.layers-range.baseArrayLayer;}
  if(!range.levelCount||!range.layerCount||range.levelCount>image->second.mips-range.baseMipLevel||
     range.layerCount>image->second.layers-range.baseArrayLayer||
     (info.viewType==VK_IMAGE_VIEW_TYPE_2D&&range.layerCount!=1)||
     (info.viewType==VK_IMAGE_VIEW_TYPE_CUBE&&range.layerCount!=6))return;
  views.insert_or_assign(handle,View{info.image,info.format,range,++generation,image->second.generation,info.viewType});
 }
 void framebuffer(VkFramebuffer handle,const VkFramebufferCreateInfo& info){
  framebuffers.erase(handle);
  if(info.flags||info.pNext||info.layers!=1||info.attachmentCount>32||(info.attachmentCount&&!info.pAttachments))return;
  Framebuffer captured;
  captured.size={info.width,info.height};captured.layers=info.layers;captured.generation=++generation;
  for(uint32_t i=0;i<info.attachmentCount;++i){
   const auto view=views.find(info.pAttachments[i]);
   captured.views.emplace_back(info.pAttachments[i],view==views.end()?0:view->second.generation);
  }
  framebuffers.insert_or_assign(handle,std::move(captured));
 }
 static bool simple(const VkAttachmentDescription&){return true;}
 static bool simple(const VkAttachmentDescription2& info){return !info.pNext;}
 static bool simple(const VkSubpassDescription&){return true;}
 static bool simple(const VkSubpassDescription2& info){return !info.pNext&&!info.viewMask;}
 static bool simple(const VkAttachmentReference&){return true;}
 static bool simple(const VkAttachmentReference2& info){return !info.pNext;}
 template<class Info>void pass(VkRenderPass handle,const Info& info){
  passes.erase(handle);
  if(info.flags||info.pNext||!info.pSubpasses||!info.subpassCount||info.subpassCount>32||
     info.attachmentCount>32||(info.attachmentCount&&!info.pAttachments))return;
  RenderPass captured;
  for(uint32_t i=0;i<info.attachmentCount;++i){
   const auto& at=info.pAttachments[i];
   if(!simple(at))return;
   captured.attachments.push_back({at.flags,at.format,at.samples,at.loadOp,at.storeOp,at.stencilLoadOp,at.stencilStoreOp,
                                   at.initialLayout,at.finalLayout});
  }
  for(uint32_t i=0;i<info.subpassCount;++i){
   const auto& pass=info.pSubpasses[i];
   if(pass.pipelineBindPoint!=VK_PIPELINE_BIND_POINT_GRAPHICS||pass.flags||!simple(pass)||
      pass.colorAttachmentCount>8||(pass.colorAttachmentCount&&!pass.pColorAttachments))return;
   Subpass subpass;
   subpass.colorCount=pass.colorAttachmentCount;
   subpass.simpleOutputs=!pass.inputAttachmentCount&&!pass.pResolveAttachments&&!pass.preserveAttachmentCount;
   for(uint32_t j=0;j<pass.colorAttachmentCount;++j){
    const auto& at=pass.pColorAttachments[j];
    if(!simple(at))return;
    subpass.color[j]={at.attachment,at.layout};
   }
   if(pass.pDepthStencilAttachment){
    const auto& at=*pass.pDepthStencilAttachment;
    if(!simple(at))return;
    subpass.depth={at.attachment,at.layout};
   }
   captured.subpasses.push_back(subpass);
  }
  if constexpr(std::is_same_v<Info,VkRenderPassCreateInfo>){
   if(info.subpassCount==1&&captured.subpasses.front().simpleOutputs&&info.dependencyCount<=32&&
      (!info.dependencyCount||info.pDependencies)){
    captured.resumeCompatible=true;
    for(unsigned i=0;i<info.dependencyCount;++i){
     const auto& d=info.pDependencies[i];
     if(d.srcSubpass!=VK_SUBPASS_EXTERNAL&&d.dstSubpass!=VK_SUBPASS_EXTERNAL){captured.resumeCompatible=false;break;}
     captured.dependencies.push_back(d);
    }
   }
  }
  captured.generation=++generation;
  passes.insert_or_assign(handle,std::move(captured));
 }
 Recording begin(const VkRenderPassBeginInfo& info,VkSubpassContents contents)const{
  const auto pass=passes.find(info.renderPass);
  const auto frame=framebuffers.find(info.framebuffer);
  if(info.pNext||pass==passes.end()||frame==framebuffers.end())return {};
  return {info.renderPass,info.framebuffer,info.renderArea,pass->second.generation,frame->second.generation,0,
          contents==VK_SUBPASS_CONTENTS_INLINE};
 }
 const Image* describe(VkImageView handle,uint64_t generation)const{
  const auto view=views.find(handle);
  if(view==views.end()||view->second.generation!=generation)return nullptr;
  const auto image=images.find(view->second.image);
  return image!=images.end()&&image->second.generation==view->second.imageGeneration?&image->second:nullptr;
 }
 std::optional<ImageSpec> temporarySpec(VkImageView handle,uint64_t generation)const{
  const auto* image=describe(handle,generation);
  if(!image)return {};
  const auto& view=views.at(handle);
  const auto attach=image->usage&(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
  if(!attach||!view.range.aspectMask)return {};
  const auto usage=attach|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
  return ImageSpec{image->format,image->size,image->samples,usage,image->mips,image->layers,view.range,view.type};
 }
 std::optional<Target> target(const Recording& recording,std::optional<unsigned> color,bool* empty=nullptr,
                              const Framebuffer* replacement=nullptr)const{
  if(empty){*empty=false;}
  if(!recording.inlineCommands)return {};
  const auto pass=passes.find(recording.pass);
  const auto frame=framebuffers.find(recording.framebuffer);
  if(pass==passes.end()||frame==framebuffers.end()||pass->second.generation!=recording.passGeneration||
     frame->second.generation!=recording.framebufferGeneration||recording.subpass>=pass->second.subpasses.size()||
     (color&&*color>=8))return {};
  const auto& sub=pass->second.subpasses[recording.subpass];
  const auto& ref=color?sub.color[*color]:sub.depth;
  if(ref.attachment==VK_ATTACHMENT_UNUSED){if(empty){*empty=true;}return {};}
  const auto& attachments=replacement?replacement->views:frame->second.views;
  if(ref.attachment>=attachments.size()||ref.attachment>=pass->second.attachments.size())return {};
  const auto [handle,generation]=attachments[ref.attachment];
  const auto view=views.find(handle);
  if(view==views.end()||view->second.generation!=generation||view->second.range.levelCount!=1||
     view->second.range.layerCount!=1||view->second.type==VK_IMAGE_VIEW_TYPE_CUBE)return {};
  const auto image=images.find(view->second.image);
  if(image==images.end()||image->second.generation!=view->second.imageGeneration)return {};
  const auto& source=image->second;
  const auto& definition=pass->second.attachments[ref.attachment];
  if(source.format!=definition.format||source.samples!=definition.samples)return {};
  const auto size=mipExtent(source.size,view->second.range.baseMipLevel);
  return Target{view->second.image,handle,view->second.format,size,source.size,ref.layout,view->second.range,
                source.usage,source.samples,view->second.generation,ref.attachment};
 }
 std::optional<std::pair<std::optional<unsigned>,Target>> bound(const Recording& recording,VkImageView view,uint64_t generation,
                                                               const Framebuffer* replacement=nullptr)const{
  for(unsigned i=0;i<=8;++i){
   const auto slot=i<8?std::optional<unsigned>(i):std::nullopt;
   const auto candidate=target(recording,slot,nullptr,replacement);
   if(candidate&&candidate->view==view&&candidate->viewGeneration==generation)return std::make_pair(slot,*candidate);
  }
  return {};
 }
 std::optional<Target> backBuffer(const Recording& recording)const{
  if(swapchains.empty())return {};
  std::optional<Target> candidate;
  for(unsigned slot=0;slot<8;++slot){
   const auto view=target(recording,slot);
   if(!view)continue;
   const auto belongs=[&](const auto& entry){
    const auto& images=entry.second.images;
    return std::find(images.begin(),images.end(),view->image)!=images.end();
   };
   if(!std::any_of(swapchains.begin(),swapchains.end(),belongs))continue;
   if(candidate&&candidate->view!=view->view)return {};
   candidate=view;
  }
  return candidate;
 }
 bool resume(const Recording& recording,ResumePass* recipe=nullptr)const{
  return resumeRecipe(recording,recipe,false);
 }
 bool canPreserve(const Recording& recording)const{
  return resumeRecipe(recording,nullptr,true);
 }
 bool resumePreserved(const Recording& recording,ResumePass& recipe)const{
  return resumeRecipe(recording,&recipe,true);
 }
 std::optional<PreservedPasses> preserve(const Recording& recording)const{
  PreservedPasses result;
  if(!resumeRecipe(recording,&result.resume,true))return {};
  result.first=result.final=result.resume;
  const auto& original=passes.at(recording.pass).attachments;
  for(size_t i=0;i<original.size();++i){
   auto& first=result.first.definitions[i];
   auto& final=result.final.definitions[i];
   first.loadOp=original[i].loadOp;
   first.stencilLoadOp=original[i].stencilLoadOp;
   first.initialLayout=original[i].initialLayout;
   final.storeOp=original[i].storeOp;
   final.stencilStoreOp=original[i].stencilStoreOp;
  }
  return result;
 }
 private:
 bool resumeRecipe(const Recording& recording,ResumePass* recipe,bool preserveNone)const{
  const auto found=passes.find(recording.pass);
  if(!recording.legacy||found==passes.end()||!found->second.resumeCompatible||recording.subpass)return false;
  const auto& original=found->second;
  const auto& sub=original.subpasses.front();
  if(preserveNone){
   const auto frame=framebuffers.find(recording.framebuffer);
   const auto& area=recording.area;
   if(frame==framebuffers.end()||area.offset.x||area.offset.y||
      area.extent.width!=frame->second.size.width||area.extent.height!=frame->second.size.height)return false;
  }
  if(recipe){*recipe={original.attachments,original.dependencies};recipe->colorCount=sub.colorCount;}
  std::array<bool,32> stored{};
  std::array<VkImage,32> imagesInPass{};
  bool needsPreservation=false;
  const auto attach=[&](Reference ref,std::optional<unsigned> slot,VkAttachmentReference* replacement){
   if(replacement){*replacement={ref.attachment,ref.layout};}
   if(ref.attachment==VK_ATTACHMENT_UNUSED)return true;
   const auto source=target(recording,slot);
   if(!source||stored[ref.attachment]||(source->usage&VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT))return false;
   const auto& desc=original.attachments[ref.attachment];
   const auto aspects=source->range.aspectMask;
   const auto main=aspects&(VK_IMAGE_ASPECT_COLOR_BIT|VK_IMAGE_ASPECT_DEPTH_BIT);
   const bool stencil=bool(aspects&VK_IMAGE_ASPECT_STENCIL_BIT);
   if(desc.flags||aspects!=imageAspects(desc.format))return false;
   const auto validStore=[&](VkAttachmentStoreOp op){
    if(op==VK_ATTACHMENT_STORE_OP_STORE)return true;
    if(!preserveNone||op!=VK_ATTACHMENT_STORE_OP_NONE)return false;
    needsPreservation=true;
    return true;
   };
   if((main&&!validStore(desc.storeOp))||(stencil&&!validStore(desc.stencilStoreOp)))return false;
   if(preserveNone){
    // Each reopened pass uses the actual final layout of the interrupted pass.
    // Exclude attachments that can be shared with an independent queue or aliased in the framebuffer.
    const auto layout=desc.finalLayout;
    if(!images.at(source->image).exclusive||source->samples!=VK_SAMPLE_COUNT_1_BIT||
       std::find(imagesInPass.begin(),imagesInPass.end(),source->image)!=imagesInPass.end()||
       (layout!=VK_IMAGE_LAYOUT_GENERAL&&layout!=ref.layout))return false;
    imagesInPass[ref.attachment]=source->image;
   }
   stored[ref.attachment]=true;
   if(recipe){
    auto& restored=recipe->definitions[ref.attachment];
    if(main){restored.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;restored.storeOp=VK_ATTACHMENT_STORE_OP_STORE;}
    else{restored.loadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;}
    if(stencil){restored.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_LOAD;restored.stencilStoreOp=VK_ATTACHMENT_STORE_OP_STORE;}
    else{restored.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;}
    restored.initialLayout=restored.finalLayout;
   }
   return true;
  };
  for(unsigned i=0;i<sub.colorCount;++i){if(!attach(sub.color[i],i,recipe?&recipe->color[i]:nullptr))return false;}
  return attach(sub.depth,{},recipe?&recipe->depth:nullptr)&&
         size_t(std::count(stored.begin(),stored.end(),true))==original.attachments.size()&&
         (!preserveNone||needsPreservation);
 }
 public:
 std::optional<Clear> clear(const Recording& recording,std::optional<unsigned> color,const std::array<float,4>& values,
                            uint8_t stencil,bool depthOnly,bool stencilOnly,const Framebuffer* replacement=nullptr)const{
  const auto current=target(recording,color,nullptr,replacement);
  if(!current)return {};
  const auto& area=recording.area;
  if(area.offset.x||area.offset.y||!area.extent.width||!area.extent.height||
     area.extent.width!=current->size.width||area.extent.height!=current->size.height)return {};
  Clear result;
  result.rect={area,0,1};
  auto& clear=result.attachment;
  const auto layout=current->layout;
  const bool writable=layout==VK_IMAGE_LAYOUT_GENERAL||layout==VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
  if(color){
   if(!(current->usage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)||current->range.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT||
      !(writable||layout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)||!floatClearFormat(current->format)||
      std::any_of(values.begin(),values.end(),[](float v){return !std::isfinite(v);}))return {};
   clear.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT;clear.colorAttachment=*color;
   std::copy(values.begin(),values.end(),clear.clearValue.color.float32);
  }else{
   const auto depth=VK_IMAGE_ASPECT_DEPTH_BIT,stencilBit=VK_IMAGE_ASPECT_STENCIL_BIT;
   const auto available=current->range.aspectMask&(depth|stencilBit);
   clear.aspectMask=depthOnly?depth:stencilOnly?stencilBit:available;
   if(!(current->usage&VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)||!clear.aspectMask||
      (clear.aspectMask&available)!=clear.aspectMask)return {};
   if(!(writable||layout==VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL||
       (clear.aspectMask==depth&&(layout==VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL||
                                   layout==VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL))||
       (clear.aspectMask==stencilBit&&(layout==VK_IMAGE_LAYOUT_STENCIL_ATTACHMENT_OPTIMAL||
                                        layout==VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL))))return {};
   if((clear.aspectMask&depth)&&(!(values[0]>=0)||values[0]>1))return {};
   clear.clearValue.depthStencil={(clear.aspectMask&depth)?values[0]:0.f,stencil};
  }
  return result;
 }
};

}  // namespace ms::vkattachments
