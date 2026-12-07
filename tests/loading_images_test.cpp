#include "loading_images.hpp"
#include <cassert>
#include <iostream>

int main(){
 ms::Bytes pixels(6*4*4,255);
 for(unsigned y=0;y<4;y++)for(unsigned x=0;x<6;x++)pixels[(y*6+x)*4]=uint8_t(x);
 const auto mask=ms::circleAvatar(6,4,std::move(pixels));
 assert(mask.w==4&&mask.h==4&&mask.pixels.size()==64);
 assert(mask.pixels[0]==1&&mask.pixels[3]<255);
 assert(mask.pixels[(1*4+1)*4+3]==255);
 assert(mask.pixels[(2*4+3)*4]==4);
 std::cout<<"Vulkan profile images: PASS (center crop and circular alpha)\n";
}
