// Fake managed objects exercise runtime state transitions without a game process.
#include "runtime.hpp"
#include "logic_game.hpp"
#include "vk_capture.hpp"
#include "texture_diag.hpp"
#include "json.hpp"
#include "model_fixture.hpp"
#include <array>
#include <cassert>
#include <cstdlib>
#include <iostream>
#include <sys/mman.h>
#include <thread>
using namespace ms;
using fixture::Spec;using fixture::writeModel;using fixture::learnedAt;
namespace {
struct Obj {std::string kind,name;Ptr mesh=0,materials=0,bones=0,native=0,shared=0,parent=0;std::map<abi::Offset,Ptr> arrays;};
// Game 7.2: the manager's entity list and current ID and the entity's runtime and config ID are found by the runtime among
// candidates (offsets.hpp); the fake puts them at one candidate each, the other candidates stay 0.
constexpr unsigned kList=0x160,kCurrent=0x2a8,kRuntime=0x464,kConfig=0x45c;
struct Fake {
 Ptr stringBase=0x7020000000ull,base=0,manager=0,owner=0,klass=0,typeObj=0,meshTypeObj=0;unsigned meshFinds=0;std::map<Ptr,Obj> obj;std::vector<void*> allocated;std::map<unsigned,Ptr> handles;unsigned nextHandle=1,nextId=1;
 // Each built part now clones one restoration snapshot and one mod mesh; count both engine allocations.
 unsigned clones=0,meshClones=0,textures=0,weightAllocs=0,typeLookups=0,findCalls=0,findAllCalls=0,childCalls=0,bindposeReads=0;std::map<Ptr,Ptr> goOfRenderer;std::map<Ptr,std::vector<Ptr>> goChildren;Ptr lastWeights=0;std::map<Ptr,std::string> strings;std::string lightProperty;bool failMaterials=false,failFind=false,failPosition=false;
 std::set<Ptr> inactiveGos;std::map<Ptr,Ptr> extraTypes,filterByGo,rendererByGo,transformByGo;std::vector<Ptr> rigidFilters,rigidTransforms;
 unsigned expectedVertices=3;std::map<Ptr,unsigned> textureBytes;
 std::map<Ptr,Ptr> diffuse;std::map<Ptr,std::map<int32_t,Ptr>> named;std::map<Ptr,float> glow; // material properties copied by Instantiate, including copies made by the game
 std::set<Ptr> unreadableMeshes,readableMeshes;std::map<Ptr,unsigned> meshDataReads;unsigned meshConstructs=0;bool failMeshInit=false;
 std::map<Ptr,unsigned> nameReads,boneReads; // actual engine getter counts, used to check binding hot-path work
 std::vector<Ptr> scene,assets;/* assets: only in the everything-loaded search (prefabs, inactive pooled instances) */std::vector<std::pair<Ptr,unsigned>> triangles;std::map<std::pair<Ptr,int>,std::vector<uint32_t>> submeshIndices;Ptr skeletonRoot=0,kavehRoot=0;std::map<std::string,Ptr> kinds;
 // Il2CppClass per object kind, laid out unlike stock il2cpp: byval_arg at +0x98 with a type enum that is not the stock
 // 0x12, this_arg (byref bit 0x20) at +0x40, not next to it. Decoys: a pair whose data is the same in every class, and
 // a pair present only in the renderer class.
 Ptr kindClass(const std::string& k){auto it=kinds.find(k);if(it!=kinds.end())return it->second;Ptr c=alloc(0x200);uint64_t id=0x1234+kinds.size();
  for(unsigned off:{0x98u,0x40u}){store<uint64_t>(c+off,id);store<uint16_t>(c+off+8,0x0006);store<uint8_t>(c+off+0xa,0x1c);store<uint8_t>(c+off+0xb,off==0x40?0x21:0x01);}
  for(unsigned off:{0x150u,0x160u}){store<uint64_t>(c+off,0x77);store<uint8_t>(c+off+0xa,0x1c);store<uint8_t>(c+off+0xb,off==0x160?0x20:0);}
  if(k=="renderer")for(unsigned off:{0x110u,0x120u}){store<uint64_t>(c+off,0x99);store<uint8_t>(c+off+0xa,0x05);store<uint8_t>(c+off+0xb,off==0x120?0x40:0);}
  return kinds[k]=c;}
 // Managed array of one element. Its class's byval_arg points either at the element class's byval_arg (stock il2cpp)
 // or at a separate metadata copy of it (so only the this_arg pair can locate byval_arg); plus a decoy pointer.
 std::vector<std::pair<Ptr,std::string>> typedClasses;bool pointerArrays=false;
 void linkArray(Ptr cls,const std::string& kind){Ptr target=kindClass(kind)+0x98;if(!pointerArrays){Ptr copy=alloc(16);std::memcpy(reinterpret_cast<void*>(copy),reinterpret_cast<void*>(target),16);target=copy;}
  store<Ptr>(cls+0x98,target);store<uint8_t>(cls+0xa2,0x1d);store<Ptr>(cls+0x48,kindClass(kind)+0x30);}
 void linkArrays(bool pointers){pointerArrays=pointers;for(auto& t:typedClasses)linkArray(t.first,t.second);}
 void breakPairs(){for(auto& kv:kinds)std::memset(reinterpret_cast<void*>(kv.second+0x40),0,16);}
 Ptr typed(const std::string& kind,Ptr element){Ptr a=array(8,1,&element),cls=load<Ptr>(a);typedClasses.push_back({cls,kind});linkArray(cls,kind);return a;}
 Ptr alloc(size_t n){auto p=std::calloc(1,n);assert(p);allocated.push_back(p);return reinterpret_cast<Ptr>(p);}
 unsigned elemAt=0xba;   // where an array class keeps its element size (7.1 / the fake: +0xba; the global client: +0xbc)
 Ptr array(unsigned stride,unsigned count,const void* data=nullptr){Ptr cls=alloc(0x200),p=alloc(0x20+stride*count);store<uint16_t>(cls+elemAt,stride);store<Ptr>(p,cls);store<uint64_t>(p+0x18,count);if(data&&count)std::memcpy(reinterpret_cast<void*>(p+0x20),data,stride*count);return p;}
 Ptr object(std::string kind,std::string name){Ptr p=alloc(0x20),n=alloc(0x100);store<Ptr>(p,kindClass(kind));store<Ptr>(p+0x10,n);store<uint32_t>(n+8,nextId++);obj[p]=Obj{kind,name,0,0,0,n,0,0,{}};return p;}
 Ptr mesh(std::string name="Body",unsigned vertices=3){Ptr p=object("mesh",name),shared=alloc(0x120);auto&o=obj[p];o.shared=shared;store<Ptr>(o.native+0x48,shared);store<uint32_t>(shared+0x74,vertices);store<uint32_t>(shared+0xc0,1);store<uint64_t>(shared+0xe0,1);store<uint64_t>(o.native+0x90,1);store<uint32_t>(shared+0xf8,15);store<Ptr>(shared+0xf0,alloc(32*6));store<uint64_t>(shared+0x100,3);store<uint64_t>(shared+0x108,6);
  for(auto c:{std::pair{abi::getPositions,12},std::pair{abi::getUV,8},std::pair{abi::getTriangles,4},std::pair{abi::getColors,4},std::pair{abi::getTangents,16}})o.arrays[c.first]=array(c.second,vertices);
  Bytes binds(64);for(int i=0;i<4;i++){float f=1;std::memcpy(binds.data()+i*20,&f,4);}o.arrays[abi::getBindposes]=array(64,1,binds.data());return p;}
 Ptr renderer(Ptr mesh,const char* bone="BoneA",const char* name="Body",Ptr root=0){Ptr r=object("renderer",name);auto&o=obj[r];o.mesh=mesh;Ptr m=object("material","Material");o.materials=typed("material",m);Ptr b=object("bone",bone);obj[b].parent=root?root:skeletonRoot;o.bones=typed("bone",b);return r;}
 // Like Object.Instantiate of a renderer's GameObject: same mesh and material references, new bone transforms.
 Ptr instantiate(Ptr src){Ptr r=object("renderer",obj.at(src).name);Ptr b=object("bone","BoneA");obj[b].parent=skeletonRoot;auto& o=obj[r];o.mesh=obj.at(src).mesh;o.materials=obj.at(src).materials;o.bones=typed("bone",b);return r;}
 // A model GameObject as the game hands it over: inactive, renderers already set up.
 Ptr gameObjectOf(std::vector<Ptr> renderers){Ptr g=object("gameobject","Avatar_Girl_Catalyst_Citlali_Manekin");for(Ptr r:renderers)goOfRenderer[r]=g;goChildren[g]=renderers;return g;}
 void world(Ptr r){store<Ptr>(owner+0x68,r?array(8,1,&r):array(8,0));}
 Fake(){void* p=mmap(nullptr,0x16000000,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE,-1,0);assert(p!=MAP_FAILED);base=reinterpret_cast<Ptr>(p);Ptr root=alloc(abi::managerSlot+0x10);manager=alloc(0x300);store<Ptr>(base+abi::manager,root);store<Ptr>(root+abi::managerSlot,manager);store<uint32_t>(manager+kCurrent,7);
  Ptr entity=alloc(0x500),list=alloc(0x20);store<Ptr>(manager+kList,list);store<Ptr>(list+0x10,array(8,1,&entity));store<uint32_t>(list+0x18,1);store<uint32_t>(entity+kRuntime,7);store<uint32_t>(entity+kConfig,10000107);owner=alloc(0x70);store<Ptr>(entity+abi::entityVisual,owner);
  klass=kindClass("renderer");Ptr scenes=object("transform","Scene");skeletonRoot=object("transform","Avatar_Girl_Catalyst_Citlali");obj[skeletonRoot].parent=scenes;kavehRoot=object("transform","Avatar_Boy_Sword_Kaveh");obj[kavehRoot].parent=scenes;}
 ~Fake(){for(void* p:allocated)std::free(p);munmap(reinterpret_cast<void*>(base),0x16000000);}
}*f=nullptr;
// The engine reads the renderer through its own native pointer: anything else at that address crashes (0.7.83 tombstone).
Ptr filterMesh(Ptr p,Ptr){assert(f->obj.at(p).kind=="filter");return f->obj.at(p).mesh;}
void filterSet(Ptr p,Ptr m,Ptr){assert(f->obj.at(p).kind=="filter");f->obj.at(p).mesh=m;}
Ptr getMesh(Ptr p,Ptr){assert(load<Ptr>(p)==f->kindClass("renderer")&&"get_sharedMesh on something that is not a renderer");return f->obj.at(p).mesh;}Ptr getMaterials(Ptr p,Ptr){return f->obj.at(p).materials;}Ptr getBones(Ptr p,Ptr){f->boneReads[p]++;return f->obj.at(p).bones;}
Ptr getName(Ptr p,Ptr){f->nameReads[p]++;auto n=f->obj.at(p).name;Ptr s=f->alloc(0x14+2*n.size());store<uint32_t>(s+0x10,n.size());for(size_t i=0;i<n.size();i++)store<uint16_t>(s+0x14+i*2,n[i]);return s;}
Ptr clone(Ptr p,Ptr){f->clones++;auto original=f->obj.at(p);if(original.kind!="mesh"){Ptr out=f->object(original.kind,original.name);if(original.kind=="material"){f->diffuse[out]=f->diffuse[p];f->named[out]=f->named[p];f->glow[out]=f->glow[p];}return out;}f->meshClones++;Ptr out=f->mesh(original.name,load<uint32_t>(original.shared+0x74));auto& o=f->obj[out];if(f->readableMeshes.count(p))f->readableMeshes.insert(out);if(f->unreadableMeshes.count(p))f->unreadableMeshes.insert(out);o.arrays=original.arrays;store<uint64_t>(o.shared+0xe0,load<uint64_t>(original.shared+0xe0));store<uint64_t>(o.native+0x90,load<uint64_t>(original.native+0x90));return out;}
void destroy(Ptr p,Ptr){store<Ptr>(p+0x10,0);}
// Object.hideFlags: kept per object (HideFlags.DontUnloadUnusedAsset = 32 on a texture-only mod's textures).
std::map<Ptr,int> hideFlags;void setHide(Ptr p,int v,Ptr){assert(load<Ptr>(p+0x10));hideFlags[p]=v;}int getHide(Ptr p,Ptr){auto it=hideFlags.find(p);return it==hideFlags.end()?0:it->second;}Ptr parent(Ptr p,Ptr){return f->obj.at(p).parent;}
uint32_t pin(Ptr p,int,Ptr){auto h=f->nextHandle++;f->handles[h]=p;return h;}void unpin(uint32_t h){assert(f->handles.erase(h)==1);}
unsigned gameWrites=0;void setMesh(Ptr p,Ptr m,Ptr){assert(f->obj.at(p).kind=="renderer");gameWrites++;f->obj.at(p).mesh=m;}void setMaterials(Ptr p,Ptr m,Ptr){gameWrites++;if(f->failMaterials){f->failMaterials=false;throw std::runtime_error("fake-material-failure");}f->obj.at(p).materials=m;}
Ptr newArray(Ptr cls,uint64_t count){return f->array(load<uint16_t>(cls+f->elemAt),count);}void op(Ptr,int,Ptr){}void action(Ptr,Ptr){}
void submeshCount(Ptr m,int n,Ptr){assert(n>=1);store<uint32_t>(f->obj.at(m).shared+0xc0,n);}
void sub(Ptr m,Ptr a,int i,Ptr){assert(i>=0&&unsigned(i)<load<uint32_t>(f->obj.at(m).shared+0xc0));unsigned n=unsigned(load<uint64_t>(a+0x18));f->triangles.push_back({m,n});
 auto& v=f->submeshIndices[{m,i}];v.assign(n,0);if(n)std::memcpy(v.data(),reinterpret_cast<const void*>(a+0x20),4ull*n);}
void checkMeshRead(Ptr p){assert(f->readableMeshes.count(p)&&!f->unreadableMeshes.count(p));f->meshDataReads[p]++;}
Ptr getPos(Ptr p,Ptr){checkMeshRead(p);return f->obj.at(p).arrays.at(abi::getPositions);}Ptr getUV(Ptr p,Ptr){checkMeshRead(p);return f->obj.at(p).arrays.at(abi::getUV);}Ptr getIdx(Ptr p,Ptr){checkMeshRead(p);return f->obj.at(p).arrays.at(abi::getTriangles);}Ptr getBinds(Ptr p,Ptr){f->bindposeReads++;return f->obj.at(p).arrays.at(abi::getBindposes);}Ptr getColors(Ptr p,Ptr){checkMeshRead(p);return f->obj.at(p).arrays.at(abi::getColors);}Ptr getTangents(Ptr p,Ptr){checkMeshRead(p);return f->obj.at(p).arrays.at(abi::getTangents);}
// Like il2cpp object_new: the managed shell has no native object until the constructor runs.
Ptr texType(){static Ptr d=0;if(!d){d=f->alloc(0x20);store<Ptr>(d,f->kindClass("texture"));store<Ptr>(d+0x10,f->alloc(8));}return d;}/* Texture2D.whiteTexture: its class is Texture2D's */Ptr objectNew(Ptr cls){assert(cls);Ptr p=f->alloc(0x20);store<Ptr>(p,cls);f->obj[p]=Obj{cls==f->kindClass("mesh")?"mesh":"texture","",0,0,0,0,0,0,{}};return p;}
void meshInit(Ptr p,Ptr){assert(f->obj.at(p).kind=="mesh"&&!load<Ptr>(p+0x10));if(f->failMeshInit)throw std::runtime_error("fake-mesh-init-failure");Ptr fresh=f->mesh("GIBoxEmpty",0);f->obj[p]=f->obj.at(fresh);f->obj.erase(fresh);store<Ptr>(p+0x10,f->obj[p].native);store<Ptr>(f->obj[p].native+0x48,0);store<uint64_t>(f->obj[p].shared+0xe0,0);store<uint32_t>(f->obj[p].shared+0xf8,0);f->readableMeshes.insert(p);f->meshConstructs++;}
void texInit(Ptr o,int w,int h,int fmt,int mip,int linear,Ptr){assert(w>0&&h>0&&fmt==4&&mip==0&&(linear==0||linear==1)&&load<Ptr>(o+0x10)==0);Ptr n=f->alloc(0x80);store<Ptr>(o+0x10,n);f->obj[o].native=n;f->textures++;f->textureBytes[o]=unsigned(w*h*4);}
void texPixels(Ptr o,Ptr data,int n,Ptr){assert(load<Ptr>(o+0x10)&&data&&n>0&&unsigned(n)==f->textureBytes.at(o));}
// Managed strings live above 4 GiB in the game; a 32-bit truncation must not survive the round trip.
Ptr newString(Ptr self,const char* s){assert(self==0&&s);Ptr p=(f->stringBase+=0x40);f->strings[p]=s;return p;}
uint32_t hasProp(Ptr mat,Ptr name,Ptr){assert(mat&&f->strings.count(name));const auto& prop=f->strings[name];
 return prop=="_LightMapTex"||(prop=="_BumpMap"&&f->obj.at(mat).name=="PartialNormal")?0xffffff01u:0xffffff00u;}
Ptr nativeAlloc(Ptr allocator,Ptr old,uint64_t size,int align,int label,int options,const char* name,int line){assert(allocator==load<Ptr>(f->base+abi::nativeAllocator)&&old==0&&size==32ull*f->expectedVertices&&align==16&&label==15&&options==0&&name&&line==1);f->weightAllocs++;return f->lastWeights=f->alloc(size);}
int32_t propertyToId(Ptr name,Ptr);
// A texture by property name; null puts a property back to empty (direct textures restore what a material held).
void setTex(Ptr mat,Ptr name,Ptr tex,Ptr){gameWrites++;assert(mat&&(!tex||load<Ptr>(tex+0x10))&&f->strings.count(name));f->lightProperty=f->strings[name];f->named[mat][propertyToId(name,0)]=tex;}
void setMainTexture(Ptr mat,Ptr tex,Ptr){gameWrites++;assert(mat);f->diffuse[mat]=tex;}
unsigned channelSets=0;std::vector<Bytes> channelData;void setChannel(Ptr,Ptr a,Ptr){assert(load<uint64_t>(a+0x18)==f->expectedVertices);channelSets++;
 unsigned stride=load<uint16_t>(load<Ptr>(a)+f->elemAt);channelData.emplace_back(reinterpret_cast<const uint8_t*>(a+0x20),reinterpret_cast<const uint8_t*>(a+0x20)+size_t(f->expectedVertices)*stride);}void setPos(Ptr p,Ptr a,Ptr){if(f->failPosition){f->failPosition=false;throw std::runtime_error("fake-animation-channel-error");}store<Ptr>(f->obj.at(p).native+0x48,f->obj.at(p).shared);store<uint32_t>(f->obj.at(p).shared+0x74,load<uint64_t>(a+0x18));}void setAny(Ptr,Ptr,Ptr){}
Ptr classFromType(Ptr t,int init){assert(init==1&&load<uint8_t>(t+0xa)!=0);f->typeLookups++;for(auto& kv:f->kinds)if(t==kv.second+0x98)return kv.second;return f->alloc(0x10);}
Ptr typeObject(Ptr t){if(t==f->kindClass("mesh")+0x98){if(!f->meshTypeObj){f->meshTypeObj=f->alloc(0x20);store<Ptr>(f->meshTypeObj+0x10,t);}return f->meshTypeObj;}
 if(t!=f->klass+0x98){for(const auto& k:f->kinds)if(t==k.second+0x98){auto& type=f->extraTypes[t];if(!type){type=f->alloc(0x20);store<Ptr>(type+0x10,t);}return type;}assert(false);}
 if(!f->typeObj){f->typeObj=f->alloc(0x20);store<Ptr>(f->typeObj+0x10,t);}return f->typeObj;}
Ptr goOf(Ptr r,Ptr){assert(f->obj.at(r).kind=="renderer"||f->obj.at(r).kind=="transform"||f->obj.at(r).kind=="filter"||f->obj.at(r).kind=="rigidrenderer");auto it=f->goOfRenderer.find(r);if(it!=f->goOfRenderer.end())return it->second;Ptr g=f->object("gameobject","GO");f->goOfRenderer[r]=g;return g;}
Ptr children(Ptr go,Ptr type,uint32_t inactive,Ptr){assert(f->obj.at(go).kind=="gameobject"&&type&&inactive==1);if(type!=f->typeObj){assert(type==f->extraTypes.at(f->kindClass("transform")+0x98));return f->array(8,f->rigidTransforms.size(),f->rigidTransforms.data());}f->childCalls++;auto& v=f->goChildren[go];return f->array(8,v.size(),v.data());}
// Scripting::ScriptingWrapperFor: the managed object of a native one.
Ptr wrapperFor(Ptr native){for(auto& kv:f->obj)if(kv.second.native==native)return kv.first;return 0;}
Ptr findNative(Ptr type,int mode){if(type&&type==f->meshTypeObj){assert(mode==2);f->meshFinds++;std::vector<Ptr> all;for(auto& kv:f->obj)if(kv.second.kind=="mesh"&&load<Ptr>(kv.first+0x10))all.push_back(kv.first);return f->array(8,all.size(),all.data());}
 assert(type&&type==f->typeObj&&mode==2);f->findAllCalls++;if(f->failFind)throw std::runtime_error("fake-find-failure");std::vector<Ptr> all=f->scene;all.insert(all.end(),f->assets.begin(),f->assets.end());return f->array(8,all.size(),all.data());}
Ptr findObjects(Ptr type,Ptr){if(type!=f->typeObj){assert(type&&type==f->extraTypes.at(f->kindClass("filter")+0x98));return f->array(8,f->rigidFilters.size(),f->rigidFilters.data());}assert(type);f->findCalls++;if(f->failFind)throw std::runtime_error("fake-find-failure");return f->array(8,f->scene.size(),f->scene.data());}
// Material read-back: _MainTex (#5) is the main texture, other names above 100; Time.frameCount counts up per call.
int32_t engineFrame(){static int32_t n=100;return ++n;}
Ptr matShader(Ptr,Ptr){static Ptr s=f->object("shader","miHoYo/Character/Body");return s;}
Ptr matTexture(Ptr m,int32_t id,Ptr){if(id==5)return f->diffuse[m];auto it=f->named.find(m);return it!=f->named.end()&&it->second.count(id)?it->second.at(id):0;}
Ptr matTextureIds(Ptr,Ptr){int32_t id=5;return f->array(4,1,&id);}
// Shader.PropertyToID for names made by newString (the Runtime's own lookups).
int32_t propertyToId(Ptr name,Ptr){auto it=f->strings.find(name);std::string n=it!=f->strings.end()?it->second:"";if(n=="_MainTex")return 5;return 100+int32_t(std::hash<std::string>()(n)%1000);}
// Texture-only diagnostics: the engine's Mesh / Texture getters (index ranges per submesh from texRanges, else one
// submesh 0..3); every texture 4x4, RGBA32, one mip. Read only: none of them changes anything.
std::map<Ptr,std::vector<std::pair<uint32_t,uint32_t>>> texRanges;
int32_t meshSubs(Ptr m,Ptr){auto it=texRanges.find(m);return it!=texRanges.end()?int32_t(it->second.size()):int32_t(load<uint32_t>(f->obj.at(m).shared+0xc0));}
int32_t meshVerts(Ptr m,Ptr){return int32_t(load<uint32_t>(f->obj.at(m).shared+0x74));}uint32_t meshReadable(Ptr p,Ptr){return f->readableMeshes.count(p)?0xffffff01u:0xffffff00u;}
uint32_t meshStart(Ptr m,int32_t i,Ptr){assert(i>=0&&i<meshSubs(m,0));auto it=texRanges.find(m);return it!=texRanges.end()?it->second[size_t(i)].first:0;}
uint32_t meshCount(Ptr m,int32_t i,Ptr){assert(i>=0&&i<meshSubs(m,0));auto it=texRanges.find(m);return it!=texRanges.end()?it->second[size_t(i)].second:3;}
int32_t texSide(Ptr t,Ptr){assert(t&&load<Ptr>(t+0x10));return 4;}int32_t texFormat(Ptr t,Ptr){assert(load<Ptr>(t)==f->kindClass("texture"));return 4;}int32_t texMips(Ptr t,Ptr){assert(load<Ptr>(t)==f->kindClass("texture"));return 1;}
// The game's LOD loaders (MiHoYoLodLoader): found by GameObject.GetComponent("MiHoYoLodLoader"); level byte 0xff while
// the loader switches by itself, else the level it is held at (IsLodLoaderSelfPaused: != 0xff).
std::map<Ptr,Ptr> lodOnGo;std::map<Ptr,unsigned> lodHeld,lodNow;unsigned lodLookups=0;
std::map<Ptr,std::vector<Ptr>> transformChildren;
unsigned childCounts=0;
int childCount(Ptr t,Ptr){childCounts++;return int(transformChildren[t].size());}
Ptr childAt(Ptr t,int i,Ptr){return transformChildren.at(t).at(size_t(i));}
Ptr byName(Ptr go,Ptr name,Ptr){assert(f->obj.at(go).kind=="gameobject");auto label=f->strings.at(name);if(label=="Transform")return f->transformByGo[go];if(label=="MeshFilter")return f->filterByGo[go];if(label=="MeshRenderer"||label=="SkinnedMeshRenderer")return f->rendererByGo[go];assert(label=="MiHoYoLodLoader");lodLookups++;auto it=lodOnGo.find(go);return it==lodOnGo.end()?0:it->second;}
uint32_t gameObjectActive(Ptr go,Ptr){assert(f->obj.at(go).kind=="gameobject");return f->inactiveGos.count(go)?0:1;}
uint32_t lodSelf(Ptr l,Ptr){assert(f->obj.at(l).kind=="lodloader");return lodHeld[l]!=0xff;}
void lodPauseAt(Ptr l,int32_t level,Ptr){assert(f->obj.at(l).kind=="lodloader"&&level>=0&&level<=7);lodHeld[l]=unsigned(level);lodNow[l]=unsigned(level);}
void lodResumeFn(Ptr l,Ptr){assert(f->obj.at(l).kind=="lodloader");lodHeld[l]=0xff;}
uint32_t lodLevelNow(Ptr l,Ptr){return lodNow[l];}
Ptr resolve(abi::Offset o){switch(o){
 case abi::componentByName:return reinterpret_cast<Ptr>(&byName);case abi::lodSelfPaused:return reinterpret_cast<Ptr>(&lodSelf);case abi::lodPause:return reinterpret_cast<Ptr>(&lodPauseAt);
 case abi::lodResume:return reinterpret_cast<Ptr>(&lodResumeFn);case abi::lodCurrent:return reinterpret_cast<Ptr>(&lodLevelNow);
#define FN(x,y) case abi::x:return reinterpret_cast<Ptr>(&y)
 FN(uiChildCount,childCount);FN(uiChild,childAt);FN(meshInit,meshInit);FN(goActive,gameObjectActive);FN(filterMesh,filterMesh);FN(filterSetMesh,filterSet);FN(getMesh,getMesh);FN(getMaterials,getMaterials);FN(getBones,getBones);FN(getName,getName);FN(getParent,parent);FN(clone,clone);FN(destroy,destroy);FN(pin,pin);FN(unpin,unpin);FN(setMesh,setMesh);FN(setMaterials,setMaterials);FN(arrayNew,newArray);FN(getBindposes,getBinds);FN(getPositions,getPos);FN(getUV,getUV);FN(getTriangles,getIdx);FN(getColors,getColors);FN(getTangents,getTangents);FN(setColors,setChannel);FN(setTangents,setChannel);FN(setUV2,setChannel);FN(setPositions,setPos);FN(setNormals,setAny);FN(setUV,setAny);FN(setTriangles,setAny);FN(setReadable,op);FN(setIndexFormat,op);FN(setSubmeshCount,submeshCount);FN(meshUpload,op);FN(meshFinish,action);FN(meshDynamic,action);FN(setSubmeshTriangles,sub);FN(textureType,texType);FN(objectNew,objectNew);FN(textureInit,texInit);FN(texturePixels,texPixels);FN(textureApply,action);FN(setHideFlags,setHide);FN(getHideFlags,getHide);FN(mainTexture,setMainTexture);FN(newString,newString);FN(nativeAlloc,nativeAlloc);FN(hasProperty,hasProp);FN(setTexture,setTex);FN(classFromType,classFromType);FN(typeObject,typeObject);FN(findObjectsOfType,findObjects);FN(findObjectsNative,findNative);FN(componentsInChildren,children);FN(gameObject,goOf);FN(wrapperFor,wrapperFor);
 FN(meshSubmeshes,meshSubs);FN(meshVertices,meshVerts);FN(meshReadable,meshReadable);FN(meshIndexStart,meshStart);FN(meshIndexCount,meshCount);
 FN(textureWidth,texSide);FN(textureHeight,texSide);FN(textureFormat,texFormat);FN(textureMips,texMips);
 FN(frameCount,engineFrame);FN(getShader,matShader);FN(getTexture,matTexture);FN(getTextureIds,matTextureIds);FN(propertyToId,propertyToId);
#undef FN
 default:throw std::runtime_error("Unexpected fake engine call: "+std::to_string(o));}}
}
int main(){
 Fake fake;f=&fake;
 std::string temp=(std::filesystem::temp_directory_path()/"gibox-observe-XXXXXX").string();
 assert(mkdtemp(temp.data()));
 const std::string root=temp,pkg="com.miHoYo.Yuanshen";
 // Vulkan configuration, live keys and persistence can run without any Unity Engine.
 {
  const auto shared=root+"/unknown-build";
  std::filesystem::create_directories(shared);
  auto& capture=vkcap::tracker();
  capture.enabled=true;capture.allSkins=true;capture.renderTextures=true;
  capture.skinMods={"gpu"};capture.renderMods={"gpu"};capture.routesReady.store(true);
  const auto file=shared+"/control.json";
  auto state=[&](bool on,int seq){
   return "{\"enabled\":"+std::string(on?"true":"false")+
    ",\"selected\":[\"gpu\"],\"variables\":{\"gpu\":{\"$choice\":2}},\"keys\":{\"gpu\":[{\"seq\":"+
    std::to_string(seq)+",\"section\":\"KeyCycle\",\"file\":0,\"select\":1}]}}";
  };
  VulkanControl control(shared);
  write(file,state(true,1));control.poll(1000);
  assert(capture.skinActive(0)&&capture.takeSkinKeys().empty());
  const auto choices=std::atomic_load(&capture.skinChoices);
  assert(choices&&choices->values.at("gpu").at("$choice")==2);
  write(file,state(true,2));control.poll(1100);
  const auto routed=capture.takeSkinKeys();
  assert(routed.size()==1&&routed.front().select==1&&routed.front().mod=="gpu");
  write(file,"{");control.poll(1200);
  assert(capture.skinActive(0)&&capture.takeSkinKeys().empty());
  const auto persist=logicPersistFile(shared,"gpu");
  capture.rememberLogic(persist,{"main",{{"$choice",2}},{}},true);
  control.poll(2000);
  assert(exists(persist)&&readLogicPersist(persist,"main",nullptr).at("$choice")==2);
  write(file,state(false,3));control.poll(2100);
  write(file,state(true,3));control.poll(2200);
  assert(capture.skinActive(0)&&capture.takeSkinKeys().empty());
  assert(JsonParser(text(shared+"/vulkan-status.json")).parse().at("active").boolean);
  capture.setSkinReplacement(false,true,{});
  capture.setRenderReplacement(false,{},"original");
  capture.routesReady.store(true);capture.renderMods.clear();capture.skinMods.clear();
  capture.enabled=false;capture.allSkins=false;capture.renderTextures=false;
  std::atomic_store(&capture.skinChoices,std::shared_ptr<const vkcap::SkinChoiceSnapshot>{});
 }
 Engine e(f->base);e.resolver=resolve;
 Ptr original=f->mesh(),world=f->renderer(original);
 const auto meshOf=[&](Ptr renderer){return f->obj[renderer].mesh;};
 // 17. The skeleton library while the character is still loading (no renderers yet): no error, recorded once they are
 //     there. A renderer whose bindposes do not match its bones is reported with the reason, once.
 {std::string media6=root+"/media6",shared6=media6+"/"+pkg+"/GIBox",logFile=shared6+"/GIBox Log.txt";std::filesystem::create_directories(shared6);
  write(shared6+"/control.json","{\"enabled\":false,\"selected\":[]}");f->world(0);
  Runtime lib(e,pkg,root+"/private6",media6,false);lib.tick(600000);lib.tick(600500);
  assert(!exists(shared6+"/skeletons/10000107/skeleton.json")&&(!exists(logFile)||text(logFile).find("bone-library-error")==std::string::npos));
  Ptr broken=f->renderer(f->mesh());store<uint64_t>(f->obj[f->obj[broken].mesh].arrays[abi::getBindposes]+0x18,2);f->world(broken);
  lib.tick(601200);lib.tick(612000);lib.tick(623000);auto log=text(logFile);auto at=log.find("bone-library-error 10000107：骨骼不完整：渲染器 1 个，加载中 0，骨骼数与绑定矩阵数不符 1");
  assert(at!=std::string::npos&&log.find("bone-library-error",at+1)==std::string::npos&&log.find("Body 骨骼 1 根，绑定矩阵 2 个")!=std::string::npos);
  Ptr good=f->renderer(original);f->world(good);lib.tick(634000);lib.tick(634500);assert(exists(shared6+"/skeletons/10000107/skeleton.json"));lib.shutdown();assert(f->handles.empty());}
 // A world character can remain at LOD1. Its active full preview supplies the actual full mesh/palette, with every
 // required part in one avatar instance. Wrong avatars, loaded assets, duplicate groups and split instances do not.
 {auto mediaFull=root+"/full-capture-media",sharedFull=mediaFull+"/"+pkg+"/GIBox",file=sharedFull+"/skeletons/10000107/skeleton.json";
  SkeletonRenderer saved;saved.name="Body";saved.target={"Body","Body",12022,1,1};saved.bones={"BoneA"};saved.parents={-1};saved.bindposes.resize(64);for(int i=0;i<4;i++){float one=1;std::memcpy(saved.bindposes.data()+i*20,&one,4);}auto old=skeletonJson(10000107,"OldCapture",{saved});std::filesystem::create_directories(std::filesystem::path(file).parent_path());write(file,old);
  write(sharedFull+"/control.json","{\"enabled\":false,\"selected\":[],\"refreshBones\":1,\"refreshBonesCharacter\":10000107,\"logLevel\":\"debug\"}");
  Ptr low=f->mesh("Body_LOD1",6594),body=f->renderer(low),face=f->renderer(f->mesh("Face_LOD1"),"BoneA","Face");Ptr worldParts[]={body,face};store<Ptr>(f->owner+0x68,f->array(8,2,worldParts));
  Ptr full=f->mesh("Body",12022),fullFace=f->mesh("Face"),wrong=f->renderer(full,"BoneA","Body",f->kavehRoot);
  Ptr previewRoot=f->object("transform","Avatar_Girl_Catalyst_Citlali_Manekin"),splitRoot=f->object("transform","Avatar_Girl_Catalyst_Citlali_Manekin");
  Ptr previewBody=f->renderer(full,"BoneA","Body",previewRoot),previewFace=f->renderer(fullFace,"BoneA","Face",previewRoot),splitFace=f->renderer(fullFace,"BoneA","Face",splitRoot);
  f->assets={previewBody,previewFace};f->scene={body,face,wrong};auto assetCalls=f->findAllCalls;
  Runtime capture(e,pkg,root+"/privateFullCapture",mediaFull,false);auto st=[&]{return JsonParser(text(sharedFull+"/status.json")).parse();};
  capture.tick(810000);capture.tick(810500);capture.tick(811000);assert(text(file)==old&&st().at("boneRefreshState").string=="waiting-full-mesh");
  assert(st().at("boneRefreshDetail").string.find("Body_LOD1")!=std::string::npos&&st().at("boneRefreshDetail").string.find("详情")!=std::string::npos);
  auto log=text(sharedFull+"/GIBox Log.txt");assert(log.find("bone-library-wait")==log.rfind("bone-library-wait"));
  f->scene={body,face,wrong,previewBody,splitFace};capture.tick(812000);assert(text(file)==old); // no joining roots
  f->scene={body,face,previewBody,previewFace,splitFace,f->renderer(full,"BoneA","Body",splitRoot)};capture.tick(814000);assert(text(file)==old); // ambiguous complete groups
  f->scene={body,face,previewBody,previewFace};Ptr binds=f->obj[full].arrays[abi::getBindposes];float nan=std::numeric_limits<float>::quiet_NaN();store<float>(binds+0x20,nan);capture.tick(816000);assert(text(file)==old);
  store<float>(binds+0x20,1.f);capture.tick(818000);capture.tick(818500);assert(text(file)==old); // two healthy full captures required
  capture.tick(820000);assert(st().at("boneRefreshState").string=="saving"&&text(file)!=old);capture.tick(820100);assert(st().at("boneRefreshState").string=="complete");
  auto records=readSkeleton(file);assert(records.size()==2&&records[0].target.mesh=="Body"&&records[0].target.vertices==12022&&records[1].target.mesh=="Face");
  assert(text(file).find("LOD")==std::string::npos&&text(sharedFull+"/GIBox Log.txt").find("bone-library-source 10000107：改用同 avatar 的完整模型实例，代替 Body / Body_LOD1")!=std::string::npos);
  auto searches=f->findCalls;capture.tick(822000);capture.tick(830000);assert(f->findCalls==searches&&f->findAllCalls==assetCalls&&meshOf(body)==low);
  capture.shutdown();assert(f->handles.empty());f->assets.clear();f->world(world);f->scene={world};}
 // 22. A partially loaded character never produces a partial library/export. A verified library is rechecked after
 //     a new request, and both bad captures and failed writes retry until healthy, then stop all capture reads.
 {std::string media11=root+"/media11",shared11=media11+"/"+pkg+"/GIBox",bones11=shared11+"/skeletons",file=bones11+"/10000107/skeleton.json";
  std::filesystem::create_directories(shared11);auto ctl11=[&](int request){write(shared11+"/control.json","{\"enabled\":false,\"selected\":[],\"exportBones\":"+std::to_string(request)+"}");};ctl11(0);
  Ptr bm=f->mesh(),fm=f->mesh("Face"),body=f->renderer(bm),face=f->renderer(fm,"FaceBone","Face");Ptr rs[]={body,face};store<Ptr>(f->owner+0x68,f->array(8,2,rs));
  Ptr faceBinds=f->obj[fm].arrays[abi::getBindposes];store<uint64_t>(faceBinds+0x18,2);
  Runtime complete(e,pkg,root+"/private11",media11,false);
  for(uint64_t t=1100000;t<=1103000;t+=500)complete.tick(t);
  assert(!exists(file)); // Body is good, but Face is not: no successful subset is published.
  ctl11(1);complete.tick(1103500);assert(!exists(file));
  store<uint64_t>(faceBinds+0x18,1);complete.tick(1104000);assert(!exists(file));complete.tick(1104500);complete.tick(1105000);
  auto healthy=text(file);assert(JsonParser(healthy).parse().at("renderers").array.size()==2);
  auto reads=f->bindposeReads;complete.tick(1106000);complete.tick(1107000);assert(f->bindposeReads==reads);
  bool exported=false;for(auto& d:std::filesystem::directory_iterator(bones11))if(d.path().filename().string().rfind("10000107-",0)==0){assert(JsonParser(text(d.path().string()+"/skeleton.json")).parse().at("renderers").array.size()==2);exported=true;}assert(exported);
  // Same renderer objects, a changed skeleton: two bones instead of one; an invalid matrix must keep the good record.
  Ptr ba=f->obj[body].bones,b1=load<Ptr>(ba+0x20),b2=f->object("bone","BoneB");f->obj[b2].parent=b1;Ptr bs[]={b1,b2};f->obj[body].bones=f->array(8,2,bs);
  Bytes bind(128);for(int n=0;n<2;n++)for(int j=0;j<4;j++){float one=1;std::memcpy(bind.data()+n*64+j*20,&one,4);}
  Ptr bindArray=f->array(64,2,bind.data());f->obj[bm].arrays[abi::getBindposes]=bindArray;store<uint64_t>(f->obj[bm].shared+0xe0,2);
  ctl11(2);store<float>(bindArray+0x20,std::numeric_limits<float>::quiet_NaN());complete.tick(1108000);complete.tick(1108500);assert(text(file)==healthy);
  store<float>(bindArray+0x20,1);complete.tick(1109000);assert(text(file)==healthy);complete.tick(1109500);complete.tick(1110000);
  auto updated=text(file);assert(updated!=healthy&&JsonParser(updated).parse().at("renderers").array[0].at("bones").array.size()==2);
  // A failed write is not marked complete; preserve the old record and recover automatically when storage works.
  ctl11(3);std::filesystem::create_directory(file+".tmp");f->obj[b2].name="UpdatedBoneB";complete.tick(1113000);complete.tick(1113500);complete.tick(1114000);assert(text(file)==updated);
  std::filesystem::remove_all(file+".tmp");complete.tick(1114500);complete.tick(1115000);assert(text(file).find("UpdatedBoneB")!=std::string::npos);
  reads=f->bindposeReads;complete.tick(1116000);complete.tick(1120000);assert(f->bindposeReads==reads);
  complete.shutdown();assert(f->handles.empty());}
 // 23. Preserve the 0.7.5 exit: a persistent structural defect may be excluded after 30 s, with one partial warning.
 {std::string mediaPartial=root+"/mediaPartial",sharedPartial=mediaPartial+"/"+pkg+"/GIBox",bonesPartial=sharedPartial+"/skeletons",logFile=sharedPartial+"/GIBox Log.txt";std::filesystem::create_directories(sharedPartial);
  write(sharedPartial+"/control.json","{\"enabled\":false,\"selected\":[],\"exportBones\":0}");
  Ptr good=f->renderer(original),broken=f->renderer(f->mesh(),"BoneA","Cloak");store<uint64_t>(f->obj[f->obj[broken].mesh].arrays[abi::getBindposes]+0x18,2);
  store<Ptr>(f->owner+0x68,f->array(8,2,std::vector<Ptr>{good,broken}.data()));
  Runtime part(e,pkg,root+"/privatePartial",mediaPartial,false);uint64_t t=1100000;
  for(;t<1100000+20000;t+=500){part.tick(t);}assert(!exists(bonesPartial+"/10000107/skeleton.json"));
  for(;t<1100000+40000;t+=500){part.tick(t);}auto lib=text(bonesPartial+"/10000107/skeleton.json");auto log=text(logFile);
  assert(lib.find("\"name\":\"Body\"")!=std::string::npos&&lib.find("Cloak")==std::string::npos&&log.find("runtime WARNING bone-library-partial 10000107：只记录完整的渲染器，排除 Cloak")!=std::string::npos);
  assert(log.find("bone-library-partial")==log.rfind("bone-library-partial"));auto reads=f->bindposeReads;part.tick(t+1000);part.tick(t+10000);assert(f->bindposeReads==reads);
  part.shutdown();assert(f->handles.empty());}
 // 36. A character-scoped request survives waiting, retries incomplete captures without overwriting the last good
 //     record, completes only after worker read-back, rejects stale completions and is acknowledged across restart.
 {std::string mediaRefresh=root+"/mediaRefresh",sharedRefresh=mediaRefresh+"/"+pkg+"/GIBox",bonesRefresh=sharedRefresh+"/skeletons";Ptr originalMesh=f->mesh(),w=f->renderer(originalMesh),completeBones=f->obj[w].bones;f->world(w);f->scene={w};
  Ptr entity=load<Ptr>(load<Ptr>(load<Ptr>(f->manager+kList)+0x10)+0x20);store<uint32_t>(entity+kConfig,10000200);
  SkeletonRenderer rec;rec.name="Body";rec.target={"Body","Body",3,1,1};rec.bones={"BoneA"};rec.parents={-1};rec.bindposes.resize(64);for(int i=0;i<4;i++){float one=1;std::memcpy(rec.bindposes.data()+i*20,&one,4);}
  auto old=skeletonJson(10000107,"OldCapture",{rec});std::string file=bonesRefresh+"/10000107/skeleton.json";std::filesystem::create_directories(bonesRefresh+"/10000107");write(file,old);
  auto request=[&](long long n){write(sharedRefresh+"/control.json","{\"enabled\":false,\"selected\":[],\"refreshBones\":"+std::to_string(n)+",\"refreshBonesCharacter\":10000107}");};
  request(901);
  {Runtime refresh(e,pkg,root+"/privateRefresh",mediaRefresh,false);auto st=[&]{return JsonParser(text(sharedRefresh+"/status.json")).parse();};
   refresh.tick(2500000);assert(st().at("boneRefreshState").string=="waiting-character"&&text(file)==old);
   store<uint32_t>(entity+kConfig,10000107);f->obj[w].bones=f->array(8,0);refresh.tick(2500600);refresh.tick(2501200);assert(st().at("boneRefreshState").string!="complete"&&text(file)==old);
   f->obj[w].bones=completeBones;refresh.tick(2501800);refresh.tick(2502400);assert(st().at("boneRefreshState").string=="saving");refresh.tick(2502500);assert(st().at("boneRefreshState").string=="complete"&&text(file)!=old);
   auto reads=f->bindposeReads;refresh.tick(2503100);assert(f->bindposeReads==reads);
   request(902);refresh.tick(2503700);refresh.tick(2504300);request(903);refresh.tick(2504400);assert(st().at("boneRefreshRequest").number==903&&st().at("boneRefreshState").string!="complete");
   refresh.tick(2505000);refresh.tick(2505100);assert(st().at("boneRefreshState").string=="complete");refresh.shutdown();}
  {Runtime restarted(e,pkg,root+"/privateRefreshRestart",mediaRefresh,false);restarted.tick(2510000);auto st=JsonParser(text(sharedRefresh+"/status.json")).parse();assert(st.at("boneRefreshRequest").number==903&&st.at("boneRefreshState").string=="complete");restarted.shutdown();}
  // A request queued while the game is not running is NOT discarded on first control load.
  request(904);{Runtime queued(e,pkg,root+"/privateRefreshQueued",mediaRefresh,false);queued.tick(2520000);queued.tick(2520600);queued.tick(2520700);auto st=JsonParser(text(sharedRefresh+"/status.json")).parse();assert(st.at("boneRefreshRequest").number==904&&st.at("boneRefreshState").string=="complete");queued.shutdown();}
  // Rewriting the library later (including automatic captures after an update) must not replay a completed request.
  // Also accept a legacy 0.7.10 acknowledgement carrying an obsolete CRC: the operation token remains authoritative.
  write(file,old);write(sharedRefresh+"/bone-refresh-result.json","{\"request\":904,\"character\":10000107,\"crc32\":0}");
  {Runtime rewritten(e,pkg,root+"/privateRefreshRewritten",mediaRefresh,false);rewritten.tick(2530000);auto done=JsonParser(text(sharedRefresh+"/status.json")).parse();assert(done.at("boneRefreshRequest").number==904&&done.at("boneRefreshState").string=="complete");rewritten.shutdown();}
  // An acknowledgement belonging to another character must not suppress a real request with the same token.
  write(sharedRefresh+"/bone-refresh-result.json","{\"request\":904,\"character\":10000200}");
  {Runtime wrongCharacter(e,pkg,root+"/privateRefreshWrongCharacter",mediaRefresh,false);wrongCharacter.tick(2540000);auto pending=JsonParser(text(sharedRefresh+"/status.json")).parse();assert(pending.at("boneRefreshState").string!="complete");wrongCharacter.tick(2540600);wrongCharacter.tick(2540700);auto done=JsonParser(text(sharedRefresh+"/status.json")).parse();assert(done.at("boneRefreshState").string=="complete");wrongCharacter.shutdown();}
  assert(f->handles.empty());}
 // A different character in the archive: collect under its own ID, even with replacement off; built-ins stay untouched.
 {std::string mediaP=root+"/mediaPolicy",sp=mediaP+"/"+pkg+"/GIBox";
  std::filesystem::create_directories(sp);
  write(sp+"/skeleton-policy.json",R"J({"models":{"citlali":10000107,"vodyanitsa":10000140},"outfits":{},"builtin":["avatar_girl_catalyst_citlali"]})J");
  write(sp+"/control.json",R"J({"enabled":false,"selected":[]})J");
  Ptr vr=f->object("transform","Avatar_Girl_Catalyst_Vodyanitsa_Manekin"),v=f->renderer(f->mesh(),"BoneA","Body",vr);
  Ptr w=f->renderer(f->mesh());f->world(w);f->scene={w,v};
  {Runtime rt(e,pkg,root+"/privatePolicy",mediaP,false);for(uint64_t t=8500000;t<8510000;t+=500)rt.tick(t);
   auto path=sp+"/skeletons/10000140/skeleton.json";assert(exists(path)&&text(path).find("Vodyanitsa")!=std::string::npos);
   assert(!exists(sp+"/skeletons/10000107/skeleton.json"));
   auto before=text(path);write(sp+"/control.json",R"J({"enabled":false,"selected":[],"refreshBones":1,"refreshBonesCharacter":10000140})J");
   for(uint64_t t=8510000;t<8520000;t+=500)rt.tick(t);
   assert(exists(sp+"/bone-refresh-result.json")&&text(sp+"/bone-refresh-result.json").find("10000140")!=std::string::npos&&text(path)==before);
   rt.shutdown();assert(f->handles.empty());}
  std::filesystem::remove(sp+"/skeletons/10000140/skeleton.json");
  write(sp+"/skeleton-policy.json",R"J({"models":{"citlali":10000107,"vodyanitsa":10000140},"outfits":{},"builtin":["avatar_girl_catalyst_citlali","avatar_girl_catalyst_vodyanitsa"]})J");
  write(sp+"/control.json",R"J({"enabled":false,"selected":[]})J");
  {Runtime rt(e,pkg,root+"/privatePolicy2",mediaP,false);for(uint64_t t=8520000;t<8530000;t+=500)rt.tick(t);
   assert(!exists(sp+"/skeletons/10000140/skeleton.json"));
   write(sp+"/control.json",R"J({"enabled":false,"selected":[],"refreshBones":2,"refreshBonesCharacter":10000140})J");
   for(uint64_t t=8530000;t<8540000;t+=500)rt.tick(t);
   assert(exists(sp+"/skeletons/10000140/skeleton.json")&&text(sp+"/bone-refresh-result.json").find("\"request\":2")!=std::string::npos);
   rt.shutdown();assert(f->handles.empty());}
  f->world(0);f->scene={};}
 // 40. Texture-only mods, phase 1: a texture-diag file for the controlled character gives one renderer / material /
 //     match line each (here without IL2CPP exports: the per-submesh layout is reported unavailable and the rule is
 //     matched by name and counts, never confirmed), nothing is written to the game, and nothing repeats while nothing
 //     changes; another material array is read and logged again; a file for another character only waits.
 {std::string mediaDiag=root+"/mediaDiag",sharedDiag=mediaDiag+"/"+pkg+"/GIBox",logFile=sharedDiag+"/GIBox Log.txt";std::filesystem::create_directories(sharedDiag+"/texture-diag");
  write(sharedDiag+"/control.json",R"J({"enabled":true,"selected":[],"textureMods":{"hashMode":"collect"}})J");
  Ptr diagEntity=load<Ptr>(load<Ptr>(load<Ptr>(f->manager+kList)+0x10)+0x20);store<uint32_t>(diagEntity+kConfig,10000107);
  Ptr body=f->renderer(f->mesh("Body",3)),mat=load<Ptr>(f->obj[body].materials+0x20),tex=f->object("texture","Avatar_Tex_Body_Diffuse");f->diffuse[mat]=tex;f->world(body);
  write(sharedDiag+"/texture-diag/Mod.json",R"J({"format":"gibox-texture-diag","version":1,"name":"Mod","ini":"Mod.ini","character":10000107,"rules":[
   {"section":"TextureOverrideModBodyA","part":"ModBodyA","hint":"body","slotLetter":0,"hash":"d5ae71a3","first":0,"kind":"segment","textures":[{"slot":"resource\\gimi\\diffuse","resource":"rbody","role":"diffuse","condition":"","via":""}]},
   {"section":"TextureOverrideModPos","part":"ModPos","hint":"pos","hash":"0e33fe05","first":-1,"kind":"control","textures":[]}],"resources":[],"variables":[],"otherInis":[],"notes":[]})J");
  write(sharedDiag+"/texture-diag/Other.json",R"J({"format":"gibox-texture-diag","version":1,"name":"Other","character":10000200,"rules":[]})J");
  write(sharedDiag+"/texture-diag/Broken.json","{");
  unsigned writes=gameWrites,clones=f->clones;
  Runtime td(e,pkg,root+"/privateDiag",mediaDiag,false);for(uint64_t now=5000000;now<=5004000;now+=500)td.tick(now);auto log=text(logFile);
  auto count=[&](const std::string& x){size_t n=0;for(size_t p=log.find(x);p!=std::string::npos;p=log.find(x,p+1))n++;return n;};
  assert(gameWrites==writes&&f->clones==clones&&f->diffuse[mat]==tex&&load<Ptr>(f->obj[body].materials+0x20)==mat);
  assert(count("texture-diag-ini Mod：TextureOverrideModBodyA，hash d5ae71a3，match_first_index 0，优先级 0，类型 segment，部件 body，槽字母 A")==1);
  // No IL2CPP exports here, as in the game: the engine's own Mesh / Texture getters give the layout and the sizes.
  assert(count("texture-diag-renderer 角色 10000107，渲染器 Body#")==1&&count("精度 完整（按名称），顶点 3，子网格（原生）1，subMeshCount 1，vertexCount 3，骨骼 1，可读 false，材质 ")==1);
  assert(count("，布局 ")==0&&count("texture-diag-unsupported Body#")==0);
  assert(count("texture-diag-submesh Body#")==1&&count("子网格 0，indexStart 0，indexCount 3，按位置对应材质槽 0（Material）")==1);
  assert(count("texture-diag-material Body#")==1&&count("着色器 miHoYo/Character/Body，贴图 [_MainTex=Avatar_Tex_Body_Diffuse 4x4 4 (RGBA32)，mip 1]")==1);
  assert(count("texture-diag-match Mod：TextureOverrideModBodyA，hash d5ae71a3，match_first_index 0 → 确定匹配，渲染器 Body#")==1&&count("→ _MainTex（材质有此属性，当前为 Avatar_Tex_Body_Diffuse 4x4 4 (RGBA32)）")==1);
  assert(count("texture-diag-match Mod：角色 10000107 的渲染器 1 个，确定匹配 1，高可信候选 0，存在歧义 0，无法匹配 0，无贴图 1；只读诊断")==1&&count("texture-diag-match Mod：TextureOverrideModPos")==0);
  assert(count("texture-diag-unsupported "+sharedDiag+"/texture-diag/Broken.json：")==1&&count("texture-diag-match Other")==0);
  // The game gives the renderer other materials: read and matched again, still nothing written.
  Ptr mat2=f->object("material","Material2");f->diffuse[mat2]=tex;f->obj[body].materials=f->typed("material",mat2);td.tick(5005000);td.tick(5006000);log=text(logFile);
  assert(count("texture-diag-material Body#")==2&&count("材质 Material2#")==1&&gameWrites==writes);
  // Another character controlled: only the file for it is considered.
  // The field shows a lower LOD (Body_LOD1, as on the device); the party page has the full mesh of the same avatar:
  // that twin is read and matched in its place, the LOD one only logged. No game writes either way.
  Ptr lodBody=f->renderer(f->mesh("Body_LOD1",2)),fullBody=f->renderer(f->mesh("Body",3));
  for(Ptr r:{lodBody,fullBody}){Ptr m=load<Ptr>(f->obj[r].materials+0x20);f->diffuse[m]=tex;}
  f->world(lodBody);f->scene={lodBody,fullBody};for(uint64_t now=5006500;now<=5009000;now+=500)td.tick(now);log=text(logFile);
  assert(count("网格 Body_LOD1#")==1&&count("精度 低精度（按名称），顶点 2")==1&&count("场景中另有完整精度的同一网格 Body#"+texdiag::hexOf(load<Ptr>(lodBody+0x10))+"，按它匹配")==1);
  assert(count("texture-diag-match Mod：TextureOverrideModBodyA，hash d5ae71a3，match_first_index 0 → 确定匹配，渲染器 Body#"+texdiag::hexOf(load<Ptr>(fullBody+0x10))+"，网格 Body，")==1&&gameWrites==writes);
  f->scene.clear();f->world(body);
  store<uint32_t>(diagEntity+kConfig,10000200);td.tick(5017000);td.tick(5018000);log=text(logFile);
  assert(count("texture-diag-match Other：角色 10000200 的渲染器 1 个，确定匹配 0")==1&&count("texture-diag-match Mod：TextureOverrideModBodyA")==3&&count("网格 Body_LOD1，子网格")==0);
  store<uint32_t>(diagEntity+kConfig,10000107);td.shutdown();assert(f->handles.empty());f->world(0);}
 // Game 7.2: the manager's and the entity's ID fields are found by what they hold (offsets.hpp candidates). Two entity
 // fields in the config range with different values: nothing is taken and the candidates are logged; once one of them
 // leaves the range, the other is taken.
 {Ptr ent=load<Ptr>(load<Ptr>(load<Ptr>(f->manager+kList)+0x10)+0x20);uint32_t was=load<uint32_t>(ent+kConfig);store<uint32_t>(ent+kConfig,10000107);store<uint32_t>(ent+0x3cc,10000002);
  std::string lm=root+"/layout-media",ll=lm+"/"+pkg+"/GIBox/GIBox Log.txt";Runtime lr(e,pkg,root+"/layout-private",lm,false);
  for(uint64_t now=9000000;now<9001000;now+=200){lr.tick(now);}
  auto l=text(ll);
  assert(l.find("layout-wait 仍有 2 种字段组合符合，等待只剩一种：")!=std::string::npos&&l.find("config id 0x3cc（list 0x160，config 10000002）")!=std::string::npos&&l.find("layout 已按字段内容确定本版本的实体字段")==std::string::npos);
  store<uint32_t>(ent+0x3cc,0);for(uint64_t now=9001000;now<9002000;now+=200){lr.tick(now);}
  l=text(ll);
  assert(l.find("layout 已按字段内容确定本版本的实体字段：manager id 0x2a8，runtime id 0x464，config id 0x45c（list 0x160，config 10000107）")!=std::string::npos);
  lr.shutdown();
  // Two runtime-ID fields that always hold the same value (7.2's device log: 0x330 and 0x3f4): taken as one after 30.
  store<uint32_t>(ent+0x3f4,load<uint32_t>(ent+kRuntime));std::string lm2=root+"/layout-media2",ll2=lm2+"/"+pkg+"/GIBox/GIBox Log.txt";Runtime lr2(e,pkg,root+"/layout-private2",lm2,false);
  for(uint64_t now=9100000;now<9110000;now+=200){lr2.tick(now);}
  l=text(ll2);assert(l.find("layout-wait 仍有 2 种字段组合符合")!=std::string::npos&&l.find("runtime ID 字段 0x3f4、0x464 在每个实体上连续 30 次取值相同，按同一字段处理（0x3f4）")!=std::string::npos);
  lr2.shutdown();store<uint32_t>(ent+0x3f4,0);store<uint32_t>(ent+kConfig,was);}
 {const auto handles=f->handles;auto& capture=ms::vkcap::tracker();capture.installed(true,"");capture.allSkins=true;capture.skinMods={"GpuFallback"};
  capture.textureUpload=0;capture.indexedDrawSeen=false;
  const auto dir=root+"/vulkan-fallback",sharedGpu=dir+"/"+pkg+"/GIBox";
  writeModel(sharedGpu+"/models/GpuFallback",Spec().withTarget(fixture::target("Body")));
  ms::write(sharedGpu+"/control.json","{\"enabled\":true,\"selected\":[\"GpuFallback\"]}");
  Ptr base=f->mesh("Body"),renderer=f->renderer(base);f->world(renderer);f->scene={renderer};
  const Ptr loader=f->object("lodloader","MiHoYoLodLoader");lodHeld[loader]=0xff;lodNow[loader]=2;
  lodOnGo[goOf(renderer,0)]=loader;
  Runtime gpu(e,pkg,root+"/vulkan-fallback-private",dir,false);
  const auto persist=ms::logicPersistFile(sharedGpu,"GpuFallback");
  capture.rememberLogic(persist,{"fixture",{{"$variant",2}}},true);
  uint64_t now=20000000;for(unsigned i=0;i<20;i++,now+=100)gpu.tick(now);
  assert(ms::readLogicPersist(persist,"fixture").at("$variant")==2&&capture.logicSaves(sharedGpu+"/logic-persist/").empty());
  assert(meshOf(renderer)==base&&capture.skinActive(0)&&lodHeld[loader]==0);
  capture.textureUpload=-1;gpu.tick(now);now+=100;
  assert(meshOf(renderer)==base);
  ms::write(sharedGpu+"/control.json",R"J({"enabled":true,"selected":["GpuFallback"],"useUnityModels":true})J");
  for(unsigned i=0;i<10;i++,now+=100)gpu.tick(now);
  assert(meshOf(renderer)==base&&capture.skinActive(0));
  lodHeld[loader]=2;lodNow[loader]=2;gpu.tick(now+1000);
  assert(lodHeld[loader]==0&&meshOf(renderer)==base);
  ms::write(sharedGpu+"/control.json",R"J({"enabled":true,"selected":[]})J");
  gpu.tick(now+2100);
  assert(!capture.skinActive(0)&&lodHeld[loader]==2&&meshOf(renderer)==base);
  gpu.shutdown();assert(meshOf(renderer)==base&&lodHeld[loader]==2&&f->handles==handles);
  lodOnGo.erase(goOf(renderer,0));
  capture.installed(false,"");capture.allSkins=false;capture.skinMods.clear();}
 std::filesystem::remove_all(root);
 std::cout<<"Native runtime: PASS (read-only capture, bone export and refresh, entity calibration, Vulkan-only selection, LOD lifecycle)\n";
}
