// Index-buffer hashes as 3DMigoto computes them (vk_capture.hpp) and the tracker that finds index bytes in mapped memory.
#include "vk_capture.hpp"
#include <cassert>
#include <array>
#include <cstdio>
#include <iostream>
using namespace ms::vkcap;
int main(){
 {Tracker backend;backend.enabled=true;backend.allSkins=true;backend.skinMods={"Model"};
  assert(backend.hasSkin("Model")&&!backend.hasSkin("Other")&&!backend.skinBackendReady());
  backend.drawIndexed(1,0,1,0,0,0);backend.textureUpload=1;
  assert(!backend.skinBackendReady());
  backend.textureUpload=0;backend.drawIndexed(1,3,1,0,0,0);
  assert(!backend.skinBackendReady());
  backend.textureUpload=1;
  assert(backend.skinBackendReady());
  backend.textureUpload=-1;
  assert(!backend.skinBackendReady());
 }
 // CRC-32C check value, and crc32c_append: a CRC continued over a second part equals the CRC of both.
 assert(crc32c(0,"123456789",9)==0xE3069283u&&crc32c(0,"",0)==0);
 assert(crc32c(crc32c(0,"1234",4),"56789",5)==0xE3069283u);
 // HackerDevice::CreateBuffer: data hash, then the 24-byte desc appended (DEFAULT + IB, DEFAULT + IB|SRV|UAV, IMMUTABLE + IB).
 uint16_t idx[6]={0,1,2,2,1,3};auto hs=ibHashes(reinterpret_cast<const uint8_t*>(idx),sizeof idx);
 {Tracker early;early.allSkins=true;early.allForms=false;early.probeOnly=true;early.routesReady=false;
  early.created(19,sizeof idx,0x40);early.bound(19,19,0);early.mapped(19,0,sizeof idx,idx);early.indexBound(19,0,1,0);
  SkinHit before,after;
  early.drawIndexed(1,3,1,3,0,0,&before);assert(!before);
  early.iniSkinRules[hs[2].value]={{0,1,3,3}};early.setDrawHashes({hs[2].value});
  assert(early.takeIndexUploads().first==Profiles{0});
  early.drawIndexed(1,3,1,3,0,0,&after);
  assert(after&&after.profile==0&&after.slot==1&&early.drawStats().front().uploads==1);
 }
 uint32_t data=crc32c(0,idx,sizeof idx);D3D11BufferDesc d;d.byteWidth=sizeof idx;d.bindFlags=2;
 assert(hs[0].variant==0&&hs[0].value==data&&hs[1].variant==1&&hs[1].value==crc32c(data,&d,sizeof d));
 d.bindFlags=0x8A;assert(hs[2].value==crc32c(data,&d,sizeof d));d.bindFlags=2;d.usage=1;assert(hs[3].value==crc32c(data,&d,sizeof d));
 // Device evidence (0.7.57 capture, ib-hashes.txt): Linnea's Body index data (204924 bytes, data hash 8ee07611) gives the
 // GIMI rule hash e282f691 with Bind IB|SRV|UAV; the Traveler's Body (87822 bytes, 72b6b481) gives dfb54407 with Bind IB.
 {D3D11BufferDesc l;l.byteWidth=204924;l.bindFlags=0x8A;D3D11BufferDesc t;t.byteWidth=87822;t.bindFlags=0x2;
  assert(crc32c(0x8ee07611u,&l,sizeof l)==0xe282f691u&&crc32c(0x72b6b481u,&t,sizeof t)==0xdfb54407u);}
 // Widened to 32 bit (format 1), and the 12 bytes read as 3 32-bit values narrowed back (format 2, all fit in 16 bit).
 uint32_t wide[6]={0,1,2,2,1,3};D3D11BufferDesc w;w.byteWidth=sizeof wide;w.bindFlags=2;
 assert(hs[4].variant==4&&hs[4].value==crc32c(0,wide,sizeof wide)&&hs[5].value==crc32c(crc32c(0,wide,sizeof wide),&w,sizeof w));
 assert(hs.size()==8&&variantName(5)=="16-bit widened to 32-bit, desc DEFAULT, Bind=IB"&&variantName(2)=="as uploaded, desc DEFAULT, Bind=IB|SRV|UAV");   // as 32-bit these values exceed 16 bit
 auto hw=ibHashes(reinterpret_cast<const uint8_t*>(wide),sizeof wide);   // 32-bit data: as uploaded, widened, narrowed back
 assert(hw.size()==12&&hw[8].variant==8&&hw[8].value==hs[0].value&&hw[9].value==hs[1].value&&hw[0].value==hs[4].value);
 uint32_t big[2]={70000,1};assert(ibHashes(reinterpret_cast<const uint8_t*>(big),8).size()==8);   // a value over 16 bit: no narrowing
 {Tracker track;track.hotReload=true;track.inspectResources=true;track.allForms=true;
  std::array<uint8_t,128> data{};
  for(unsigned i=0;i<data.size();++i)data[i]=uint8_t(i+10);
  track.created(1,data.size(),1);track.bound(1,2,0);track.mapped(2,0,data.size(),data.data());
  track.imageCreated(3,4,4,1,1,1,1,4,37,2,1,1,4,28);
  track.imageView(4,3,0,0);track.pipelineCreated(5,6,{});
  track.descriptorLayout(7,{},{{0,2}});track.descriptorAllocated(8,9,7);
  track.descriptorWrite(8,0,1,{ResourceKind::Texture,4});
  const uint64_t set=8;
  const ResourceSlot tex{ResourceKind::Texture,0,0,1};
  auto bind=[&](uintptr_t id){track.bindPipeline(id,false,5);track.bindDescriptors(id,false,6,0,&set,1,nullptr,0);};
  bind(10);bind(11);
  const ImageCopy left{0,4,0,0,2,4,false,0,0,0,0,true},right{8,4,0,0,2,4,false,2,0,0,0,true};
  const auto hash=crc32c(0,data.data(),64);
  const uint32_t desc[]={4,4,1,1,28,1,0,0,8,0,0};
  const auto pc=crc32c(hash,desc,sizeof desc),legacy=crc32c(crc32c(0,data.data(),16),desc,sizeof desc);
  assert(pc==pcTextureHash(hash,4,4,1,28,0));
  std::unordered_set<uint32_t> index{hash,pc,legacy};
  std::vector<ResourceMatch> hits;
  track.copiedImage(10,1,3,right);
  track.boundObservationResources(10,index,hits);assert(hits.empty());
  track.copiedImage(11,1,3,left);
  track.boundObservationResources(11,index,hits);assert(hits.empty());
  track.submitted(10);
  track.boundObservationResources(11,index,hits);assert(hits.size()==3);
  for(const auto& hit:hits)assert(hit.slot==tex&&hit.raw.value_or(hit.hash)==hash);
  track.submitted(11);track.beginCommands(10);bind(10);
  assert(track.boundResource(10,tex)==hash);
  track.copiedImage(10,1,3,left);assert(!track.boundResource(10,tex));
  track.copiedImage(10,1,3,right);assert(track.boundResource(10,tex)==hash);
  track.imageChanged(10,3,0,1,0,1);assert(!track.boundResource(10,tex));
  track.imageDestroyed(3);track.imageCreated(3,4,4,1,1,1,1,4,37,2,1,1,4,28);
  track.copiedImage(10,1,3,{0,0,0,0,4,4,true});assert(!track.boundResource(10,tex));
  track.imageCreated(12,4,4,1,2,1,1,4,37,2,1,1,4,28);
  track.imageView(13,12,0,1);track.descriptorWrite(8,0,1,{ResourceKind::Texture,13});
  track.copiedImage(10,1,12,{0,4,0,1,4,4,false,0,0,4,1,true});
  assert(track.boundResource(10,tex)==crc32c(0,data.data()+64,64));
  for(unsigned window=0;window<3;window++){
   for(unsigned i=0;i<70;i++){
    data[0]=uint8_t(i+70*window);
    track.copiedImage(10,1,12,{0,4,0,1,4,4,true});
    for(unsigned pass=0;pass<32;pass++)track.observeResources(10,false);
   }
   const auto samples=track.takeResourceSamples();
   assert(!samples.empty()&&samples.size()<=48);
  }
 }
 // Staging copy: the source bytes read when the copy is recorded; one region beyond the source is not read.
 Tracker t;uint8_t staging[32]={};std::memcpy(staging+8,idx,sizeof idx);
 t.created(1,12,0x40);t.created(2,32,0x1);t.bound(2,9,0);t.mapped(9,0,32,staging);
 Copy c[2]={{8,0,12},{24,0,12}};t.copied(2,1,c,2);auto blobs=t.take();auto st=t.stats();
 assert(blobs.size()==1&&blobs[0].bytes==12&&blobs[0].via=="staging copy"&&blobs[0].hashes[1].value==hs[1].value&&blobs[0].max16==3&&blobs[0].head16.size()==6&&st.copies==2&&st.outOfRange==1);
 // A copy whose source memory is not mapped is counted, not read; a copy into a buffer that is not an index buffer is ignored.
 t.created(3,32,0x1);t.bound(3,10,0);t.copied(3,1,c,1);t.created(4,12,0x80);t.copied(2,4,c,1);assert(t.take().empty()&&t.stats().notMapped==1&&t.stats().copies==3);
 // An index buffer in mapped memory: read once at its first bind, from the bind offset to its end; the memory offset counts.
 uint8_t host[64]={};std::memcpy(host+16+4,idx,sizeof idx);t.created(5,16,0x40);t.bound(5,11,16);t.mapped(11,0,64,host);
 t.indexBound(5,4);t.indexBound(5,4);blobs=t.take();assert(blobs.size()==1&&blobs[0].bytes==12&&blobs[0].hashes[1].value==hs[1].value&&t.stats().mappedBinds==1);
 // A filled-by-copy index buffer is not read again at its bind; an unmapped memory is no longer read.
 t.indexBound(1,0);t.unmapped(11);t.created(6,16,0x40);t.bound(6,11,16);t.indexBound(6,0);assert(t.take().empty()&&t.stats().notMapped==2);
 // Modes (1.0.3): hashMode first, else the old switches; match / collect hash the data as uploaded only (4 values, the
 // same as the full set's first four).
 assert(modeFrom("full",false,false)==Mode::Full&&modeFrom("off",true,true)==Mode::Off&&modeFrom("",false,true)==Mode::Collect&&modeFrom("",true,false)==Mode::Match&&modeFrom("x",false,false)==Mode::Off);
 {Tracker one;one.allForms=false;uint8_t h2[12];std::memcpy(h2,idx,12);one.created(7,12,0x40);one.bound(7,12,0);one.mapped(12,0,12,h2);one.indexBound(7,0);auto b=one.take();
  assert(b.size()==1&&b[0].hashes.size()==4);for(size_t i=0;i<4;i++)assert(b[0].hashes[i].value==hs[i].value&&b[0].hashes[i].variant==hs[i].variant);}
 assert(drawHash("5B4cDC9c")==0x5b4cdc9cu&&drawHash("00000000")==0u&&!drawHash("0xfedcba")&&!drawHash("-1234567"));
 assert(paimonTintPart(paimonBodyHash,61224,0,26226,2,1,0,0)==0);
 assert(paimonTintPart(paimonBodyHash,61224,26226,4386,2,1,0,0)==1);
 assert(paimonTintPart(paimonBodyHash,61224,0,4386,2,1,0,0)<0&&paimonTintPart(paimonBodyHash,61224,26226,4386,4,1,0,0)<0);
 assert(paimonTintPart(paimonBodyHash,61224,26226,4386,2,2,0,0)<0&&paimonTintPart(paimonBodyHash,61224,26226,4386,2,1,1,0)<0);
 {uint32_t spirv[]={0x07230203,0x10000,0,8,0,(5u<<16)|5u,2,0x69614d5f,0x7865546e,0,(4u<<16)|71u,2,34,0,(4u<<16)|71u,2,33,0};
  constexpr size_t words=sizeof spirv/sizeof spirv[0];
  assert(mainTextureBinding(spirv,words)&&!mainTextureBinding(spirv,words-1));
  spirv[words-1]=1;assert(!mainTextureBinding(spirv,words));
  spirv[words-1]=0;spirv[15]=3;assert(!mainTextureBinding(spirv,words));}
 {std::vector<uint32_t> shader{0x07230203u,0x10000,0,8,0};
  auto texture=[&](const char* name,uint32_t id,uint32_t set,uint32_t slot){
   const size_t length=std::strlen(name)+1,words=(length+3)/4;
   shader.insert(shader.end(),{uint32_t((words+2)<<16)|5u,id});
   auto at=shader.size();shader.resize(at+words);std::memcpy(shader.data()+at,name,length);
   shader.insert(shader.end(),{(4u<<16)|71u,id,34,set,(4u<<16)|71u,id,33,slot});
  };
  auto slots=[&]{return materialTextureSlots(shader.data(),shader.size());};
  texture("_LightMapTex",2,0,1);
  auto roles=slots();assert(!roles[0]&&roles[1]&&roles[1]->binding==1&&!roles[2]&&!roles[3]);
  texture("_MainTex",3,2,3);texture("_BumpMap",4,0,2);texture("_PackedShadowRampTex",5,0,4);
  roles=slots();assert(roles[0]->set==2&&roles[0]->binding==3&&roles[1]->binding==1&&roles[2]->binding==2&&!roles[3]);
  texture("_LightMap",6,0,0);
  roles=slots();assert(roles[0]->binding==3&&!roles[1]&&roles[2]->binding==2&&!roles[3]);
 }
 {Tracker probe;probe.allForms=false;probe.probeOnly=true;probe.setDrawHashes({hs[1].value});
  probe.created(1,64,0x40);probe.created(2,32,0x1);probe.bound(1,10,0);probe.bound(2,9,0);probe.mapped(9,0,32,staging);
  Copy upload{8,16,12};probe.copied(2,1,&upload,1);
  probe.indexBound(1,4,11,0); // 16-bit indices, bind twelve bytes before this upload
  probe.drawIndexed(12,3,1,7,0,0); // a different command buffer
  probe.drawIndexed(11,3,1,5,0,0); // begins before the upload
  probe.drawIndexed(11,3,1,10,0,0); // ends after the upload
  assert(probe.takeDraws().empty());
  probe.drawIndexed(11,3,2,7,-4,1);probe.drawIndexed(11,3,2,7,-4,1);
  auto draws=probe.takeDraws();assert(draws.size()==1&&draws[0].hash==hs[1].value&&draws[0].buffer==1&&draws[0].uploadOffset==16&&draws[0].bindOffset==4&&draws[0].first==7&&draws[0].relativeFirst==1&&
    draws[0].indexBits==16&&draws[0].count==3&&draws[0].baseVertex==-4&&draws[0].instances==2&&draws[0].firstInstance==1);
  assert(probe.take().empty()&&probe.takeDraws().empty()&&probe.stats().indexedDraws==5);
  probe.beginCommands(11);probe.drawIndexed(11,2,1,7,0,0);assert(probe.takeDraws().empty());
  probe.indexBound(1,16,11,0);probe.indexBound(0,0,11,0);probe.drawIndexed(11,2,1,0,0,0);assert(probe.takeDraws().empty());
  probe.indexBound(1,16,11,0);
  Copy overwrite{0,18,2};probe.copied(2,1,&overwrite,1);
  probe.drawIndexed(11,2,1,0,0,0);assert(probe.takeDraws().empty());
  probe.destroyed(1);probe.created(1,64,0x40);probe.bound(1,10,0);probe.copied(2,1,&upload,1);
  probe.drawIndexed(11,2,1,0,0,0);assert(probe.takeDraws().empty());
  probe.indexBound(1,16,11,1);probe.drawIndexed(11,2,1,1,0,0);
  draws=probe.takeDraws();assert(draws.size()==1&&draws[0].indexBits==32&&draws[0].relativeFirst==1);
 }
 {Tracker probe;probe.allForms=false;probe.probeOnly=true;
  const std::array<uint16_t,6> elsewhere{10,20,30,40,50,60};
  auto other=ibHashes(reinterpret_cast<const uint8_t*>(elsewhere.data()),sizeof elsewhere)[1].value;
  probe.setDrawHashes({hs[1].value,hs[2].value,hs[2].value,other,0});
  probe.created(11,12,0x40);probe.bound(11,11,0);probe.mapped(11,0,12,idx);
  probe.created(22,12,0x40);probe.bound(22,22,0);probe.mapped(22,0,12,elsewhere.data());
  probe.indexBound(11,0,1,0);probe.indexBound(22,0,2,0);
  // An instanced draw family for one object reaches the cap; the other object still reports independently.
  for(uint32_t i=0;i<=Tracker::maxDrawsPerHash;i++)probe.drawIndexed(1,6,1,0,0,i);
  probe.drawIndexed(2,3,1,3,0,0);
  auto draws=probe.takeDraws();assert(draws.size()==2*Tracker::maxDrawsPerHash+1&&probe.takeDraws().empty());
  for(const auto& d:draws){if(d.hash==other){assert(d.buffer==22&&d.relativeFirst==3);}else{assert((d.hash==hs[1].value||d.hash==hs[2].value)&&d.buffer==11&&d.relativeFirst==0);}}
  auto stats=probe.drawStats();assert(stats.size()==4&&stats.front().hash==0&&stats.front().uploads==0&&stats.front().draws==0);
  for(size_t i=1;i<stats.size();++i){assert(stats[i].uploads==1&&stats[i].draws==(stats[i].hash==other?1:Tracker::maxDrawsPerHash));}
  assert(probe.stats().uploads==2&&probe.stats().drawProbeUploads==2&&probe.take().empty());
  probe.allSkins=true;probe.skinMods={"First","Second"};probe.setSkinReplacement(true,true,{"Second"});
  probe.skinRoutes[hs[1].value]={hs[1].value,6,0,{{0,3},{3,3}}};
  probe.skinRoutes[other]={other,6,1,{{0,3},{3,3}}};
  SkinHit a,b,shortDraw;
  probe.drawIndexed(1,3,1,0,0,0,&a);probe.drawIndexed(2,3,1,3,0,0,&b);probe.drawIndexed(2,2,1,3,0,0,&shortDraw);
  assert(a&&a.profile==0&&a.slot==0&&!probe.skinActive(a.profile));
  assert(b&&b.profile==1&&b.slot==1&&probe.skinActive(b.profile)&&!shortDraw);
  probe.skinRoutes[hs[2].value]={hs[2].value,6,1,{{0,3},{3,3}}};
  probe.setSkinReplacement(true,true,{"First","Second"});
  SkinHit conflict;probe.drawIndexed(1,3,1,0,0,0,&conflict);assert(!conflict);
 }
 {Tracker probe;probe.allForms=false;probe.probeOnly=true;probe.allSkins=true;
  const auto pc32=hs[5].value,pc16=hs[1].value;
  probe.skinRoutes[pc32]={pc32,6,0,{{0,3},{3,3}},true};
  probe.skinRoutes[pc16]={pc16,6,0,{{0,3},{3,3}},true};
  probe.setDrawHashes({pc32,pc16});
  probe.created(1,sizeof idx,0x40);probe.bound(1,1,0);probe.mapped(1,0,sizeof idx,idx);
  probe.created(2,sizeof wide,0x40);probe.bound(2,2,0);probe.mapped(2,0,sizeof wide,wide);
  probe.indexBound(1,0,1,0);probe.indexBound(1,0,2,1);probe.indexBound(2,0,3,1);
  SkinHit a,b,wrongWidth,wrongCount;
  probe.drawIndexed(1,3,1,3,0,0,&a);probe.drawIndexed(3,3,1,0,0,0,&b);
  probe.drawIndexed(2,3,1,0,0,0,&wrongWidth);probe.drawIndexed(1,2,1,3,0,0,&wrongCount);
  assert(a&&a.slot==1&&b&&b.slot==0&&!wrongWidth&&!wrongCount);
  auto draws=probe.takeDraws();
  assert(std::any_of(draws.begin(),draws.end(),[&](const auto& d){return d.hash==pc32&&d.buffer==1&&d.indexBits==16;}));
  assert(std::any_of(draws.begin(),draws.end(),[&](const auto& d){return d.hash==pc16&&d.buffer==2&&d.indexBits==32;}));
 }
 {Tracker probe;probe.allForms=false;probe.probeOnly=true;probe.allSkins=true;
  const auto pc=hs[2].value;probe.iniSkinRules[pc]={{0,2,3,3}};probe.setDrawHashes({pc});
  probe.created(1,sizeof idx,0x1);probe.bound(1,1,0);probe.mapped(1,0,sizeof idx,idx);
  probe.created(2,52,0x40);const Copy region{0,16,sizeof idx};probe.copied(1,2,&region,1);probe.bound(2,2,0);
  probe.indexBound(2,22,1,0);
  SkinHit hit;probe.drawIndexed(1,3,1,0,0,0,&hit);
  assert(hit&&hit.slot==2&&hit.first==3&&hit.count==3);
  SkinHit instanced;probe.drawIndexed(1,3,4,0,0,2,&instanced);
  assert(instanced&&instanced.slot==hit.slot&&instanced.first==hit.first);
  SkinHit narrow,shifted;
  probe.drawIndexed(1,2,1,0,0,0,&narrow);probe.drawIndexed(1,3,1,1,0,0,&shifted);
  assert(!narrow&&!shifted);
  probe.iniSkinRules[pc].push_back({1,0,3,-1});
  SkinHit ambiguous;probe.drawIndexed(1,3,1,0,0,0,&ambiguous);
  assert(!ambiguous&&probe.skinMisses[unsigned(SkinMiss::Ambiguous)]==1);
 }
 {Tracker gpu;gpu.allSkins=true;gpu.inspectResources=true;gpu.probeOnly=true;gpu.skinMods={"GPU"};gpu.setSkinReplacement(true,true,{"GPU"});
  const std::array<uint8_t,64> stagingBytes=[](){std::array<uint8_t,64> b{};for(unsigned i=0;i<b.size();i++)b[i]=uint8_t(i+19);return b;}();
  const auto hash=[&](size_t off,size_t n){return crc32c(0,stagingBytes.data()+off,n);};
  const auto texture=crc32c(hash(24,8),stagingBytes.data()+36,8);
  auto hex=[](uint32_t value){char s[9];std::snprintf(s,sizeof s,"%08x",value);return std::string(s);};
  const auto rules=resourceMatches("vb0:"+hex(hash(6,8))+",ps:"+hex(hash(52,8))+",tex0.0:"+hex(texture)+
    ",cb0.1:"+hex(hash(8,4))+",sb0.2.1:"+hex(hash(14,8))+",ib:"+hex(hash(0,6)));
  assert(rules&&rules->size()==6&&!resourceMatches("vb0:ffffffff,vb0:12345678")&&!resourceMatches("vb32:12345678")&&
   !resourceMatches("tex0.1:12345678,")&&!resourceMatches("sb2.9.1024:12345678"));
  gpu.resourceRules.push_back({{0,3,0,3},*rules});
  gpu.created(1,64,1);gpu.bound(1,11,0);gpu.mapped(11,0,64,stagingBytes.data());
  gpu.created(2,6,0x40);gpu.bound(2,12,0);gpu.created(3,8,0x80);gpu.bound(3,13,0);
  gpu.created(4,16,0x10);gpu.bound(4,11,0);gpu.created(5,8,0x20);gpu.bound(5,15,0);
  const Copy index{0,0,6},vertex{6,0,8},storage{14,0,8};
  gpu.copied(1,2,&index,1,7);gpu.copied(1,3,&vertex,1,7);gpu.copied(1,5,&storage,1,7);
  gpu.imageCreated(20,2,2,1,1,1,1,4,37);gpu.imageView(21,20,0,0);
  gpu.copiedImage(7,1,20,{24,3,0,0,2,2,true});
  gpu.shaderCreated(30,stagingBytes.data()+52,8);gpu.pipelineCreated(31,40,{{16,30}});gpu.pipelineCreated(32,40,{{32,30}});gpu.shaderDestroyed(30);
  gpu.descriptorLayout(41,{{1,0}},{{0,1},{1,1},{2,2}});gpu.descriptorAllocated(42,43,41);gpu.descriptorAllocated(44,43,41);gpu.descriptorLayoutDestroyed(41);
  gpu.descriptorWrite(42,0,0,{ResourceKind::Texture,21});gpu.descriptorWrite(42,1,0,{ResourceKind::Constant,4,4,4});
  gpu.descriptorWrite(42,2,1,{ResourceKind::Storage,5,0,8});
  const uint64_t sets[]={42};const uint32_t offset=4,wrong=0;
  auto bind=[&](uintptr_t c,uint32_t dynamicOffset){gpu.indexBound(2,0,c,0);gpu.bindVertex(c,0,3,0);gpu.bindPipeline(c,false,31);
   gpu.bindDescriptors(c,false,40,0,sets,1,&dynamicOffset,1);};
  auto matched=[&](uintptr_t c){SkinHit hit;gpu.drawIndexed(c,3,1,0,0,0,&hit);return hit;};
  bind(7,offset);bind(8,offset);assert(matched(7).slot==3&&!matched(8));
  auto identities=gpu.takeResourceSamples();assert(identities.size()==6);
  gpu.submitted(7);assert(matched(8).slot==3);
  gpu.perf.enabled=true;
  std::vector<ResourceMatch> observed;
  gpu.boundDrawResources(8,observed);
  assert(std::any_of(observed.begin(),observed.end(),[&](const auto& resource){
   return resource.slot.kind==ResourceKind::Texture&&resource.hash==texture;
  }));
  const auto bindings=observed.size();
  const auto misses=gpu.perf.counts[RenderPerf::DrawMiss].load();
  const auto hits=gpu.perf.counts[RenderPerf::DrawHit].load();
  gpu.bindDescriptors(8,false,40,0,sets,1,&offset,1);
  gpu.boundDrawResources(8,observed);assert(observed.size()==bindings);
  gpu.descriptorWrite(44,0,0,{ResourceKind::Texture,21});
  gpu.created(6,8,0x80);gpu.bound(6,16,0);
  gpu.copied(1,6,&vertex,1,9);gpu.submitted(9);
  gpu.boundDrawResources(8,observed);assert(observed.size()==bindings);
  assert(gpu.perf.counts[RenderPerf::DrawMiss]==misses&&gpu.perf.counts[RenderPerf::DrawHit]==hits+2);
  gpu.bindDescriptors(8,false,40,0,sets,1,&wrong,1);
  gpu.boundDrawResources(8,observed);
  assert(gpu.perf.counts[RenderPerf::DrawMiss]==misses+1);
  bind(8,offset);
  gpu.descriptorWrite(44,0,0,{ResourceKind::Texture,21});
  gpu.descriptorCopy(44,0,0,42,0,0,1);assert(matched(8).slot==3);
  gpu.descriptorCopy(99,1,0,42,1,0,1);assert(!matched(8)); // the earlier binding stays known
  assert(gpu.boundResource(8,{ResourceKind::Texture,0,0})==texture);
  gpu.descriptorWrite(42,1,0,{ResourceKind::Constant,4,4,4});
  gpu.imageCreated(22,2,2,1,1,1,1,4,37);gpu.imageView(23,22,0,0);
  const ImageCopy full{0,0,0,0,2,2,true},partial{0,0,0,0,1,1,false};
  gpu.copiedTexture(8,20,22,full,full);
  gpu.descriptorWrite(42,0,0,{ResourceKind::Texture,23});
  assert(matched(8).slot==3);
  gpu.copiedTexture(8,20,22,partial,partial);
  assert(!matched(8));
  gpu.descriptorWrite(42,0,0,{ResourceKind::Texture,21});
  gpu.bindDescriptors(8,false,40,0,sets,1,&wrong,1);assert(!matched(8));bind(8,offset);
  gpu.imageChanged(8,20,0,1,0,1);assert(!matched(8));
  gpu.beginCommands(8);bind(8,offset);assert(matched(8).slot==3); // discarded writes never reached the resource table
  gpu.boundDrawResources(8,observed);
  const auto changed=gpu.perf.counts[RenderPerf::DrawContent].load();
  gpu.updated(6,3,0,4,stagingBytes.data());gpu.submitted(6);
  gpu.boundDrawResources(8,observed);
  assert(gpu.perf.counts[RenderPerf::DrawContent]==changed+1);
  assert(std::any_of(observed.begin(),observed.end(),[&](const auto& resource){
   return resource.slot.kind==ResourceKind::Vertex&&resource.hash==hash(0,4);
  }));
  gpu.updated(9,3,0,4,stagingBytes.data());gpu.submitted(9);assert(!matched(8));
  gpu.copied(1,3,&vertex,1,10);gpu.submitted(10);assert(matched(8).slot==3);
  gpu.bindPipeline(8,true,32);gpu.bindDescriptors(8,true,40,0,sets,1,&offset,1);gpu.observeResources(8,true);
  auto dispatch=gpu.takeResourceSamples();assert(std::any_of(dispatch.begin(),dispatch.end(),[](auto& s){return s.compute&&s.identity.slot.kind==ResourceKind::Storage;}));
  gpu.imageDestroyed(20);gpu.imageCreated(20,2,2,1,1,1,1,4);gpu.imageView(21,20,0,0);
  gpu.copiedImage(0,1,20,{24,3,0,0,2,2,true});assert(!matched(8));
  gpu.descriptorWrite(42,0,0,{ResourceKind::Texture,21});assert(matched(8).slot==3);
  gpu.descriptorPoolReset(43);assert(!matched(8));
 }
 {Tracker mapped;std::array<uint8_t,80> vertices{};
  mapped.hotReload=true;mapped.perf.enabled=true;
  mapped.created(1,vertices.size(),1);mapped.bound(1,11,0);
  mapped.mapped(11,0,vertices.size(),vertices.data());
  const auto first=mapped.skinInput(1,1,vertices.size(),true);
  assert(first.generation&&first.hash&&mapped.skinInput(1,1,vertices.size(),true)==first);
  assert(mapped.perf.counts[RenderPerf::CrcCalls]==1&&mapped.perf.counts[RenderPerf::MappedEqual]==1);
  const auto shortRange=mapped.skinInput(1,1,40,true);
  assert(shortRange.bytes==40&&shortRange.hash==crc32c(0,vertices.data(),40));
  assert(mapped.perf.counts[RenderPerf::MappedCompareBytes]==vertices.size());
  vertices.back()=42;
  const auto changed=mapped.skinInput(1,1,vertices.size(),true);
  assert(changed.generation==first.generation&&changed.revision==first.revision&&changed.hash!=first.hash);
  assert(mapped.perf.counts[RenderPerf::CrcCalls]==3&&!mapped.skinInput(1,1,vertices.size(),false).hash);
  mapped.unmapped(11);assert(!mapped.skinInput(1,1,vertices.size(),true).hash);
  mapped.destroyed(1);mapped.created(1,vertices.size(),1);mapped.bound(1,11,0);
  mapped.mapped(11,0,vertices.size(),vertices.data());
  const auto recycled=mapped.skinInput(1,1,vertices.size(),true);
  assert(recycled.generation!=changed.generation&&recycled.hash==changed.hash);
  mapped.created(2,40,0x22);mapped.bound(2,11,40);
  const auto tail=mapped.skinInput(1,1,40,true,40);
  auto update=std::array<uint8_t,40>{};update.front()=7;
  mapped.updated(1,2,0,update.size(),update.data());
  assert(!mapped.skinInput(1,1,40,true,40).hash);
  assert(mapped.skinInput(1,1,40,true).hash==shortRange.hash);
  mapped.unmapped(11);
  std::copy(update.begin(),update.end(),vertices.begin()+40);
  mapped.mapped(11,0,vertices.size(),vertices.data());
  mapped.beginCommands(1);
  assert(mapped.skinInput(1,1,40,true,40).hash!=tail.hash);
 }
 {Tracker recorded;recorded.hotReload=true;
  constexpr uint64_t buffer=51,memory=61,source=52;
  constexpr uintptr_t first=70,second=71;
  recorded.created(buffer,24,0x12);
  recorded.allocatedDedicatedBuffer(memory,buffer);
  recorded.bound(buffer,memory,0);
  recorded.pipelineCreated(81,82,{});
  recorded.descriptorLayout(83,{{0,0}},{{0,1}});
  recorded.descriptorAllocated(84,85,83);
  recorded.descriptorWrite(84,0,0,{ResourceKind::Constant,buffer,4,12});
  const uint64_t sets[]{84};
  const uint32_t dynamic=4;
  recorded.bindPipeline(first,false,81);
  recorded.bindDescriptors(first,false,82,0,sets,1,&dynamic,1);
  const auto view=recorded.boundDrawDescriptor(first,{ResourceKind::Constant,0,0});
  assert(view&&view->offset==8&&view->size==12);
  std::array<float,4> input{1,2,3,4};
  recorded.updated(first,buffer,4,sizeof(input),input.data());
  input.fill(9);
  assert(!recorded.startEvidence("disabled"));
  recorded.inspectShaders=true;
  assert(recorded.startEvidence("before_health_change")&&!recorded.startEvidence("before_health_change"));
  EvidenceCall observation{};
  observation.command=first;observation.pipeline=81;
  assert(recorded.captureEvidence(observation,false)&&!recorded.captureEvidence(observation,false));
  assert(observation.window->label=="before_health_change"&&observation.bindings.size()==1);
  assert(observation.bindings[0].resource.offset==8&&observation.bindings[0].words.size()==3);
  assert(observation.bindings[0].words[0]==0x40000000u&&observation.bindings[0].words[2]==0x40800000u);
  assert(recorded.recordedBufferValue(first,*view,0)==2.f&&recorded.recordedBufferValue(first,*view,8)==4.f);
  assert(recorded.recordedBufferValue(first,*view,12)==0.f);
  const float fill=7.f;
  uint32_t word;std::memcpy(&word,&fill,sizeof(word));
  recorded.updated(first,buffer,12,4,nullptr,word);
  assert(recorded.recordedBufferValue(first,*view,0)==2.f&&recorded.recordedBufferValue(first,*view,4)==7.f);
  recorded.updated(second,buffer,16,4,nullptr,word);
  assert(recorded.recordedBufferValue(first,*view,8)==4.f);
  recorded.executeCommands(first,second);
  assert(recorded.recordedBufferValue(first,*view,8)==7.f);
  recorded.created(source,4,1);
  const Copy overwrite{0,8,4};
  recorded.copied(source,buffer,&overwrite,1,first);
  assert(!recorded.recordedBufferValue(first,*view,0)&&recorded.recordedBufferValue(first,*view,4)==7.f);
  assert(recorded.startEvidence("after_health_change")&&recorded.captureEvidence(observation,false));
  assert(observation.bindings.size()==1&&!observation.bindings[0].words[0]);
  recorded.submitted(first);
  assert(!recorded.recordedBufferValue(72,*view,4));
  recorded.beginCommands(first);
  assert(!recorded.recordedBufferValue(first,*view,4));
  recorded.updated(first,buffer,12,4,nullptr,word);
  recorded.freedMemory(memory);
  assert(!recorded.recordedBufferValue(first,*view,4));
  recorded.destroyed(buffer);
  recorded.created(buffer,24,0x12);
  recorded.allocatedDedicatedBuffer(memory,buffer);
  recorded.bound(buffer,memory,0);
  recorded.updated(first,buffer,12,4,nullptr,word);
  assert(!recorded.recordedBufferValue(first,*view,4));
 }
 {
  Tracker tracker;tracker.hotReload=true;tracker.perf.enabled=true;
  constexpr size_t bytes=349024;
  std::vector<uint8_t> input(bytes*2,42);
  tracker.created(100,2*bytes,0x80);tracker.bound(100,101,0);
  tracker.mapped(101,0,input.size(),input.data());
  tracker.bindVertex(12,0,100,0,bytes);tracker.bindVertex(12,1,100,bytes,bytes);
  const auto expected=crc32c(0,input.data(),bytes);
  for(unsigned i=0;i<6480;++i){assert(tracker.boundResource(12,{ResourceKind::Vertex,0,i&1})==expected);}
  assert(tracker.perf.counts[RenderPerf::CrcBytes].load()==2*bytes);
  assert(tracker.perf.counts[RenderPerf::MappedResourceEqual].load()==6478);
  input.back()=43;
  const auto changed=crc32c(0,input.data()+bytes,bytes);
  assert(tracker.boundResource(12,{ResourceKind::Vertex,0,1})==changed&&changed!=expected);
  assert(tracker.boundResource(12,{ResourceKind::Vertex,0,0})==expected);
  assert(tracker.perf.counts[RenderPerf::CrcCalls].load()==3);
  tracker.unmapped(101);tracker.mapped(101,0,input.size(),input.data());
  assert(tracker.boundResource(12,{ResourceKind::Vertex,0,1})==changed);
  assert(tracker.perf.counts[RenderPerf::CrcCalls].load()==4);
  tracker.destroyed(100);tracker.freedMemory(101);
  std::cout<<"Vulkan mapped resource CRC: PASS (6480 identical reads, two CRCs, byte change and remap revalidated)\n";
 }
 std::cout<<"Vulkan resource and draw tracking: PASS (PC IB aliases, all six Vulkan resource kinds, dynamic offsets, submissions, and lifetime)\n";}
