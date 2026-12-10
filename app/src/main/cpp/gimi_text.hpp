// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <tuple>
#include <vector>

namespace ms::gimiText {
struct Quad {
 std::array<float,4> rect,texels,colour;
};
static_assert(sizeof(Quad)==48,"Text shader uses three consecutive float4 values");

enum class Mode { Automatic, Guide, Notification };
enum class Control { Previous, Next, Close };
struct Button {std::array<float,4> rect;Control action;};
struct Viewport {
 unsigned renderWidth,renderHeight,windowWidth=0,windowHeight=0,dpi=96;
 std::array<unsigned,4> insets{}; // Window pixels, in left/top/right/bottom order.
 bool operator==(const Viewport& other)const{
  return std::tie(renderWidth,renderHeight,windowWidth,windowHeight,dpi,insets)==
         std::tie(other.renderWidth,other.renderHeight,other.windowWidth,other.windowHeight,other.dpi,other.insets);
 }
};
struct Page {
 std::vector<Quad> quads;
 std::vector<Button> buttons;
 unsigned count=1,index=0;
};

inline bool layout(const std::vector<uint8_t>& source,const std::vector<uint8_t>& parameters,
                   const std::vector<uint8_t>& atlas,unsigned atlasWidth,unsigned atlasHeight,
                   const Viewport& viewport,Mode mode,unsigned page,Page& result){
 result={};
 constexpr size_t maximumTextBytes=65536;
 struct Parameters {std::array<float,4> rect,colour,background;float borderX,borderY,hAnchor,vAnchor,align,scale;} p;
 static_assert(sizeof(p)==18*sizeof(float),"GIMIv8 TextParams uses 18 floats");
 if(source.empty()||source.size()>maximumTextBytes||parameters.size()<sizeof(p)||
    atlasWidth<16||atlasHeight<12||atlasWidth%16||atlasHeight%6||
    uint64_t(atlasWidth)*atlasHeight>atlas.size()/4||!viewport.renderWidth||!viewport.renderHeight)return false;
 std::memcpy(&p,parameters.data(),sizeof(p));
 for(size_t offset=0;offset<sizeof(p);offset+=sizeof(float)){
  float value;
  std::memcpy(&value,parameters.data()+offset,sizeof(value));
  if(!std::isfinite(value)||std::abs(value)>4096.f)return false;
 }
 if(!(p.scale>0&&p.rect[2]>p.rect[0])||(!p.vAnchor&&p.rect[1]<p.rect[3]))return false;

 const auto width=float(viewport.windowWidth?viewport.windowWidth:viewport.renderWidth);
 const auto height=float(viewport.windowHeight?viewport.windowHeight:viewport.renderHeight);
 const auto shortSide=std::min(width,height);
 const auto density=std::clamp(float(viewport.dpi)/160.f,0.75f,4.f);
 const auto edge=std::min(8.f*density,shortSide*.035f);
 const auto inset=[&](unsigned side,float size){
  return (std::min(float(viewport.insets[side]),size*.28f)+edge)*2.f/size;
 };
 const std::array<float,4> safe{-1+inset(0,width),1-inset(1,height),1-inset(2,width),-1+inset(3,height)};
 auto r=p.rect;
 r[0]=std::clamp(r[0],safe[0],safe[2]);
 r[1]=std::clamp(r[1],safe[3],safe[1]);
 r[2]=std::clamp(r[2],safe[0],safe[2]);
 r[3]=std::clamp(r[3],safe[3],safe[1]);
 const auto padX=std::clamp(p.borderX,0.f,(safe[2]-safe[0])*.12f);
 const auto padY=std::clamp(p.borderY,0.f,(safe[1]-safe[3])*.12f);
 const auto centredY=(r[1]+r[3])*.5f;
 const auto cellWidth=atlasWidth/16,cellHeight=atlasHeight/6;
 const auto glyphWidth=[&](uint8_t c){
  const auto x=15*cellWidth+c%16,y=5*cellHeight+(c/16-2)*2;
  if(x>=atlasWidth||y>=atlasHeight)return cellWidth;
  return std::min(cellWidth,unsigned(atlas[(size_t(y)*atlasWidth+x)*4]));
 };
 const float lineLimit=std::min(r[2]-r[0],safe[2]-safe[0]-2*padX);
 if(lineLimit<=0)return false;
 // Work in window pixels so a change of render resolution preserves physical size and aspect.
 const float nominal=std::clamp(16.f*density,.016f*shortSide,.028f*shortSide);
 const auto glyphHeight=std::min({p.scale*nominal,.12f*shortSide,lineLimit*width*cellHeight/(2.f*cellWidth)});
 const float xScale=2.f*glyphHeight/(width*cellHeight),yStep=2.f*glyphHeight/height;
 if(!(xScale>0.f&&yStep>0.f))return false;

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

 struct Line {size_t begin,end;float width;};
 std::vector<Line> lines;
 for(size_t begin=0;begin<text.size();){
  size_t end=begin,space=text.size();
  float lineWidth=0,beforeSpace=0;
  while(end<text.size()&&text[end]!='\n'){
   const auto c=text[end];
   if(c==' '){space=end;beforeSpace=lineWidth;}
   const auto next=lineWidth+glyphWidth(c)*xScale;
   if(end>begin&&next>lineLimit)break;
   lineWidth=next;
   ++end;
  }
  if(end<text.size()&&text[end]!='\n'&&space!=text.size()&&space>begin){
   lines.push_back({begin,space,beforeSpace});begin=space+1;
   while(begin<text.size()&&text[begin]==' ')++begin;
  }else{
   lines.push_back({begin,end,lineWidth});
   begin=end+unsigned(end<text.size()&&text[end]=='\n');
  }
 }
 const auto heightLimit=(safe[1]-safe[3])*.82f-2*padY;
 const auto available=p.vAnchor==0.f&&r[1]>r[3]?std::min(heightLimit,r[1]-r[3]):heightLimit;
 const bool controls=mode==Mode::Guide||(mode==Mode::Automatic&&lines.size()*yStep>available);
 const float footer=controls?std::min(available*.45f,std::max(2*yStep, 2.f*std::min(44.f*density,height*.13f)/height)):0.f;
 const size_t rows=std::max<size_t>(1,size_t(std::floor(std::max(yStep,available-footer)/yStep)));
 result.count=controls?unsigned((lines.size()+rows-1)/rows):1;
 result.index=std::min(page,result.count-1);
 const auto first=size_t(result.index)*rows,end=std::min(lines.size(),first+rows);
 float longest=0.f;
 for(size_t i=first;i<end;++i)longest=std::max(longest,lines[i].width);
 if(controls)longest=std::max(longest,std::min(lineLimit,32.f*cellWidth*xScale));

 const auto centreX=(r[0]+r[2])*.5f;
 if(p.hAnchor==1){r[2]=r[0]+longest;}
 if(p.hAnchor==2){r[0]=centreX-longest*.5f;r[2]=centreX+longest*.5f;}
 if(p.hAnchor==3){r[0]=r[2]-longest;}
 const auto textHeight=yStep*(end-first)+footer;
 if(p.vAnchor==2){r[1]=centredY+textHeight*.5f;}
 if(p.vAnchor==3){r[1]=r[3]+textHeight;}
 const float fullWidth=std::min(r[2]-r[0],safe[2]-safe[0]-2*padX);
 r[0]=std::clamp(r[0],safe[0]+padX,safe[2]-padX-fullWidth);
 r[2]=r[0]+fullWidth;
 r[1]=std::clamp(r[1],safe[3]+padY+textHeight,safe[1]-padY);
 r[3]=r[1]-textHeight;
 auto& quads=result.quads;
 if(p.background[3]!=0){
  quads.push_back({{r[0]-padX,r[1]+padY,r[2]+padX,r[3]-padY},{-1,-1,-1,-1},p.background});
 }
 const auto glyph=[&](uint8_t c,float x,float y){
  const auto metric=glyphWidth(c);
  const auto next=x+metric*xScale;
  if(c!=' '&&metric){
   const float u=(c%16)*cellWidth,v=(c/16-2)*cellHeight;
   quads.push_back({{x,y,next,y-yStep},{u,v,u+metric,v+cellHeight},p.colour});
  }
  return next;
 };
 float y=r[1];
 for(size_t row=first;row<end;++row){
  const auto& line=lines[row];
  const float alignment=p.align==2?1.f:p.align==1?.5f:0.f;
  float x=r[0]+(r[2]-r[0]-line.width)*alignment;
  for(size_t index=line.begin;index<line.end;++index)x=glyph(text[index],x,y);
  y-=yStep;
 }
 if(controls){
  const auto button=[&](int column,Control action,char label){
   const auto left=r[0]+fullWidth*column/3.f,right=left+fullWidth/3.f;
   const std::array<float,4> rect{left,y,right,r[3]};
   quads.push_back({rect,{-1,-1,-1,-1},{.22f,.22f,.22f,.72f}});
   glyph(label,(left+right-glyphWidth(label)*xScale)*.5f,(y+r[3]+yStep)*.5f);
   result.buttons.push_back({rect,action});
  };
  if(result.index){button(0,Control::Previous,'<');}
  if(result.index+1<result.count){button(1,Control::Next,'>');}
  button(2,Control::Close,'X');
 }
 return true;
}
} // namespace ms::gimiText
