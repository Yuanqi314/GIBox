// Converter bridge. All paths are explicit UTF-8 (JNI modified UTF-8 loses supplementary characters).
#include "core.hpp"
#include "migoto/expr.hpp"
#include <jni.h>
#include <array>
#include <fstream>
#include <memory>
#if defined(__ANDROID__) && !defined(GIBOX_NO_PNG)
#include <android/imagedecoder.h>
#endif
namespace {
// Packing can use declared variables, never an invented draw, clock, IniParam
// or random sample. Use the same expression tree and FP32 operations as live INI.
struct ImportContext final:migoto::StaticContext {
 float keywordValue(const migoto::Keyword&) override{failed=true;return 0;}
 float param(int,char) override{failed=true;return 0;}
};
struct Formula {
 std::map<std::string,migoto::Var> inputs;
 migoto::Expression expression;
 explicit Formula(const std::string& source){
  expression=migoto::parseExpression(source,[this](const std::string& key){
   auto& var=inputs[key];var.name=key;return &var;
  },true);
 }
};
Formula& formula(const std::string& source){
 // AST variable references point into this thread's own map. Eviction and
 // recompilation preserve lexical input order. No native handles cross JNI.
 static thread_local std::map<std::string,std::unique_ptr<Formula>> cache;
 static thread_local size_t bytes=0;
 if(auto it=cache.find(source);it!=cache.end())return *it->second;
 ms::require(!source.empty()&&source.size()<=16384,"INI 表达式长度无效");
 // Bound recursive grouping and unary/operator chains on Android worker
 // stacks before entering the parser. Long variable names cost no depth.
 unsigned depth=0,operators=0;
 for(char ch:source){
  if(ch=='('){ms::require(++depth<=96,"INI 表达式嵌套过深");}
  else if(ch==')'&&depth){--depth;}
  else if(std::strchr("!~+-*/%<>=&^|",ch)&&++operators>512){throw std::invalid_argument("INI 表达式过长");}
 }
 if(cache.size()>=256||bytes+source.size()>32768){cache.clear();bytes=0;}
 auto parsed=std::make_unique<Formula>(source);
 bytes+=source.size();
 return *cache.emplace(source,std::move(parsed)).first->second;
}
// An import-only prefix encoding. Preserve operand order, variable identity
// and all FP32 bits. Comparing evaluated defaults would merge unrelated keys.
bool selectorKey(const migoto::Node& n,std::string& key){
 using migoto::Node;
 switch(n.kind){
  case Node::Variable:
   if(!migoto::validVariableName(n.var->name))return false;
   key+=n.var->name+";";return true;
  case Node::Value:key+="v"+std::to_string(migoto::bitsOf(n.value))+";";return true;
  case Node::Unary:
   if(n.op==migoto::Op::Random)return false;
   key+="u"+std::to_string(int(n.op))+";";return selectorKey(*n.rhs,key);
  case Node::Binary:
   key+="b"+std::to_string(int(n.op))+";";
   return selectorKey(*n.lhs,key)&&selectorKey(*n.rhs,key);
  default:return false; // caller state, slots, IniParams, pools, etc.
 }
}
struct Blob;
struct View {const uint8_t* data;size_t len;};
extern "C" {
 int gi_mesh(const View*,int32_t*,uint32_t*,size_t,void*,bool(*)(void*,const uint8_t*,size_t,const uint32_t*,size_t));
 Blob* gi_open(const char*);
 bool gi_write(Blob*,const uint8_t*,size_t,unsigned,unsigned);
 int64_t gi_finish(Blob*,bool);
 bool gi_transfer(const char*,const char*,Blob*,uint64_t,uint64_t);
 bool gi_save(const char*,unsigned,const uint8_t*,size_t);
 bool gi_cache(const char*,const char*,int32_t*);
 void gi_trim(const char*,uint64_t);
}
std::string path(JNIEnv* e,jbyteArray input){
 if(!input)return {};
 std::string s(e->GetArrayLength(input),'\0');
 e->GetByteArrayRegion(input,0,jsize(s.size()),reinterpret_cast<jbyte*>(s.data()));
 if(s.find('\0')!=std::string::npos)return {};
 return s;
}
struct Sink {
 JNIEnv* e;
 jobjectArray chunks;
 jintArray indices;
 int vertex,index;
};
bool emit(void* opaque,const uint8_t* data,size_t count,const uint32_t* indices,size_t n){
 auto& s=*static_cast<Sink*>(opaque);
 constexpr int step=4096,width=112;
 auto e=s.e;
 while(count){
  const int row=s.vertex/step,first=s.vertex%step;
  const auto size=std::min(count,size_t(step-first));
  auto chunk=static_cast<jbyteArray>(e->GetObjectArrayElement(s.chunks,row));
  if(!chunk){
   if(first||e->ExceptionCheck())return false;
   chunk=e->NewByteArray(step*width);
   if(!chunk)return false;
   e->SetObjectArrayElement(s.chunks,row,chunk);
  }
  e->SetByteArrayRegion(chunk,first*width,jsize(size*width),reinterpret_cast<const jbyte*>(data));
  e->DeleteLocalRef(chunk);
  if(e->ExceptionCheck())return false;
  s.vertex+=int(size);data+=size*width;count-=size;
 }
 e->SetIntArrayRegion(s.indices,s.index,jsize(n),reinterpret_cast<const jint*>(indices));s.index+=int(n);
 return !e->ExceptionCheck();
}
}
#define API extern "C" JNIEXPORT
#define CONV(NAME) Java_com_gibox_tool_ConversionIO_##NAME
API jobjectArray JNICALL CONV(expressionInputs)(JNIEnv* e,jclass,jbyteArray input){
 try{
  const auto source=path(e,input);
  const auto& parsed=formula(source);
  const auto type=e->FindClass("[B");
  if(!type)return nullptr;
  auto names=e->NewObjectArray(jsize(parsed.inputs.size()),type,nullptr);
  if(!names)return nullptr;
  jsize i=0;
  for(const auto& item:parsed.inputs){
   const auto& key=item.first;
   auto name=e->NewByteArray(jsize(key.size()));
   if(!name)return nullptr;
   e->SetByteArrayRegion(name,0,jsize(key.size()),reinterpret_cast<const jbyte*>(key.data()));
   e->SetObjectArrayElement(names,i++,name);
   e->DeleteLocalRef(name);
   if(e->ExceptionCheck())return nullptr;
  }
  return names;
 }catch(const std::exception&){
  if(!e->ExceptionCheck())e->ThrowNew(e->FindClass("java/lang/IllegalArgumentException"),"Invalid INI expression");
  return nullptr;
 }
}
API jstring JNICALL CONV(expressionSelector)(JNIEnv* e,jclass,jbyteArray input){
 try{
  const auto source=path(e,input);
  const auto& parsed=formula(source);
  std::string key;
  if(selectorKey(*parsed.expression.root,key))return e->NewStringUTF(key.c_str());
 }catch(const std::exception&){}
 return nullptr;
}
API jfloat JNICALL CONV(expressionValue)(JNIEnv* e,jclass,jbyteArray input,jfloatArray values){
 try{
  const auto source=path(e,input);
  auto& parsed=formula(source);
  ms::require(values&&size_t(e->GetArrayLength(values))==parsed.inputs.size(),"INI 表达式变量数量错误");
  if(!parsed.inputs.empty()){
   auto data=e->GetFloatArrayElements(values,nullptr);
   if(!data)return 0;
   size_t i=0;
   for(auto& var:parsed.inputs)var.second.value=data[i++];
   e->ReleaseFloatArrayElements(values,data,JNI_ABORT);
  }
  ImportContext context;
  float result=0;
  if(migoto::staticEvaluate(parsed.expression,context,result))return result;
 }catch(const std::exception&){}
 if(!e->ExceptionCheck())e->ThrowNew(e->FindClass("java/lang/IllegalArgumentException"),"Non-static INI expression");
 return 0;
}
API jint JNICALL CONV(pack)(JNIEnv* e,jclass,jobjectArray streams,jintArray params,jintArray remap,jobjectArray chunks,jintArray indices,jint offset){
 std::array<jint,15> a{};
 e->GetIntArrayRegion(params,0,a.size(),a.data());
 if(e->ExceptionCheck()||offset<0||a[8]<0||a[8]>e->GetArrayLength(indices)-offset||a[10]<0||a[10]>500000)return 1;
 View views[4]{};
 for(int i=0;i<4;++i){
  auto stream=e->GetObjectArrayElement(streams,i);
  if(!stream)continue;
  auto len=e->GetDirectBufferCapacity(stream);
  auto ptr=static_cast<const uint8_t*>(e->GetDirectBufferAddress(stream));
  if(len<=0||!ptr)return 1;
  views[i]={ptr,size_t(len)};
 }
 auto len=e->GetArrayLength(remap);
 if(!len)return 1;
 auto map=e->GetIntArrayElements(remap,nullptr);
 if(!map)return 1;
 Sink sink{e,chunks,indices,a[10],offset};
 auto status=gi_mesh(views,a.data(),reinterpret_cast<uint32_t*>(map),len,&sink,emit);
 e->ReleaseIntArrayElements(remap,map,0);
 if(!e->ExceptionCheck())e->SetIntArrayRegion(params,0,a.size(),a.data());
 return status;
}
API jlong JNICALL CONV(open)(JNIEnv* e,jclass,jbyteArray name){
 return reinterpret_cast<jlong>(gi_open(path(e,name).c_str()));
}
API jboolean JNICALL CONV(write)(JNIEnv* e,jclass,jlong handle,jbyteArray data,jint n,jint width,jint offset){
 if(!handle||n<0||n>e->GetArrayLength(data)||width<0||offset<0)return false;
 if(!n)return true;
 auto ptr=e->GetByteArrayElements(data,nullptr);
 if(!ptr)return false;
 auto ok=gi_write(reinterpret_cast<Blob*>(handle),reinterpret_cast<uint8_t*>(ptr),n,width,offset);
 e->ReleaseByteArrayElements(data,ptr,JNI_ABORT);
 return ok;
}
API jboolean JNICALL CONV(indices)(JNIEnv* e,jclass,jlong h,jintArray data,jint len){
 if(!h||len<0||len>e->GetArrayLength(data))return false;
 std::array<jint,4096> buf;
 for(int i=0;i<len;i+=4096){
  int n=std::min(4096,len-i);
  e->GetIntArrayRegion(data,i,n,buf.data());
  if(e->ExceptionCheck()||!gi_write(reinterpret_cast<Blob*>(h),reinterpret_cast<const uint8_t*>(buf.data()),4*n,0,0))return false;
 }
 return true;
}
API jlong JNICALL CONV(finish)(JNIEnv*,jclass,jlong h,jboolean close){
 return h?gi_finish(reinterpret_cast<Blob*>(h),close):-1;
}
API jboolean JNICALL CONV(copy)(JNIEnv* e,jclass,jbyteArray from,jbyteArray to,jlong h,jlong start,jlong len){
 return gi_transfer(path(e,from).c_str(),to?path(e,to).c_str():nullptr,reinterpret_cast<Blob*>(h),start,len);
}
API jboolean JNICALL CONV(cache)(JNIEnv* e,jclass,jbyteArray dir,jbyteArray dest,jintArray meta){
 std::array<jint,32> a{};
 if(e->GetArrayLength(meta)!=32)return false;
 if(dest)e->GetIntArrayRegion(meta,0,32,a.data());
 if(!gi_cache(path(e,dir).c_str(),dest?path(e,dest).c_str():nullptr,a.data()))return false;
 if(!dest)e->SetIntArrayRegion(meta,0,32,a.data());
 return true;
}
API jboolean JNICALL CONV(flip)(JNIEnv* e,jclass,jbyteArray source,jbyteArray output,jintArray metadata){
 try{
  const auto dir=path(e,source);
  std::array<jint,32> meta{};
  if(e->GetArrayLength(metadata)!=32||!gi_cache(dir.c_str(),nullptr,meta.data()))return false;
  const auto w=unsigned(meta[2]),h=unsigned(meta[3]),levels=unsigned(meta[4]);
  if(!w||!h||w>1024||h>1024||!levels||levels>ms::textureMipCount(w,h)||meta[6]!=0||
     ms::textureBytes(w,h,levels)!=unsigned(meta[7]))return false;
  ms::Texture image{w,h,ms::Bytes(size_t(meta[7])),levels};
  std::ifstream in(dir+"/0",std::ios::binary);
  if(!in.read(reinterpret_cast<char*>(image.pixels.data()),meta[7]))return false;
  ms::flipRows(image);
  if(!gi_save(path(e,output).c_str(),0,image.pixels.data(),image.pixels.size()))return false;
  std::fill(meta.begin()+8,meta.end(),0);
  e->SetIntArrayRegion(metadata,0,32,meta.data());
  return !e->ExceptionCheck();
 }catch(const std::exception&){return false;}
}
API void JNICALL CONV(trim)(JNIEnv* e,jclass,jbyteArray dir,jlong bytes){
 gi_trim(path(e,dir).c_str(),bytes);
}
namespace {
ms::Texture bitmapImage(const ms::Bytes& bytes){
#if defined(__ANDROID__) && !defined(GIBOX_NO_PNG)
 AImageDecoder* raw=nullptr;
 ms::require(AImageDecoder_createFromBuffer(bytes.data(),bytes.size(),&raw)==ANDROID_IMAGE_DECODER_SUCCESS,"图片无法打开");
 std::unique_ptr<AImageDecoder,decltype(&AImageDecoder_delete)> decoder(raw,AImageDecoder_delete);
 const auto* info=AImageDecoder_getHeaderInfo(raw);
 const unsigned w=AImageDecoderHeaderInfo_getWidth(info),h=AImageDecoderHeaderInfo_getHeight(info);
 ms::require(w&&h&&w<=8192&&h<=8192,"图片尺寸无效");
 ms::require(AImageDecoder_setAndroidBitmapFormat(raw,ANDROID_BITMAP_FORMAT_RGBA_8888)==ANDROID_IMAGE_DECODER_SUCCESS&&
             AImageDecoder_setUnpremultipliedRequired(raw,true)==ANDROID_IMAGE_DECODER_SUCCESS,"无法保留图片透明像素颜色");
 ms::Texture image{w,h,ms::Bytes(size_t(w)*h*4)};
 ms::require(AImageDecoder_decodeImage(raw,image.pixels.data(),4*w,image.pixels.size())==ANDROID_IMAGE_DECODER_SUCCESS,"图片解码失败");
 return image;
#else
 (void)bytes;throw std::runtime_error("PNG and JPEG require Android");
#endif
}
ms::Texture originalUi(const ms::Texture& t){
 auto w=t.w,h=t.h;
 while(w>2048||h>2048){w=std::max(1u,w/2);h=std::max(1u,h/2);}
 ms::Texture out{w,h,ms::Bytes(size_t(w)*h*4)};
 for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x){
  const size_t from=size_t(y*t.h/h)*t.w+x*t.w/w;
  std::memcpy(&out.pixels[(size_t(h-1-y)*w+x)*4],&t.pixels[from*4],4);
 }
 return out;
}
void makeTexture(const std::string& file,const std::string& dir,const jint* opt,jint* meta){
 const bool dds=opt[0],linear=opt[1],flip=opt[4],circle=opt[5],gpu=opt[7];
 const auto color=ms::TextureColor(opt[2]);
 const auto role=ms::TextureUse(opt[3]);
 float aspect;std::memcpy(&aspect,opt+6,sizeof(float));
 const bool model=opt[8]==0,ui=opt[8]==2;
 ms::require(opt[2]>=0&&opt[2]<=2&&opt[3]>=0&&opt[3]<=3&&std::isfinite(aspect)&&
             (aspect==0||(aspect>=.25f&&aspect<=4)),"贴图参数错误");
 std::ifstream in(file,std::ios::binary|std::ios::ate);
 const auto length=in.tellg();
 ms::require(length>=8&&length<=(256<<20),"贴图文件不存在或大小无效");
 ms::Bytes bytes(static_cast<size_t>(length));
 in.seekg(0);ms::require(bool(in.read(reinterpret_cast<char*>(bytes.data()),length)),"贴图读取失败");
 auto save=[&](unsigned slot,const ms::Texture& image){
  const auto size=image.pixels.size();
  ms::require(size&&size<=INT32_MAX&&image.w&&image.h&&image.w<=8192&&image.h<=8192&&
              image.mips&&image.mips<=ms::textureMipCount(image.w,image.h)&&
              size==ms::textureBytes(image.w,image.h,image.mips,image.storage),"贴图数据不完整");
  ms::require(gi_save(dir.c_str(),slot,image.pixels.data(),size),"无法写入贴图缓存");
  auto row=meta+2+slot*6;
  row[0]=image.w;row[1]=image.h;row[2]=image.mips;row[3]=int(image.color);row[4]=int(image.storage);row[5]=int(size);
 };
 ms::Texture original{};
 if(!dds)original=bitmapImage(bytes);
 else if(ui)original=ms::shrinkTexture(ms::decodeDds(bytes),1024);
 ms::Texture base;
 if(ui)base=originalUi(original);
 else if(dds)base=ms::decodeModelDds(bytes,linear,color);
 else if(model||!gpu)base=ms::shrinkTexture(std::move(original),1024);
 else base=ms::shrinkTexture(original,1024);
 meta[0]=dds&&!ui?base.w:(model?base.w:original.w);
 meta[1]=dds&&!ui?base.h:(model?base.h:original.h);
 if(!dds)base.color=color;
 if(model&&flip)ms::flipRows(base);
 save(0,base);
 if(dds&&!ui&&(!model||(!flip&&bytes.size()>=20&&ms::u32(bytes.data()+16)<=base.w&&ms::u32(bytes.data()+12)<=base.h))){
  if(auto blocks=ms::packBlockDds(bytes)){
   if(model&&base.color!=ms::TextureColor::Role&&(unsigned(blocks->storage)<=3||unsigned(blocks->storage)==8))blocks->color=base.color;
   save(1,*blocks);
  }
 }
#ifndef GIBOX_NO_ASTC
 if(!gpu||(model&&role==ms::TextureUse::Exact))return;
 std::optional<ms::Texture> pixels;
 try{
  if(model)pixels=std::move(base);
  else if(dds)pixels=ms::decodeGpuDds(bytes,color);
  else {
   pixels=std::move(original);pixels->color=color;
   if(role!=ms::TextureUse::Exact)ms::buildTextureMips(*pixels,linear);
  }
 }catch(const std::exception&){return;} // Optional variant. The verified fallback is already on disk.
 if(!pixels)return;
 ms::Bytes{}.swap(bytes);
 const int modes=aspect>0?3:1;
 for(int mode=0;mode<modes;mode++){
  std::optional<ms::Texture> result;
  try{
   result=ms::encodeAstc(mode+1==modes?std::move(*pixels):*pixels,linear,role,!model&&flip,circle,aspect,modes==1?-1:mode,opt[9]);
  }catch(const std::exception&){continue;}
  if(!result)continue;
  if(result->storage==ms::TextureStorage::Rgba8&&(model||(!ui&&result->w==unsigned(meta[2])&&
     result->h==unsigned(meta[3])&&result->mips==unsigned(meta[4])&&int(result->color)==meta[5])))continue;
  save(2+mode,*result);
 }
#else
 (void)role;(void)circle;
#endif
}
}
API void JNICALL CONV(texture)(JNIEnv* e,jclass,jbyteArray from,jbyteArray to,jintArray options,jintArray metadata){
 try{
  jint params[10],out[32]{};
  e->GetIntArrayRegion(options,0,10,params);
  if(e->ExceptionCheck())return;
  makeTexture(path(e,from),path(e,to),params,out);
  e->SetIntArrayRegion(metadata,0,32,out);
 }catch(const std::exception& err){if(!e->ExceptionCheck())e->ThrowNew(e->FindClass("java/lang/IllegalArgumentException"),err.what());}
}
