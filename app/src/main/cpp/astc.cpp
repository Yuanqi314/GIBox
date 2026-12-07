#include "core.hpp"
#include "loading_images.hpp"
#include <astcenc.h>
#include <array>
#include <memory>

namespace ms {
namespace {
Texture transformLevel(Texture level,bool flip,bool circle,unsigned width,unsigned height,int fit){
 if(flip){
  const auto row=4ull*level.w;
  for(unsigned y=0;y<level.h/2;y++){
   auto* a=level.pixels.data()+y*row;
   std::swap_ranges(a,a+row,level.pixels.data()+(level.h-1-y)*row);
  }
 }
 if(circle){
  auto cropped=circleAvatar(level.w,level.h,std::move(level.pixels));
  cropped.color=level.color;
  return cropped;
 }
 if(fit!=0&&fit!=1)return level;
 Texture fitted{width,height,Bytes(4ull*width*height),1,level.color};
 const float sx=float(width)/level.w,sy=float(height)/level.h;
 const float scale=fit==1?std::max(sx,sy):std::min(sx,sy);
 for(unsigned y=0;y<height;y++)for(unsigned x=0;x<width;x++){
  const float u=(float(x)+.5f-width*.5f)/scale+level.w*.5f;
  const float v=(float(y)+.5f-height*.5f)/scale+level.h*.5f;
  if(u>=0&&u<level.w&&v>=0&&v<level.h){
   std::memcpy(fitted.pixels.data()+4ull*(size_t(y)*width+x),
               level.pixels.data()+4ull*(size_t(v)*level.w+size_t(u)),4);
  }
 }
 return fitted;
}

bool qualityAccepts(const uint8_t* source,const Bytes& decoded,TextureUse use){
 uint64_t colorError=0;
 for(size_t i=0;i<decoded.size();i+=4){
  // Character albedo uses alpha as data. LDR compression is acceptable only if it round-trips.
  if(use!=TextureUse::Ui&&source[i+3]!=decoded[i+3])return false;
  if(use==TextureUse::Ui&&std::abs(int(source[i+3])-int(decoded[i+3]))>5)return false;
  if(use==TextureUse::Normal){
   for(unsigned c=0;c<3;c++)if(std::abs(int(source[i+c])-int(decoded[i+c]))>4)return false;
  }else for(unsigned c=0;c<3;c++){
   const int error=int(source[i+c])-int(decoded[i+c]);
   if(std::abs(error)>64)return false;
   colorError+=unsigned(error*error);
  }
 }
 return colorError<=uint64_t(decoded.size()/4)*3*8*8;
}
}

std::optional<Texture> encodeAstc(Texture input,bool roleLinear,TextureUse use,bool flip,bool circle,float aspect,int fit){
 const auto levels=textureMipCount(input.w,input.h);
 require(input.storage==TextureStorage::Rgba8&&input.w&&input.h&&input.mips&&input.mips<=levels&&
         input.pixels.size()==textureBytes(input.w,input.h,input.mips),"ASTC 输入纹理无效");
 unsigned width=input.w,height=input.h;
 if(circle){width=height=std::min(width,height);}
 else if(aspect>0&&(fit==0||fit==1)){
  const unsigned edge=std::max(width,height);
  width=aspect>=1?edge:unsigned(std::max(1l,std::lround(edge*aspect)));
  height=aspect>=1?unsigned(std::max(1l,std::lround(edge/aspect))):edge;
 }
 const unsigned mips=std::min(input.mips,textureMipCount(width,height));
 Texture rgba{width,height,{},mips,input.color};
 const bool transform=flip||circle||(aspect>0&&(fit==0||fit==1));
 if(transform){
  rgba.pixels.reserve(textureBytes(width,height,mips));
  size_t offset=0;
  unsigned w=input.w,h=input.h,ow=width,oh=height;
  for(unsigned i=0;i<mips;i++){
   const auto bytes=textureLevelBytes(w,h,TextureStorage::Rgba8);
   auto level=transformLevel({w,h,Bytes(input.pixels.begin()+offset,input.pixels.begin()+offset+bytes),1,input.color},
                             flip,circle,ow,oh,aspect>0?fit:-1);
   require(level.w==ow&&level.h==oh,"转换后的贴图 mip 尺寸无效");
   rgba.pixels.insert(rgba.pixels.end(),level.pixels.begin(),level.pixels.end());
   offset+=bytes;w=std::max(1u,w/2);h=std::max(1u,h/2);ow=std::max(1u,ow/2);oh=std::max(1u,oh/2);
  }
 }else{rgba.pixels=std::move(input.pixels);}
 if(use==TextureUse::Exact)return rgba;
 const unsigned block=use==TextureUse::Color?6:4;
 const auto storage=block==6?TextureStorage::Astc6x6:TextureStorage::Astc4x4;
 Texture compressed{width,height,Bytes(textureBytes(width,height,mips,storage)),mips,rgba.color,storage};
 if(compressed.pixels.size()>=rgba.pixels.size())return rgba;
 astcenc_config config{};
 const auto profile=rgba.linear(roleLinear)?ASTCENC_PRF_LDR:ASTCENC_PRF_LDR_SRGB;
 const auto effort=use==TextureUse::Normal?ASTCENC_PRE_MEDIUM:ASTCENC_PRE_FAST;
 if(astcenc_config_init(profile,block,block,1,effort,0,&config)!=ASTCENC_SUCCESS)return rgba;
 astcenc_context* context=nullptr;
 if(astcenc_context_alloc(&config,1,&context,nullptr)!=ASTCENC_SUCCESS)return rgba;
 const std::unique_ptr<astcenc_context,decltype(&astcenc_context_free)> owner(context,astcenc_context_free);
 constexpr astcenc_swizzle swizzle{ASTCENC_SWZ_R,ASTCENC_SWZ_G,ASTCENC_SWZ_B,ASTCENC_SWZ_A};
 size_t rawOffset=0,encodedOffset=0;
 unsigned w=width,h=height;
 for(unsigned mip=0;mip<mips;mip++){
  const auto rawBytes=textureLevelBytes(w,h,TextureStorage::Rgba8);
  const auto encodedBytes=textureLevelBytes(w,h,storage);
  void* slice=rgba.pixels.data()+rawOffset;
  astcenc_image image{w,h,1,ASTCENC_TYPE_U8,&slice};
  auto* destination=compressed.pixels.data()+encodedOffset;
  if(astcenc_compress_image(context,&image,&swizzle,destination,encodedBytes,0)!=ASTCENC_SUCCESS||
     astcenc_compress_reset(context)!=ASTCENC_SUCCESS)return rgba;
  {
   Bytes checked(rawBytes);
   void* output=checked.data();
   astcenc_image decoded{w,h,1,ASTCENC_TYPE_U8,&output};
   if(astcenc_decompress_image(context,destination,encodedBytes,&decoded,&swizzle,0)!=ASTCENC_SUCCESS||
      astcenc_decompress_reset(context)!=ASTCENC_SUCCESS||
      !qualityAccepts(static_cast<const uint8_t*>(slice),checked,use))return rgba;
  }
  rawOffset+=rawBytes;encodedOffset+=encodedBytes;w=std::max(1u,w/2);h=std::max(1u,h/2);
 }
 return compressed;
}
}
