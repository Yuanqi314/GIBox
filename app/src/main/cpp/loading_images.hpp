#pragma once
#include "core.hpp"
#include <array>

namespace ms {
inline constexpr std::array<const char*,2> profileRoles{"avatar","namecard"};
inline Texture circleAvatar(unsigned w,unsigned h,Bytes pixels){
  unsigned edge=std::min(w,h),left=(w-edge)/2,bottom=(h-edge)/2;
  Texture result{edge,edge,Bytes(size_t(edge)*edge*4)};
  float radius=float(edge)*.5f;
  for(unsigned y=0;y<edge;y++){
   auto* row=result.pixels.data()+size_t(y)*edge*4;
   std::memcpy(row,pixels.data()+(size_t(bottom+y)*w+left)*4,size_t(edge)*4);
   float dy=float(y)+.5f-radius;
   for(unsigned x=0;x<edge;x++){
    float dx=float(x)+.5f-radius;
    float coverage=std::clamp(radius+.5f-std::sqrt(dx*dx+dy*dy),0.f,1.f);
    auto& alpha=row[4*x+3];alpha=uint8_t(std::lround(alpha*coverage));
   }
  }
  return result;
 }
}
