// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

namespace ms::gimiText {
struct Quad {
 std::array<float,4> rect,texels,colour;
};
static_assert(sizeof(Quad)==48,"Text shader uses three consecutive float4 values");

inline bool layout(const std::vector<uint8_t>& source,const std::vector<uint8_t>& parameters,
                   const std::vector<uint8_t>& atlas,unsigned atlasWidth,unsigned atlasHeight,
                   float width,float height,float dpi,std::vector<Quad>& quads){
 constexpr size_t maximumTextBytes=65536;
 struct Parameters {std::array<float,4> rect,colour,background;float borderX,borderY,hAnchor,vAnchor,align,scale;} p;
 static_assert(sizeof(p)==18*sizeof(float),"GIMIv8 TextParams uses 18 floats");
 if(source.empty()||source.size()>maximumTextBytes||parameters.size()<sizeof(p)||
    atlasWidth<16||atlasHeight<12||atlasWidth%16||atlasHeight%6||
    uint64_t(atlasWidth)*atlasHeight>atlas.size()/4||!(width>0&&height>0&&dpi>=0)||
    !std::isfinite(width)||!std::isfinite(height)||!std::isfinite(dpi))return false;
 std::memcpy(&p,parameters.data(),sizeof(p));
 for(size_t offset=0;offset<sizeof(p);offset+=sizeof(float)){
  float value;
  std::memcpy(&value,parameters.data()+offset,sizeof(value));
  if(!std::isfinite(value)||std::abs(value)>4096.f)return false;
 }
 if(!(p.scale>0&&p.rect[2]>p.rect[0])||(!p.vAnchor&&p.rect[1]<p.rect[3]))return false;

 const auto cellWidth=atlasWidth/16,cellHeight=atlasHeight/6;
 const auto glyphWidth=[&](uint8_t c){
  const auto x=15*cellWidth+c%16,y=5*cellHeight+(c/16-2)*2;
  if(x>=atlasWidth||y>=atlasHeight)return cellWidth;
  return std::min(cellWidth,unsigned(atlas[(size_t(y)*atlasWidth+x)*4]));
 };
 std::vector<uint8_t> text;
 text.reserve(source.size());
 for(size_t i=0;i<source.size()&&source[i];++i){
  const auto c=source[i];
  if(c=='\r'){
   if(i+1<source.size()&&source[i+1]=='\n'){++i;}
   text.push_back('\n');
  }else if(c=='\n'||(c>=32&&c<127)){text.push_back(c);}
  else if(c=='\t'){text.insert(text.end(),4,uint8_t(' '));}
  else if((c&0xc0)!=0x80){text.push_back('?');}
 }
 if(text.size()>maximumTextBytes)return false;
 if(text.empty())return true;
 quads.reserve(text.size()+1);

 const float scale=p.scale*std::max(1.f,dpi/120.f);
 const float xScale=2.f*scale/width,yStep=2.f*scale*cellHeight/height;
 const float lineLimit=p.rect[2]-p.rect[0];
 struct Line {size_t begin,end;float width;};
 std::vector<Line> lines;
 float longest=0;
 for(size_t begin=0;begin<text.size();){
  size_t end=begin,space=std::numeric_limits<size_t>::max();
  float lineWidth=0,beforeSpace=0;
  bool wrappedSpace=false;
  while(end<text.size()&&text[end]!='\n'){
   const auto c=text[end];
   if(c==' '){space=end;beforeSpace=lineWidth;}
   lineWidth+=glyphWidth(c)*xScale;
   ++end;
   if(lineWidth<lineLimit)continue;
   if(space!=std::numeric_limits<size_t>::max()){
    end=space+1;lineWidth=beforeSpace;
    wrappedSpace=true;
   }
   break;
  }
  const bool newline=end<text.size()&&text[end]=='\n';
  lines.push_back({begin,wrappedSpace?end-1:end,lineWidth});
  longest=std::max(longest,lineWidth);
  begin=end+unsigned(newline);
 }
 auto r=p.rect;
 const auto centreX=(r[0]+r[2])*0.5f,centreY=(r[1]+r[3])*0.5f;
 const auto textHeight=yStep*lines.size();
 if(p.hAnchor==1){r[2]=r[0]+longest;}
 if(p.hAnchor==2){r[0]=centreX-longest*0.5f;r[2]=centreX+longest*0.5f;}
 if(p.hAnchor==3){r[0]=r[2]-longest;}
 if(p.vAnchor==1){r[3]=r[1]-textHeight;}
 if(p.vAnchor==2){r[1]=centreY+textHeight*0.5f;r[3]=centreY-textHeight*0.5f;}
 if(p.vAnchor==3){r[1]=r[3]+textHeight;}
 if(p.background[3]!=0){
  quads.push_back({{r[0]-p.borderX,r[1]+p.borderY,r[2]+p.borderX,r[3]-p.borderY},{-1,-1,-1,-1},p.background});
 }
 float y=r[1];
 for(const auto& line:lines){
  const float alignment=p.align==2?1.f:p.align==1?0.5f:0.f;
  float x=r[0]+(r[2]-r[0]-line.width)*alignment;
  for(size_t index=line.begin;index<line.end;++index){
   const auto c=text[index];
   const auto metric=glyphWidth(c);
   const auto next=x+metric*xScale;
   if(c!=' '&&metric){
    const float u=(c%16)*cellWidth,v=(c/16-2)*cellHeight;
    quads.push_back({{x,y,next,y-yStep},{u,v,u+metric,v+cellHeight},p.colour});
   }
   x=next;
  }
  y-=yStep;
 }
 return true;
}
} // namespace ms::gimiText
