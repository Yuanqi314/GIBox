// Index-buffer hashes as 3DMigoto computes them (vk_capture.hpp) and the tracker that finds index bytes in mapped memory.
#include "vk_capture.hpp"
#include <cassert>
#include <array>
#include <cstdio>
#include <iostream>
using namespace ms::vkcap;
int main(){
 {
  RenderPerf perf;
  assert(!perf.sample(RenderPerf::DrawMatch));
  perf.configure(true,false);
  perf.duration(RenderPerf::DrawMatch,2000);perf.duration(RenderPerf::Upload,40000);
  perf.frames[80]=2;perf.frameNs=40000000;perf.previousPresent=1;
  const auto line=perf.report();
  assert(line.find("replacement=0 ")!=line.npos&&line.find("frame_avg_us=20000 ")!=line.npos);
  assert(line.find("draw_match_est_us_per_frame=64 ")!=line.npos&&line.find("upload_us_per_frame=20 ")!=line.npos);
  perf.count(RenderPerf::Uploads,3);perf.configure(true,false);
  assert(perf.counts[RenderPerf::Uploads]==3);
  perf.configure(true,true);
  assert(!perf.previousPresent&&!perf.counts[RenderPerf::Uploads]);
  perf.configure(false,true);perf.present();
  assert(!perf.previousPresent&&!perf.sample(RenderPerf::Unity));
 }
 {
  Tracker t;t.enabled=t.hotReload=t.observeVertexInputs=true;
  for(unsigned i=1;i<=4;i++){t.created(i,512,0xa3);t.bound(i,i+10,0);}
  const auto pos=*t.skinBufferView(1,16,120,32),blend=*t.skinBufferView(2,32,96,32);
  const auto out=*t.skinBufferView(3,64,120,32),other=*t.skinBufferView(3,256,120,32);
  std::array<uint8_t,120> positions{1};
  std::array<uint8_t,96> weights{2};
  const auto record=[&](unsigned cb,unsigned buffer,unsigned offset,unsigned size=120){
   t.bindVertex(cb,0,buffer,offset,size);
   VertexObservation check{};check.draw={false,3,1,0,0,0};
   t.recordVertexCheck(cb,check,true);
  };
  const auto submit=[&](unsigned cb,unsigned q=5){
   std::vector<VertexObservation> result;t.submitted(cb,q,&result);return result;
  };
  record(20,3,64);
  t.updated(10,1,16,120,positions.data());t.updated(10,2,32,96,weights.data());
  t.skinOutput(10,pos,blend,out);t.skinOutput(10,pos,blend,other);
  assert(submit(20).empty()); // Recorded producer alone is not enough.
  submit(10);assert(submit(20,6).empty());
  auto observed=submit(20);assert(observed.size()==1&&observed.front().origin);
  const auto hashes=observed.front().origin->raw;
  assert(hashes[0]==crc32c(0,positions.data(),120)&&hashes[1]==crc32c(0,weights.data(),96));
  record(21,3,64,119);record(21,3,68);assert(submit(21).empty());
  const Copy full{64,32,120},part{64,256,116};
  t.copied(3,4,&full,1,22);t.copied(3,4,&part,1,22);
  record(22,4,32);record(22,4,256);t.executeCommands(23,22);
  observed=submit(23);assert(observed.size()==1&&observed[0].origin->raw==hashes);
  record(24,3,64);t.updated(24,3,100,4,nullptr);record(24,3,64);record(24,3,256);
  observed=submit(24);assert(observed.size()==2&&observed.back().origin->offset==256);
  assert(submit(20).empty());
  t.created(5,512,0x22);t.bound(5,13,0);t.updated(25,5,256,4,nullptr);
  record(25,3,256);assert(submit(25).empty());
  t.skinOutput(26,pos,blend,out);record(26,3,64);t.beginCommands(26);
  assert(submit(26).empty()&&submit(20).empty());
  t.destroyed(3);t.created(3,512,0xa3);t.bound(3,13,0);
  t.skinOutput(27,pos,blend,*t.skinBufferView(3,64,120,32));
  record(27,3,64);assert(submit(27).size()==1&&submit(20).empty());
 }
 {
  std::array<unsigned,160> saved{};
  for(unsigned i=0;i<1152;++i)saved.at(PublicAudit::windowSlot(i))=i;
  for(unsigned i=1152-135;i<1152;++i)assert(saved.at(PublicAudit::windowSlot(i))==i);
  for(unsigned i=576+17;i<1152;i+=18)assert(saved.at(PublicAudit::windowSlot(i))==i);
 }
 {Tracker capture;capture.enabled=true;capture.hotReload=true;capture.allSkins=true;capture.skinnedModel=true;
  std::array<uint8_t,64> bytes{};
  capture.created(1,128,33);capture.bound(1,11,128);
  const auto output=capture.skinBufferView(1,32,64,32);
  assert(output&&!capture.skinHostMapped(*output));
  // An adjacent allocation and the prefix of the same buffer are CPU mapped.
  capture.mapped(11,96,64,bytes.data());
  assert(!capture.skinHostMapped(*output));
  capture.unmapped(11);
  capture.mapped(11,159,1,bytes.data());
  assert(!capture.skinHostMapped(*output));
  capture.unmapped(11);
  capture.mapped(11,223,1,bytes.data());
  assert(capture.skinHostMapped(*output));
  capture.unmapped(11);
  assert(capture.skinHostMapped(*output)); // an unmap does not prove the old pose is valid
  capture.freedMemory(11);
  assert(capture.skinHostMapped(*output));
  capture.created(1,128,33);capture.bound(1,11,128);
  const auto reused=capture.skinBufferView(1,32,64,32);
  assert(reused&&capture.skinHostMapped(*output)&&!capture.skinHostMapped(*reused));
  capture.mapped(11,160,~0ull,bytes.data());
  assert(capture.skinHostMapped(*reused));
 }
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
 // Renderer-only matching must survive rule publication without retaining a
 // diagnostic copy. Rebinding the same bytes as 32-bit cannot use a widened IB.
 {Tracker live;live.hotReload=true;live.configureHashMode(Mode::Match,false);
  assert(live.probeOnly&&!live.inspectResources&&!live.allForms);
  live.setDrawHashes({hs[1].value});
  live.created(19,sizeof idx,0x40);live.bound(19,19,0);live.mapped(19,0,sizeof idx,idx);
  auto draw=[&](int type){
   std::vector<IndexIdentity> hits;
   live.indexBound(19,0,1,type);live.drawIndexed(1,3,1,0,0,0,nullptr,&hits);
   return hits;
  };
  auto hits=draw(0);assert(hits.size()==1&&hits.front().hash==hs[1].value&&live.take().empty());
  assert(live.takeDraws().size()==1);
  live.setDrawHashes({});assert(draw(0).empty());
  live.setDrawHashes({hs[5].value});assert(draw(1).empty());
  hits=draw(0);assert(hits.size()==1&&hits.front().hash==hs[5].value&&live.stats().uploads==1);
  live.destroyed(19);assert(draw(0).empty());
 }
 for(auto mode:{Mode::Off,Mode::Collect,Mode::Full}){
  Tracker live;live.hotReload=true;live.configureHashMode(mode,false);live.setDrawHashes({hs[2].value});
  live.created(19,sizeof idx,0x40);live.bound(19,19,0);live.mapped(19,0,sizeof idx,idx);
  live.indexBound(19,0,1,0);std::vector<IndexIdentity> hits;
  live.drawIndexed(1,3,1,0,0,0,nullptr,&hits);
  assert(hits.size()==1&&hits.front().hash==hs[2].value);
  const auto blobs=live.take();
  assert(live.allForms==(mode==Mode::Full)&&live.inspectResources==(mode>=Mode::Collect));
  assert(live.takeDraws().empty()==(mode==Mode::Off));
  if(mode==Mode::Off)assert(blobs.empty());
  else assert(blobs.size()==1&&blobs[0].max16==3&&blobs[0].hashes.size()==hs.size());
 }
 {Tracker trace;trace.hotReload=true;trace.inspectResources=true;trace.allForms=true;
  trace.created(19,sizeof idx,0x40);trace.bound(19,19,0);trace.mapped(19,0,sizeof idx,idx);
  auto draw=[&](uintptr_t cb){trace.indexBound(19,0,cb,0);trace.drawIndexed(cb,3,1,3,0,0);};
  draw(1);trace.submitted(1,5);assert(trace.lodWindow(true,true,{{6,3,3}}).empty());
  draw(2);draw(2);trace.drawIndexed(2,3,1,0,0,0);
  assert(trace.lodWindow(false).empty()); // recording alone is not a submitted sample
  trace.executeCommands(3,2);trace.submitted(3,5);
  auto rows=trace.lodWindow(false);assert(rows.size()==1&&!rows.front().ruleHash);
  const auto& row=rows.front();assert(row.raw==hs[0].value&&row.total==6&&row.draw.relativeFirst==3&&row.draw.indexBits==16);
  trace.submitted(3,5);assert(trace.lodWindow(false).size()==1);
  trace.beginCommands(3);trace.submitted(3,5);assert(trace.lodWindow(false).empty());
  trace.lodWindow(true,true,{{6,0,3}});trace.submitted(2,5);assert(trace.lodWindow(false).empty());
  trace.allSkins=true;trace.iniSkinRules[hs[2].value]={{0,1,3,3}};trace.setDrawHashes({hs[2].value});
  trace.indexBound(19,0,4,0);SkinHit hit;trace.drawIndexed(4,3,1,3,0,0,&hit);trace.submitted(4,5);
  rows=trace.lodWindow(false);assert(rows.size()==1&&rows.front().ruleHash==hs[2].value);
  trace.destroyed(19);trace.created(19,sizeof idx,0x40);trace.bound(19,19,0);
  trace.submitted(4,5);assert(trace.lodWindow(false).empty());
  trace.allForms=false;trace.lodWindow(true,true,{{6,3,3}});draw(5);trace.submitted(5,5);
  assert(trace.lodWindow(false).empty());
 }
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
  {
   // Same atlas, different sprite, nonzero binding and attribute offsets.
   const auto sprite=track.sampledObservation(10,tex,{},{});
   assert(sprite);
   const AtlasRegion region{{pc,37,4,4,1},{{0,0,2,2},{2,2,2,2}}};
   float vb[]={0,0,0,0,0, .1f,.1f,0, .4f,.1f,0, .1f,.4f};
   uint16_t ib[]={0,7,0,1,2};
   track.created(91,sizeof vb,0x80);track.bound(91,92,0);track.allocatedCoherent(92);
   track.mapped(92,0,sizeof vb,vb);track.bindVertex(10,2,91,4);
   track.created(93,sizeof ib,0x40);track.bound(93,94,0);track.allocatedCoherent(94);
   track.mapped(94,0,sizeof ib,ib);track.indexBound(93,2,10,0);
   RenderDraw d{true,3,1,1,0,1};
   const auto mesh=track.observeAtlas(10,d,{2,4,12});
   assert(mesh);
   const auto check=[&]{return !track.atlasMismatch(10,*sprite,*mesh,region);};
   assert(check());
   vb[5]=vb[6]=.8f;assert(!check()); // triangle straddles two valid sprites
   vb[5]=.1f;vb[6]=NAN;assert(!check());
   vb[6]=.4f;assert(!check());vb[6]=.1f;
   ib[3]=3;assert(!check());ib[3]=1;assert(check());
   track.unmapped(92);assert(!check());track.mapped(92,0,sizeof vb,vb);assert(check());
   track.created(95,4,0x80);track.bound(95,92,24);assert(!check());
   track.destroyed(95);assert(check());
   track.destroyed(91);track.created(91,sizeof vb,0x80);track.bound(91,92,0);assert(!check());
   track.destroyed(91);track.destroyed(93);track.unmapped(92);track.unmapped(94);
  }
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
  track.takeImageSamples();
  track.created(90,128,3);track.allocatedDedicatedBuffer(91,90);track.bound(90,91,0);
  track.updated(10,90,0,data.size(),data.data());
  track.copiedImage(10,90,12,{32,4,0,1,4,4,true});
  assert(track.boundResource(10,tex)==crc32c(0,data.data()+32,64));
  track.updated(10,90,40,4,data.data());
  track.copiedImage(10,90,12,{32,4,0,1,4,4,true});
  assert(!track.boundResource(10,tex));
  const auto report=track.takeImageSamples();
  assert(!report.empty()&&report.front().find("prior_write=1")!=std::string::npos);
  for(unsigned i=0;i<24;i++){
   track.imageView(100+i,12,0,1);track.descriptorWrite(8,0,1,{ResourceKind::Texture,100+i});
   track.boundObservationResources(10,index,hits);
  }
  const auto burst=track.takeImageSamples();
  assert(burst.size()==17&&burst.front().find("samples_dropped=8")!=std::string::npos);
  assert(track.takeImageSamples().empty());
  // Unknown snapshots must not acquire another CB's unsubmitted contents.
  track.imageCreated(20,4,4,1,1,1,1,4,37,2,1,1,7);
  track.imageView(21,20,0,0);track.descriptorWrite(8,0,1,{ResourceKind::Texture,21});
  const auto status=[&](const char* reason){
   track.boundObservationResources(10,index,hits);
   auto samples=track.takeImageSamples();
   assert(std::any_of(samples.begin(),samples.end(),[&](const auto& row){
    return row.find(std::string("status=")+reason)!=std::string::npos;
   }));
  };
  const ImageCopy full{0,0,0,0,4,4,true};
  track.copiedImage(14,1,20,full);
  status("recorded_other_cb");assert(!track.boundResource(10,tex));
  track.submitted(14);status("raw_only");
  track.imageChanged(10,20,0,1,0,1);status("gpu_write");
  track.copiedImage(10,1,20,left);status("incomplete_tiles");
  track.copiedTexture(10,999,20,full,full);status("unknown_image_copy");
  track.copiedImage(10,999,20,full);status("no_source");
  track.imageDestroyed(20);track.imageCreated(20,4,4,1,1,1,1,4,37,2,1,1,7);
  track.boundObservationResources(10,index,hits);assert(hits.empty());
  assert(track.takeImageSamples().front().find("stale_image=1")!=std::string::npos);
  track.imageView(21,20,0,0,false);track.descriptorWrite(8,0,1,{ResourceKind::Texture,21});
  status("unsupported_view");
  track.imageView(21,20,0,0);track.descriptorWrite(8,0,1,{ResourceKind::Texture,21});
  status("no_tracked_upload");
  track.imageCreated(22,4,4,1,1,0,0,0,37,2,1,1,12);
  track.imageView(23,22,0,0);track.descriptorWrite(8,0,1,{ResourceKind::Texture,23});
  status("writable_usage");
 }
 // Staging copy: the source bytes read when the copy is recorded; one region beyond the source is not read.
 // A scene load can record thousands of image uploads in one CB. It must
 // neither exhaust the buffer journal nor erase unrelated submitted images.
 {
  Tracker tr;tr.inspectResources=true;tr.hotReload=true;
  std::array<uint8_t,128> bytes{};bytes[64]=7;
  const auto a=crc32c(0,bytes.data(),64),b=crc32c(0,bytes.data()+64,64);
  tr.created(1,128,1);tr.bound(1,2,0);tr.mapped(2,0,128,bytes.data());
  const ImageCopy first{0,0,0,0,4,4,true},last{64,0,0,0,4,4,true};
  const uint64_t set=4;
  tr.pipelineCreated(5,6,{});tr.descriptorLayout(7,{},{{0,1}});tr.descriptorAllocated(set,8,7);
  const auto read=[&](uintptr_t cb,uint64_t image){
   tr.imageView(20,image,0,0);tr.descriptorWrite(set,0,0,{ResourceKind::Texture,20});
   tr.bindPipeline(cb,false,5);tr.bindDescriptors(cb,false,6,0,&set,1,nullptr,0);
   return tr.boundResource(cb,{ResourceKind::Texture,0,0});
  };
  const auto create=[&](uint64_t image){tr.imageCreated(image,4,4,1,1,1,1,4,37);};
  create(21);tr.copiedImage(0,1,21,first);
  for(unsigned i=0;i<4096;++i){create(100+i);tr.copiedImage(11,1,100+i,first);}
  assert(read(11,4195)==a&&!read(12,4195));
  for(unsigned i=0;i<30000;++i)tr.copiedImage(11,1,3000,i%2?last:first);
  tr.executeCommands(12,11);tr.beginCommands(11);
  assert(read(12,100)==a&&read(12,3000)==b&&!read(13,3000));
  tr.submitted(12);
  assert(read(13,100)==a&&read(13,3000)==b&&read(13,4195)==a&&read(13,21)==a);
  const auto summary=tr.takeImageSamples();
  assert(!summary.empty()&&summary.front().find("unreadable=0")!=std::string::npos&&
         summary.front().find("image_journal_lost=0")!=std::string::npos);
  // Compaction of the original must not change an earlier image copy.
  tr.copiedImage(14,1,100,last);
  tr.copiedTexture(14,100,101,first,first);
  tr.copiedImage(14,1,100,first);
  tr.submitted(14);assert(read(13,100)==a&&read(13,101)==b);
  tr.imageDestroyed(101);create(101);tr.submitted(14);assert(!read(13,101));
  // Even a buffer overflow must invalidate the dependent upload without
  // losing a previously confirmed independent texture.
  tr.created(9,4,3);
  for(unsigned i=0;i<2200;++i)tr.updated(15,9,0,4,bytes.data());
  tr.copiedImage(15,1,100,last);tr.submitted(15);
  assert(!read(13,100)&&read(13,21)==a);
  // Force the separate image budget to overflow. Never retain a stale
  // destination digest or publish an unsubmitted change to the queue.
  tr.takeImageSamples();
  for(unsigned i=0;i<33000;++i){create(5000+i);tr.copiedImage(16,1,5000+i,first);}
  tr.copiedImage(16,1,3000,first);
  assert(read(13,3000)==b&&!read(16,3000));
  tr.executeCommands(17,16);tr.submitted(17);
  assert(!read(13,3000)&&read(13,21)==a&&read(13,5000)==a);
  const auto overflow=tr.takeImageSamples();
  assert(!overflow.empty()&&overflow.front().find("image_journal_lost=0")==std::string::npos);
  tr.beginCommands(17);tr.copiedImage(17,1,3000,first);tr.submitted(17);
  assert(read(13,3000)==a);
  std::cout<<"Vulkan image journal: PASS (4096 destinations, 30000 overwrites, secondary, copy, overflow and recovery)\n";
 }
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
  auto reflect=[&](std::vector<std::string> names,bool array=false,bool secondEntry=false,bool split=false){
   shader={0x07230203u,0x10000,0,64,0,(5u<<16)|15u,4,1,0x6e69616d,0};
   if(secondEntry)shader.insert(shader.end(),{(5u<<16)|15u,4,2,0x6e69616d,0});
   for(uint32_t i=0;i<names.size();++i)texture(names[i].c_str(),10+i,split&&i==1,i);
   shader.insert(shader.end(),{(9u<<16)|25u,3,2,1,0,uint32_t(array),0,1,0,(3u<<16)|27u,4,3,(4u<<16)|32u,5,0,4});
   for(uint32_t i=0;i<names.size();++i)shader.insert(shader.end(),{(4u<<16)|59u,5,10+i,0});
   return slots();
  };
  std::vector<std::string> lnd{"_LightMapTex","_BumpMap","_MainTex","_PackedShadowRampTex","_NormalTex"};
  auto result=reflect(lnd);
  assert(result.order==30&&result[2]&&result[2]->binding==1&&!result[3]);
  assert(!reflect(lnd,true).order&&!reflect(lnd,false,true).order&&!reflect(lnd,false,false,true).order);
  assert(reflect({"_MainTex","_LightMapTex"}).order==9);
  assert(reflect({"_MainTex"}).order==1&&reflect({"_MainTex","_BumpMap"}).order==13);
  auto sparse=reflect({"_LightMapTex","_MainTex","shadow","noise","detail","ramp","_NormalPackageMap"});
  assert(sparse.order==(6u|(3u<<12))&&sparse.requiredImages()==0x43);
  // Reproduce both captured four-tap UV layouts with only the normal
  // descriptor's OpName missing. The binding is independent of the layout.
  auto anonymous=[&](unsigned binding,bool alternate,bool otherName=false,bool duplicate=false){
   reflect({"_LightMapTex","_MainTex"});
   const auto declarations=shader;
   shader.resize(10);
   if(otherName)texture("_OtherMask",12,0,binding);
   shader.insert(shader.end(),declarations.begin()+10,declarations.end());
   auto descriptor=[&](unsigned id,unsigned slot){
    if(!otherName)shader.insert(shader.end(),{(4u<<16)|71u,id,34,0,(4u<<16)|71u,id,33,slot});
    shader.insert(shader.end(),{(4u<<16)|59u,5,id,0});
   };
   descriptor(12,binding);
   if(duplicate)descriptor(13,binding+1);
   shader.insert(shader.end(),{(5u<<16)|54u,2,1,0,3});
   auto taps=[&](unsigned id,unsigned base){
    for(unsigned i=0;i<4;i++){
     const unsigned x=i<2?0:i==2?(alternate?0:2):(alternate?3:1);
     const unsigned y=i<2?1:i==2?(alternate?2:0):(alternate?1:3);
     const unsigned v=base+5*i;
     shader.insert(shader.end(),{(4u<<16)|61u,4,v,id,(4u<<16)|61u,6,v+1,i<2?14u:15u,
       (7u<<16)|79u,7,v+2,v+1,v+1,x,y,(5u<<16)|87u,6,v+3,v,v+2,
       ((i?8u:7u)<<16)|79u,i?8u:7u,v+4,v+3,v+3,0,i?1u:2u});
     if(i)shader.push_back(2);
    }
   };
   taps(12,20);
   if(duplicate)taps(13,40);
   shader.push_back((1u<<16)|56u);
   return slots();
  };
  for(unsigned binding:{4u,6u,7u,9u})for(bool alternate:{false,true}){
   auto inferred=anonymous(binding,alternate);
   assert(inferred.inferredNormal&&inferred.order==(6u|(3u<<(binding*2))));
   assert(inferred.named(2)&&inferred.named(2)->binding==binding);
   inferred.invalidateRoute();assert(!inferred.named(2)&&!inferred.order&&inferred[0]);
   shader[shader.size()-2]=3; // wrong final colour swizzle
   assert(!slots()[2]&&slots().order==6);
   shader.resize(shader.size()-9); // truncated last tap
   assert(!slots()[2]);
  }
  assert(!anonymous(7,false,true)[2]);
  assert(!anonymous(6,true,false,true)[2]);
  assert(!anonymous(1,false)[2]);
  assert(!reflect({"_MainTex","_BumpMap","_NormalPackageMap"}).order);
  auto outline=reflect({"_MainTex","_NyxStateOutlineNoise","_NyxStateOutlineColorRamp"});
  assert(outline.named(3)&&outline.named(3)->binding==2&&!outline.named(4)&&!outline[3]);
  auto surface=reflect({"_LightMapTex","_BumpMap","_MainTex","_NyxStateOutlineNoise","_NyxStateOutlineColorRamp","_TempNyxStatePaintMaskTex"});
  assert(surface.order==30&&!surface.named(3)&&surface.named(4)&&surface.named(4)->binding==5);
  assert(!reflect({"_MainTex","_NyxStateOutlineColorRamp"}).named(3));
  assert(!reflect({"_MainTex","_LightMapTex","_TempNyxStatePaintMaskTex"}).named(4));
  surface.invalidateRoute();assert(!surface.order&&!surface.named(4)&&surface[0]);
  assert(!reflect({"_MainTex","_LightMapTex","_LightMap"}).order);
  assert(!reflect({"_MainTex","_LightMapTex","_NormalTex","_BumpMap"}).order);
  assert(!reflect({"_MainTex","_LightMapTex","_BumpMap","_NormalMap"}).order);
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
  probe.iniSkinRules[pc].resize(1);
  probe.iniSkinRules[pc][0].excludedFirst=std::make_shared<const std::set<uint32_t>>(std::set<uint32_t>{3});
  probe.skinMods={"Synthetic"};probe.setSkinReplacement(true,true,{"Synthetic"});
  probe.indexBound(2,16,1,0);
  SkinHit hidden,normal,foreign,inactive;
  probe.drawIndexed(1,3,1,0,0,0,&hidden);
  probe.drawIndexed(1,3,1,3,0,0,&normal);
  probe.drawIndexed(1,3,2,0,0,0,&foreign);
  assert(hidden&&hidden.skipRemainder&&normal&&!normal.skipRemainder&&!foreign);
  probe.setSkinReplacement(true,true,{});
  probe.drawIndexed(1,3,1,0,0,0,&inactive);
  assert(!inactive);
  probe.setSkinReplacement(true,true,{"Synthetic"});
  auto& rule=probe.iniSkinRules[pc][0];
  rule.excludedFirst.reset();
  rule.unpackedFirst=std::make_shared<const std::set<uint32_t>>(std::set<uint32_t>{0});
  SkinHit missing,packed,multi;
  probe.drawIndexed(1,3,1,0,0,0,&missing);
  probe.drawIndexed(1,3,1,3,0,0,&packed);
  probe.drawIndexed(1,3,2,0,0,0,&multi);
  assert(missing&&missing.emptySegmentOnly&&!missing.skipRemainder&&missing.first==0&&missing.iniHash==pc);
  assert(packed&&!packed.emptySegmentOnly&&packed.first==3&&!multi);
  probe.setSkinReplacement(true,true,{});
  probe.drawIndexed(1,3,1,0,0,0,&inactive);
  assert(!inactive);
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
  // Changing a dynamic offset does not change public texture matches.
  // A full resource request must still see the newly selected constant.
  const std::set<uint32_t> watched{texture};
  for(unsigned i=0;i<1000;++i){
   gpu.bindDescriptors(8,false,40,0,sets,1,i%2?&wrong:&offset,1);
   gpu.boundObservationResources(8,watched,observed);
   assert(observed.size()==1&&observed.front().hash==texture);
  }
  assert(gpu.perf.counts[RenderPerf::DrawMiss]==misses&&gpu.perf.counts[RenderPerf::DrawHit]==hits+1002);
  gpu.boundDrawResources(8,observed);
  assert(gpu.perf.counts[RenderPerf::DrawMiss]==misses+1);
  assert(!matched(8));
  gpu.bindVertex(8,31,3,0);
  gpu.boundObservationResources(8,watched,observed);
  assert(observed.size()==1);
  gpu.boundDrawResources(8,observed);
  assert(std::any_of(observed.begin(),observed.end(),[&](const auto& r){
   return r.slot.kind==ResourceKind::Vertex&&r.slot.binding==31&&r.hash==hash(6,8);
  }));
  gpu.bindVertex(8,31,0,0);
  gpu.updated(81,4,4,4,stagingBytes.data()+4);
  gpu.updated(81,4,8,4,stagingBytes.data()+8);
  for(auto value:{offset,wrong}){
   bind(81,value);
   gpu.boundObservationResources(81,watched,observed);
   assert(observed.size()==1&&observed.front().hash==texture);
   gpu.boundDrawResources(81,observed);
   assert(std::any_of(observed.begin(),observed.end(),[&](const auto& r){
    return r.slot.kind==ResourceKind::Constant&&r.hash==hash(4+value,4);
   }));
  }
  gpu.beginCommands(81);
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
 {Tracker matched;matched.hotReload=true;matched.inspectShaders=true;
  const uint32_t values[]={7,11,13,17};
  matched.created(31,sizeof values,0x12);matched.allocatedDedicatedBuffer(32,31);matched.bound(31,32,0);
  matched.descriptorLayout(33,{},{{0,1}});matched.descriptorAllocated(34,35,33);
  matched.pipelineCreated(36,37,{});
  const uint64_t set=34;
  matched.descriptorWrite(set,0,0,{ResourceKind::Constant,31,4,8});
  matched.bindPipeline(40,false,36);matched.bindDescriptors(40,false,37,0,&set,1,nullptr,0);
  matched.updated(40,31,0,sizeof values,values);
  EvidenceCall call{};call.kind=EvidenceCall::DrawIndexed;call.command=40;call.pipeline=36;call.arguments={9,1,3};
  matched.noteShaderDraw({},call);
  matched.updated(40,31,4,8,nullptr);
  matched.noteShaderDraw({},call);
  call.pipeline=38;matched.noteShaderDraw({},call);
  const auto samples=matched.takeShaderDraws();
  assert(samples.size()==3&&samples[0].evidence&&samples[1].evidence&&!samples[2].evidence);
  const auto& first=*samples[0].evidence;
  assert(first.window->label=="matched-draw"&&first.arguments[2]==3&&first.bindings.size()==1);
  const auto& source=first.bindings.front();
  assert(source.set==34&&source.words.size()==2&&source.words[0]==11&&source.words[1]==13);
  assert(samples[1].evidence->bindings.front().words.empty());
 }
 {Tracker matched;matched.hotReload=true;matched.inspectShaders=true;
  std::array<uint32_t,512> data{};
  matched.created(31,sizeof data,0x10);matched.bound(31,32,0);
  matched.allocatedCoherent(32);matched.mapped(32,0,sizeof data,data.data());
  matched.descriptorLayout(33,{{0,0}},{{0,1}});matched.descriptorAllocated(34,35,33);
  matched.pipelineCreated(36,37,{});
  matched.descriptorWrite(34,0,0,{ResourceKind::Constant,31,0,1536});
  const uint64_t set=34;const uint32_t offset=256;
  const auto sample=[&](uintptr_t command){
   matched.bindPipeline(command,false,36);
   matched.bindDescriptors(command,false,37,0,&set,1,&offset,1);
   EvidenceCall call{};call.command=command;call.pipeline=36;
   matched.noteShaderDraw({},call);
   return *matched.takeShaderDraws().front().evidence;
  };
  auto first=sample(40);auto block=first.bindings.at(0).uniform;
  assert(block&&block->words.size()==384&&!first.recording->submitUs.load());
  data[64+300]=99;
  matched.executeCommands(41,40);matched.submitted(41,4);
  assert(first.recording->submitUs.load()&&std::string_view(block->source)=="coherent-submit"&&block->words[300]==99);
  data[64+300]=0;matched.submitted(41,4);assert(block->words[300]==99);
  auto reset=sample(42);matched.beginCommands(42);matched.submitted(42,4);
  assert(!reset.recording->submitUs.load());
  auto stale=sample(43);matched.unmapped(32);matched.submitted(43,4);
  assert(std::string_view(stale.bindings.at(0).uniform->source)=="unmapped");
 }
 {Tracker audit;audit.hotReload=true;audit.publicAudit.enabled=true;audit.inspectShaders=true;
  uint32_t data[]={0,1,2,3};
  audit.created(31,sizeof data,0x10);audit.bound(31,32,0);
  audit.allocatedCoherent(32);audit.mapped(32,0,sizeof data,data);
  audit.descriptorLayout(33,{},{{0,1}});audit.descriptorAllocated(34,35,33);
  audit.pipelineCreated(36,37,{});
  const uint64_t set=34;
  auto capture=[&](uintptr_t cmd){
   audit.publicWindow(cmd);
   audit.descriptorWrite(set,0,0,{ResourceKind::Constant,31,0,8});
   audit.bindPipeline(cmd,false,36);audit.bindDescriptors(cmd,false,37,0,&set,1,nullptr,0);
   EvidenceCall call{};call.command=cmd;call.pipeline=36;
   assert(audit.captureEvidence(call,false)&&call.bindings.size()==1);
   auto item=call.bindings.front().uniform;
   assert(item&&std::string_view(item->source)=="unsubmitted");return item;
  };
  auto changed=capture(40);
  audit.descriptorWrite(set,0,0,{ResourceKind::Constant,31,8,8});audit.submitted(40);
  assert(std::string_view(changed->source)=="binding-changed");
  auto missing=capture(41);audit.unmapped(32);audit.submitted(41);
  assert(std::string_view(missing->source)=="unmapped");
  auto recycled=capture(42);audit.destroyed(31);audit.created(31,sizeof data,0x10);
  audit.bound(31,32,0);audit.mapped(32,0,sizeof data,data);audit.submitted(42);
  assert(std::string_view(recycled->source)=="binding-changed");
  // A saturated scene must not lose consecutive bars sharing an atlas,
  // pipeline and descriptors, even if only the dynamic UBO offset changes.
  audit.publicWindow(43);
  audit.descriptorLayout(38,{{0,0}},{{0,1}});audit.descriptorAllocated(39,35,38);
  audit.descriptorWrite(39,0,0,{ResourceKind::Constant,31,0,8});
  const uint64_t bars=39;
  audit.bindPipeline(43,false,36);
  EvidenceCall bar{};bar.command=43;bar.pipeline=36;
  audit.created(48,1024,0x10);audit.bound(48,49,0);
  audit.descriptorWrite(set,0,0,{ResourceKind::Constant,48,0,1024});
  auto saturate=[&](uintptr_t cmd,bool fill){
   audit.bindPipeline(cmd,false,36);audit.bindDescriptors(cmd,false,37,0,&set,1,nullptr,0);
   EvidenceCall scene{};scene.command=cmd;scene.pipeline=36;
   for(unsigned i=0;i<16;++i){
    scene.arguments[2]=i;
    assert(audit.captureEvidence(scene,false,nullptr,fill)&&scene.bindings.front().uniform);
   }
  };
  saturate(45,false);
  std::vector<std::shared_ptr<EvidenceUniform>> values;
  for(unsigned i=0;i<40;++i){
   const uint32_t offset=(i/2)%2*8;
   audit.bindDescriptors(43,false,37,0,&bars,1,&offset,1);
   assert(audit.captureEvidence(bar,false,nullptr,true)&&bar.windowCall==i+17);
   assert(bar.bindings.size()==1&&bar.bindings.front().uniform);
   values.push_back(bar.bindings.front().uniform);
  }
  assert(!audit.captureEvidence(bar,false,nullptr,true));
  // A water-mode load must survive ordinary uniform saturation. A short
  // descriptor cannot supply the field. Dynamic offsets count exactly once.
  EvidenceField mode{{ResourceKind::Constant,0,0},8};
  assert(!audit.captureEvidence(bar,false,nullptr,false,&mode)&&!bar.waterMode);
  mode.byte=4;
  assert(audit.captureEvidence(bar,false,nullptr,false,&mode)&&bar.waterMode);
  assert(bar.bindings.size()==1&&bar.bindings.front().uniform);
  const auto field=bar.bindings.front().uniform;
  assert(!audit.captureEvidence(bar,false,nullptr,false,&mode)&&!bar.waterMode);
  audit.submitted(43);
  assert(std::string_view(field->source)=="coherent-submit"&&field->words.at(1)==data[3]);
  for(unsigned i=0;i<values.size();++i){
   assert(std::string_view(values[i]->source)=="coherent-submit");
   assert(values[i]->words[0]==data[(i/2)%2*2]);
  }
  audit.publicWindow(44);
  saturate(46,true);
  audit.bindPipeline(44,false,36);
  const uint32_t zero=0;
  audit.bindDescriptors(44,false,37,0,&bars,1,&zero,1);
  bar.command=44;
  assert(audit.captureEvidence(bar,false,nullptr,true)&&!bar.bindings.front().uniform);
  assert(audit.captureEvidence(bar,false)&&bar.bindings.front().uniform);
  // A large scene UBO should contribute only the verified scalar, read on
  // submission at the declared offset, even outside the normal prefix.
  std::array<uint32_t,512> scene{};
  audit.created(50,sizeof scene,0x10);audit.bound(50,51,0);
  audit.allocatedCoherent(51);audit.mapped(51,0,sizeof scene,scene.data());
  audit.descriptorWrite(bars,0,0,{ResourceKind::Constant,50,0,sizeof scene});
  audit.publicWindow(45);
  mode.byte=1300;
  assert(audit.captureEvidence(bar,false,nullptr,false,&mode)&&bar.waterMode);
  const auto scalar=bar.bindings.front().uniform;
  assert(scalar&&scalar->id.relative==mode.byte&&scalar->words.size()==1);
  scene[325]=0x3f800000u;
  audit.submitted(44);
  assert(std::string_view(scalar->source)=="coherent-submit"&&scalar->words[0]==scene[325]);
 }
 {Tracker recorded;recorded.hotReload=true;
  constexpr uint64_t buffer=51,memory=61,source=52;
  constexpr uintptr_t first=70,second=71;
  recorded.created(buffer,24,0x12);
  recorded.allocatedDedicatedBuffer(memory,buffer);
  recorded.bound(buffer,memory,0);
  recorded.pipelineCreated(81,82,{});
  recorded.descriptorLayout(83,{{0,0}},{{0,1},{1,1}});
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
  assert(!recorded.publicAudit.enabled&&recorded.publicAudit.panelText().empty());
  recorded.inspectShaders=true;
  assert(recorded.startEvidence("before_health_change")&&!recorded.startEvidence("before_health_change"));
  EvidenceCall observation{};
  observation.command=first;observation.pipeline=81;
  assert(recorded.captureEvidence(observation,false)&&!recorded.captureEvidence(observation,false));
  assert(observation.window->label=="before_health_change"&&observation.bindings.size()==1);
  assert(observation.bindings[0].resource.offset==8&&observation.bindings[0].words.size()==3);
  assert(observation.bindings[0].words[0]==0x40000000u&&observation.bindings[0].words[2]==0x40800000u);
  assert(recorded.recordedBufferValue(first,*view,0)==2.f&&recorded.recordedBufferValue(first,*view,8)==4.f);
  {
   auto& audit=recorded.publicAudit;
   audit.enabled=true;audit.panel=true;
   recorded.publicWindow(0);
   EvidenceCall firstDraw{},otherDraw{};
   firstDraw.command=first;firstDraw.pipeline=81;
   assert(recorded.captureEvidence(firstDraw,false)&&firstDraw.recording->submitUs.load()==0);
   assert(!recorded.captureEvidence(firstDraw,false));
   const auto& captured=firstDraw.bindings.at(0);
   assert(captured.set==84&&captured.setGeneration&&captured.dynamic==4&&captured.resource.offset==8);
   const uint32_t newDynamic=0;
   recorded.bindDescriptors(first,false,82,0,sets,1,&newDynamic,1);
   otherDraw.command=first;otherDraw.pipeline=81;
   assert(recorded.captureEvidence(otherDraw,false)&&otherDraw.bindings[0].resource.offset==4);
   assert(otherDraw.recording==firstDraw.recording&&otherDraw.window->label=="public-0");
   recorded.bindDescriptors(first,false,82,0,sets,1,&dynamic,1);
   recorded.executeCommands(98,first);
   recorded.submitted(98,901);
   assert(firstDraw.recording->submitUs.load()>=firstDraw.atUs);
   assert(firstDraw.recording->queue==901&&firstDraw.recording->submittedCount.load()==1);
   assert(firstDraw.windowCall==1&&otherDraw.windowCall==3);
   const auto order=firstDraw.recording->submittedOrder;
   recorded.submitted(98,902);
   assert(firstDraw.recording->submittedCount.load()==2&&firstDraw.recording->queue==901&&
          firstDraw.recording->submittedOrder==order);
   // Same descriptors, new content: the next unsaturated window must sample it.
   recorded.publicWindow(1);
   EvidenceCall again{};again.command=first;again.pipeline=81;
   assert(recorded.captureEvidence(again,false));
   // Early passes fill the window. The following window must reach late HUD draws.
   recorded.publicWindow(2);
   EvidenceCall busy{};busy.command=first;
   for(unsigned i=0;i<48;++i){
    busy.pipeline=90+i/16;busy.arguments[2]=i%16;
    assert(recorded.captureEvidence(busy,false));
   }
   busy.pipeline=120;assert(!recorded.captureEvidence(busy,false));
   assert(recorded.captureEvidence(busy,false,nullptr,true));
   assert(recorded.captureEvidence(busy,false,nullptr,true));
   // Late HUD: distinct views in one shader must still have a chance to
   // appear after a saturated scene. Keep the extra work bounded per window.
   const ResourceSlot icon{ResourceKind::Texture,0,1};
   recorded.imageCreated(301,1,1,1,1,1,1,4);
   busy.pipeline=81;
   for(unsigned i=0;i<33;++i){
    recorded.imageView(302,301,0,0);
    recorded.descriptorWrite(84,1,0,{ResourceKind::Texture,302});
    assert(recorded.captureEvidence(busy,false,&icon)==(i<32));
    assert(!recorded.captureEvidence(busy,false,&icon));
   }
   recorded.publicWindow(3);
   assert(recorded.captureEvidence(busy,false,&icon));
   recorded.descriptorWrite(84,1,0,{ResourceKind::Texture,0});
   recorded.viewDestroyed(302);recorded.imageDestroyed(301);
   busy.pipeline=90;assert(!recorded.captureEvidence(busy,false));
   busy.pipeline=120;assert(recorded.captureEvidence(busy,false));
   recorded.publicWindow(4);
   busy.pipeline=90;assert(recorded.captureEvidence(busy,false));
   recorded.beginCommands(98);
   recorded.publicWindow(8);
   recorded.bindPipeline(98,false,81);
   EvidenceCall stale{};stale.command=98;stale.pipeline=81;
   assert(recorded.captureEvidence(stale,false));
   recorded.beginCommands(98);recorded.submitted(98);
   assert(stale.recording->submitUs.load()==0);
   PublicAudit::State state;state.active=true;
   audit.update(state);
   assert(audit.panelText().find("underwater:?")!=std::string::npos&&audit.panelText().find("health:?")!=std::string::npos);
   auto firstSnapshot=audit.snapshot(0);
   audit.update(state);
   assert(!audit.snapshot(firstSnapshot.serial).serial);
   state.tracking=6;state.health=1;state.states[1]=1;state.hp=.25f;state.sampleMs=100;state.request=1;
   audit.sampled(true,"accepted",1);audit.offset(.1f,0,"outline","",0x12);audit.update(state);
   auto panel=audit.panelText();
   assert(panel.find("swimming:1")!=std::string::npos&&panel.find("0.250000")!=std::string::npos);
   assert(panel.find("VS ready: outline")!=std::string::npos);
   audit.update({});
   assert(audit.panelText()=="Public libraries inactive");
   for(unsigned i=0;i<520;++i)audit.event("bounded",std::to_string(i));
   const auto trace=audit.snapshot(0);
   assert(trace.entries.size()==PublicAudit::capacity&&trace.dropped>=8&&trace.entries.back().detail=="519");
   audit.enabled=false;audit.panel=false;
  }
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
  tracker.bindVertex(12,2,100,0,bytes);
  uint64_t span=0;
  const auto compared=tracker.perf.counts[RenderPerf::MappedCompareBytes].load();
  const auto rigid=tracker.skinVertexHashes<8>(12,false,span);
  // VB0 and VB2 share a range. VB1 has the same handle but a different offset.
  assert(tracker.perf.counts[RenderPerf::MappedCompareBytes].load()==compared+bytes);
  assert(rigid[0]==expected&&rigid[1]==changed&&rigid[2]==expected&&!rigid[3]);
  input[bytes+123]^=1;
  const auto skinned=tracker.skinVertexHashes<8>(12,true,span);
  assert(!skinned[0]&&skinned[1]==crc32c(0,input.data()+bytes,bytes)&&!skinned[2]);
  tracker.bindVertex(12,1,100,0,bytes);
  tracker.bindVertex(12,3,100,0,bytes-1);
  const auto before=tracker.perf.counts[RenderPerf::MappedCompareBytes].load();
  const auto aliases=tracker.skinVertexHashes<8>(12,false,span);
  assert(aliases[0]==expected&&aliases[1]==expected&&aliases[2]==expected);
  assert(tracker.perf.counts[RenderPerf::VertexRangeReuse].load()==3);
  assert(aliases[3]==crc32c(0,input.data(),bytes-1));
  assert(tracker.perf.counts[RenderPerf::MappedCompareBytes].load()==before+bytes);
  input[0]^=1;
  const auto rewritten=tracker.skinVertexHashes<8>(12,true,span);
  assert(!rewritten[0]&&!rewritten[2]&&rewritten[1]==crc32c(0,input.data(),bytes)&&rewritten[1]!=expected);
  tracker.destroyed(100);tracker.freedMemory(101);
  std::cout<<"Vulkan mapped resource CRC: PASS (6480 identical reads, two CRCs, byte change and remap revalidated)\n";
 }
 std::cout<<"Vulkan resource and draw tracking: PASS (PC IB aliases, all six Vulkan resource kinds, dynamic offsets, submissions, and lifetime)\n";}
