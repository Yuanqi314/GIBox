// SPDX-License-Identifier: GPL-3.0-only
// Host tests of the 3DMigoto logic core (app/src/main/cpp/migoto). The expected values follow the upstream code
// paths at XXMI a7847eae named in each case; they are simulated runs, not runs of 3DMigoto itself.
#include "migoto/adapters.hpp"
#include "migoto/rehearsal.hpp"
#include "logic_game.hpp"
#include "ui_input.hpp"
#include <cstdio>
#include <iostream>
#include <limits>
#include <sstream>
using namespace migoto;

static int failures=0;
#define CHECK(c) do{if(!(c)){std::cerr<<__FILE__<<":"<<__LINE__<<": CHECK failed: "<<#c<<"\n";failures++;}}while(0)
#define CHECK_EQ(a,b) do{auto va=(a);auto vb=(b);if(!(va==vb)){std::ostringstream o;o<<va<<" != "<<vb;std::cerr<<__FILE__<<":"<<__LINE__<<": "<<#a<<" == "<<#b<<" failed: "<<o.str()<<"\n";failures++;}}while(0)

struct Plain:Context {int randoms=0;float keywordValue(const Keyword&)override{return 0;}float slotFilter(const std::string&)override{return 0;}
 float resourceProperty(const std::string&,ResourceProperty)override{return 0;}
 float param(int,char)override{return 0;}float randomValue(float m)override{randoms++;return m/2;}};
static float eval(const std::string& t,Plain* ctx=nullptr){Var a{"$a",3,0};Resolver r=[&](const std::string& n)->Var*{return n=="$a"?&a:nullptr;};Plain p;return parseExpression(t,r,true)(ctx?*ctx:p);}
static bool syntaxError(const std::string& t){try{eval(t);}catch(const SyntaxError&){return true;}return false;}
static uint32_t bits(float f){uint32_t u;std::memcpy(&u,&f,4);return u;}
static float var(Engine& e,const std::string& n){auto it=e.globals.find(n);if(it==e.globals.end()){std::cerr<<"no variable "<<n<<"\n";failures++;return -12345;}return it->second.value;}
static size_t count(const Engine& e,Diagnostic::Level l,const std::string& text){size_t n=0;for(auto& d:e.diag.list)n+=d.level==l&&(d.message.find(text)!=std::string::npos||d.where.find(text)!=std::string::npos);return n;}
static Engine loaded(const std::vector<IniFile>& files){Engine e;e.load(files);e.start();return e;}
static DrawInfo drawOf(std::map<std::string,Ref> b,std::vector<std::string> checks,std::map<std::string,float> call={}){DrawInfo d;d.bindings=std::move(b);d.checks=std::move(checks);d.call=std::move(call);return d;}

// CommandList.cpp DEFINE_OPERATOR table, the pass order in CommandListExpression::parse, ParseFloatToken.
static void expressions(){
 CHECK_EQ(eval("1+2*3"),7.0f);CHECK_EQ(eval("-2**2"),4.0f);CHECK_EQ(eval("2**-1"),0.5f);CHECK_EQ(eval("2**3**2"),512.0f);   // unary binds first; ** is right-assoc
 CHECK_EQ(eval("7//2"),3.0f);CHECK_EQ(eval("-7//2"),-4.0f);CHECK_EQ(eval("7%2.5"),2.0f);CHECK_EQ(eval("-7%3"),-1.0f);          // floor(l/r), fmod
 CHECK(std::isinf(eval("1/0")));CHECK_EQ(eval("(0/0) == (0/0)"),0.0f);CHECK_EQ(eval("(0/0) != (0/0)"),1.0f);
 CHECK_EQ(eval("-0.0 == 0"),1.0f);CHECK_EQ(eval("-0.0 === 0"),0.0f);CHECK_EQ(eval("-0.0 !== 0"),1.0f);                          // === compares bits
 CHECK_EQ(eval("0.1 + 0.2 == 0.3"),1.0f);           // true in 32-bit float, false in double
 CHECK_EQ(eval("16777217 == 16777216"),1.0f);       // the literal itself rounds to float
 CHECK_EQ(eval("0.5 * 3"),1.5f);CHECK_EQ(eval("$a % 0.5 == 0"),1.0f);CHECK_EQ(eval("$a / 2"),1.5f);   // not integer division
 CHECK_EQ(eval("~0"),-1.0f);CHECK_EQ(eval("5 & 3"),1.0f);CHECK_EQ(eval("5 | 3"),7.0f);CHECK_EQ(eval("5 ^ 3"),6.0f);CHECK_EQ(eval("2.7 & 3"),2.0f);
 CHECK_EQ(eval("1 << 31"),-2147483648.0f);CHECK_EQ(eval("-8 >> 1"),-4.0f);
 CHECK_EQ(eval("1 + 2 << 1"),6.0f);CHECK_EQ(eval("2 & 2 == 2"),0.0f);CHECK_EQ(eval("1 | 2 == 2"),1.0f);CHECK_EQ(eval("6 ^ 2 & 3"),4.0f);CHECK_EQ(eval("1 | 2 && 0"),0.0f);CHECK_EQ(eval("1 || 0 && 0"),1.0f);
 CHECK_EQ(eval("1 < 2 < 3"),1.0f);CHECK_EQ(eval("3 > 2 == 1"),1.0f);CHECK_EQ(eval("!1 + 1"),1.0f);CHECK_EQ(eval("!$a == 0"),1.0f);CHECK_EQ(eval("1 - -2"),3.0f);
 CHECK_EQ(eval("sign(-3)"),-1.0f);CHECK_EQ(eval("frac(-1.25)"),0.75f);CHECK_EQ(eval("saturate(2)"),1.0f);CHECK_EQ(eval("round(2.5)"),3.0f);
 CHECK_EQ(eval("trunc(-1.5)"),-1.0f);CHECK_EQ(eval("abs(-(2+3))"),5.0f);CHECK_EQ(eval("countbits(7)"),3.0f);CHECK_EQ(eval("sqrt(16) + rsqrt(4)"),4.5f);
 CHECK_EQ(eval("0x1f"),31.0f);CHECK_EQ(eval("0b11"),3.0f);CHECK_EQ(eval(".5"),0.5f);CHECK_EQ(eval("1e3"),1000.0f);CHECK_EQ(eval("inf > 1e30"),1.0f);
 CHECK_EQ(bits(eval("-0.0")),0x80000000u);
 // Both sides of && and || are evaluated: no short circuit.
 Plain p;eval("0 && random(1)",&p);CHECK_EQ(p.randoms,1);
 for(const char* bad:{"1 +","(1","1)","$unknown","foo","sin 1","","()","1 2","$pool[0]","resourcefoo->size"})CHECK(syntaxError(bad));}

// IniHandler.cpp namespaces: [Constants] names in included files become $\<namespace>\name, lookups try the
// namespaced name first; "namespace =" renames a file's namespace; sections with a prefix are namespaced, run finds
// the caller's own first; [Present] collects the lines of every file, each keeping its namespace.
static void namespaces(){
 Engine e=loaded({{"","[Constants]\nglobal $x = 1\nglobal $shared = 5\n[CommandListGlobal]\n$shared = $shared * 100\n"},
  {"Mods\\A\\a.ini","[Constants]\nglobal $x = 10\n[Present]\n$x = $x + 1\n$shared = $shared + 1\n[CommandListPick]\n$\\bee\\y = 7\n[TextureOverrideA]\nhash = 11111111\nrun = CommandListPick\n"},
  {"Mods\\B\\b.ini","namespace = Bee\n[Constants]\nglobal $y = 0\n[Present]\npost $y = $y + $x\n[CommandListPick]\n$y = 100\n[TextureOverrideB]\nhash = 22222222\nrun = CommandListPick\n[TextureOverrideC]\nhash = 33333333\nrun = CommandListGlobal\n"}});
 CHECK_EQ(var(e,"$x"),1.0f);CHECK_EQ(var(e,"$\\mods\\a\\a.ini\\x"),10.0f);CHECK_EQ(var(e,"$\\bee\\y"),0.0f);
 CHECK(e.lists.count("textureoverride\\mods\\a\\a.ini\\a"));CHECK(e.lists.count("commandlist\\bee\\pick"));
 e.frame(1.0/60);
 CHECK_EQ(var(e,"$\\mods\\a\\a.ini\\x"),11.0f);CHECK_EQ(var(e,"$x"),1.0f);CHECK_EQ(var(e,"$shared"),6.0f);
 CHECK_EQ(var(e,"$\\bee\\y"),1.0f);   // B has no $x: the global one
 e.draw(drawOf({{"ib",Ref::game(0x11111111)}},{"ib"}));CHECK_EQ(var(e,"$\\bee\\y"),7.0f);     // explicit namespace
 e.draw(drawOf({{"ib",Ref::game(0x22222222)}},{"ib"}));CHECK_EQ(var(e,"$\\bee\\y"),100.0f);   // B's own CommandListPick
 e.draw(drawOf({{"ib",Ref::game(0x33333333)}},{"ib"}));CHECK_EQ(var(e,"$shared"),600.0f);   // not in B: d3dx.ini's
 CHECK_EQ(e.diag.count(Diagnostic::Warning),size_t(0));}

// CommandList.cpp ParseIfCommand / ParseElseIfCommand / _ParseEndIfCommand, declare_local_variable.
static void conditions(){
 const char* nest="[Constants]\nglobal $a = 2\nglobal $b = 0\nglobal $out = 0\nglobal $count = 0\n[Present]\nrun = CommandListNest\nrun = CommandListCounter\n"
  "[CommandListNest]\nif $a == 1\n $out = 1\nelse if $a == 2\n if $b\n  $out = 21\n else\n  $out = 20\n endif\nelif $a == 3\n $out = 3\nelse\n $out = 9\nendif\n"
  "[CommandListCounter]\nlocal $n\n$n = $n + 1\n$count = $n\nif $a\n local $t = 1\nelse\n local $t = 2\nendif\n";
 Engine e=loaded({{"",nest}});
 auto at=[&](float a,float b){e.globals["$a"].value=a;e.globals["$b"].value=b;e.frame(0);return var(e,"$out");};
 CHECK_EQ(at(2,0),20.0f);CHECK_EQ(at(2,1),21.0f);CHECK_EQ(at(3,1),3.0f);CHECK_EQ(at(7,0),9.0f);CHECK_EQ(at(1,0),1.0f);
 CHECK_EQ(var(e,"$count"),5.0f);   // a local keeps its value between runs (upstream static_vars)
 CHECK_EQ(e.diag.count(Diagnostic::Warning),size_t(0));   // the same local name in sibling branches is allowed
 Engine bad=loaded({{"","[Constants]\nglobal $g = 0\n[CommandListX]\nlocal $p\nif 1\n local $p\nendif\nif 1\n local $q = 1\nendif\n$g = $q\nlocal $g\n"}});
 CHECK_EQ(count(bad,Diagnostic::Warning,"局部变量重复声明：\"$p\""),size_t(1));
 CHECK_EQ(count(bad,Diagnostic::Warning,"无法识别的变量：$q"),size_t(1));   // out of its scope after endif
 CHECK_EQ(count(bad,Diagnostic::Notice,"遮蔽了同名全局变量"),size_t(1));
 Engine unbalanced=loaded({{"","[CommandListX]\nif 1\nendif\nendif\nif 1\n"}});
 CHECK_EQ(count(unbalanced,Diagnostic::Warning,"缺少对应的 \"if\""),size_t(1));CHECK_EQ(count(unbalanced,Diagnostic::Warning,"作用域不平衡"),size_t(1));}

// AddCommandToList: an assignment goes to pre unless it says post; run and if go to both lists; "post run" runs the
// target's pre and post together; handling = skip is pre only; abort stops the rest of the run.
static void prePost(){
 Engine e=loaded({{"","[Constants]\nglobal $trace = 0\nglobal $z = 0\n"
  "[CommandListInner]\n$trace = $trace * 10 + 1\npost $trace = $trace * 10 + 2\n[CommandListInner2]\n$trace = $trace * 10 + 5\npost $trace = $trace * 10 + 6\n"
  "[TextureOverrideT]\nhash = 33333333\nrun = CommandListInner\npost run = CommandListInner2\n$trace = $trace * 10 + 3\npost $trace = $trace * 10 + 4\nhandling = skip\n"
  "[CommandListAbort]\npre handling = abort\n[TextureOverrideAbort]\nhash = 44444444\nrun = CommandListAbort\n$z = 1\npost $z = $z + 10\n"
  "[CommandListLoop]\nrun = CommandListLoop\n[TextureOverrideLoop]\nhash = 55555555\nrun = CommandListLoop\n"}});
 std::vector<Event> trace;e.trace=&trace;
 auto r=e.draw(drawOf({{"ib",Ref::game(0x33333333)}},{"ib"}));
 CHECK_EQ(var(e,"$trace"),132564.0f);CHECK(r.skip);
 size_t skips=0;for(auto& ev:trace)skips+=ev.kind==Event::Skip;CHECK_EQ(skips,size_t(1));   // pre only
 std::vector<std::string> runs;for(auto& ev:trace)if(ev.kind==Event::Run)runs.push_back(ev.detail);
 CHECK(runs==std::vector<std::string>({"CommandListInner (pre)","CommandListInner (post)","CommandListInner2 (pre+post)"}));
 e.draw(drawOf({{"ib",Ref::game(0x44444444)}},{"ib"}));CHECK_EQ(var(e,"$z"),10.0f);   // pre aborted before $z = 1; the post run is a new state
 e.draw(drawOf({{"ib",Ref::game(0x55555555)}},{"ib"}));CHECK(count(e,Diagnostic::Warning,"递归超过上限")>=1);}

static void customShaders(){
 // Post writes are visible to later post commands, never to the original draw.
 {
  Engine post=loaded({{"",R"ini(
[TextureOverrideCaller]
hash = 12345678
post run = CommandListDetach
post draw = 3, 0
[CommandListDetach]
ps-t1 = ref ps-t0
post ps-t0 = null
)ini"}});
  auto input=drawOf({{"ib",Ref::game(0x12345678)},{"ps-t0",Ref::game(11)},{"ps-t1",Ref::game(12)}},{"ib"});
  const auto result=post.draw(input);
  CHECK(!result.unsupported&&result.bindings==input.bindings&&result.draws.size()==1);
  if(!result.draws.empty()){
   CHECK(result.draws[0].bindings.at("ps-t0").kind==Ref::Null);
   CHECK(result.draws[0].bindings.at("ps-t1")==Ref::game(11));
  }
 }

 Engine e;
 e.load({{"","[TextureOverrideT]\nhash = 33333333\nhandling = skip\nrun = CustomShader\\Lib\\Outer\n"
             "draw = from_caller\n"},
         {"Library.ini","namespace = Lib\n[ResourceA]\n[ResourceB]\n[ResourceUnset]\n"
                        "[CustomShaderOuter]\nps = effect.hlsl\nps-t0 = ref ResourceA\n"
                        "ps-t0 = ref ps-t1 unless_null\nps-t0 = ref ResourceUnset unless_null\ndraw = 3,0\n"
                        "pre run = CommandListInner\ndraw = 7,0\npost draw = 9,0\n"
                        "[CommandListInner]\nrun = BuiltInCustomShaderInner\n"
                        "[BuiltInCustomShaderInner]\ncull = none\nps-t0 = ref ResourceB unless_null\ndraw = 5,0\n"}},true);
 e.start();
 auto info=drawOf({{"ib",Ref::game(0x33333333)}},{"ib"});
 info.hasModAsset=[](const Ref& ref){return ref.resource=="resource\\lib\\a"||ref.resource=="resource\\lib\\b";};
 const auto result=e.draw(info);
 CHECK(!result.unsupported&&result.skip&&result.customShaders.empty());
 CHECK_EQ(result.draws.size(),size_t(5));
 CHECK_EQ(result.preDraws,size_t(5));
 const std::string outer="customshader\\lib\\outer",inner="builtincustomshader\\lib\\inner";
 CHECK(result.shaderCalls==std::vector<std::string>({outer,inner}));
 if(result.draws.size()!=5)return;
 const auto& draws=result.draws;
 CHECK(draws[0].shaderStack==std::vector<std::string>({outer})&&draws[0].args.at(0)==3);
 CHECK(draws[1].shaderStack==std::vector<std::string>({outer,inner})&&draws[1].args.at(0)==5);
 CHECK(draws[2].shaderStack==std::vector<std::string>({outer})&&draws[2].args.at(0)==7);
 CHECK(draws[3].shaderStack==std::vector<std::string>({outer})&&draws[3].args.at(0)==9);
 CHECK(draws[4].shaderStack.empty()&&draws[4].fromCaller);
 CHECK_EQ(draws[0].bindings.at("ps-t0").resource,"resource\\lib\\a");
 CHECK_EQ(draws[1].bindings.at("ps-t0").resource,"resource\\lib\\b");
 CHECK_EQ(draws[2].bindings.at("ps-t0").resource,"resource\\lib\\b");
}
static void frameLimits(){
 Engine e;
 e.load({{"lib.ini",R"ini(
namespace = Test
[ResourceTarget]
max_copies_per_frame = 1
[CustomShaderOnce]
max_executions_per_frame = 1
draw = 3,0
[TextureOverrideCalls]
hash = 11112222
ResourceTarget = ref ps-t0
ResourceTarget = ref ps-t1
run = CustomShaderOnce
run = CustomShaderOnce
[TextureOverrideReset]
hash = 11113333
reset_per_frame_limits = ResourceTarget
ResourceTarget = ref ps-t1
reset_per_frame_limits = CustomShaderOnce
run = CustomShaderOnce
post reset_per_frame_limits = CustomShaderOnce
[TextureOverrideBad]
hash = 11114444
run = CustomShaderOnce
pre clear = o0 0
)ini"}},true);
 e.start();
 auto info=drawOf({{"ib",Ref::game(0x11112222)},{"ps-t0",Ref::game(42)},{"ps-t1",Ref::game(99)}},{"ib"});
 info.live=true;
 {
  DrawUndo undo;
  CHECK(e.draw(info,&undo).draws.size()==1);
 }
 auto first=e.draw(info);
 CHECK(!first.unsupported&&first.draws.size()==1&&first.shaderCalls.size()==1);
 CHECK(e.draw(info).draws.empty());
 const auto key=e.resourceKey("resourcetarget","Test");
 CHECK(!key.empty()&&e.customResources.count(key)&&e.customResources.at(key).hash==42);
 info.bindings["ib"]=Ref::game(0x11113333);
 auto reset=e.draw(info);
 CHECK(!reset.unsupported&&reset.draws.size()==1);
 CHECK(e.customResources.count(key)&&e.customResources.at(key).hash==99);
 info.bindings["ib"]=Ref::game(0x11114444);
 CHECK(e.draw(info).unsupported);
 info.bindings["ib"]=Ref::game(0x11112222);
 CHECK(e.draw(info).draws.size()==1);
 CHECK(e.draw(info).draws.empty());
 ++e.frameNumber;
 CHECK(e.draw(info).draws.size()==1);
 CHECK(e.customResources.count(key)&&e.customResources.at(key).hash==42);

 auto shared=std::make_shared<Engine>();
 shared->load({{"common.ini",R"ini(
namespace = Shared
[CustomShaderLimited]
max_executions_per_frame = 1
draw = 3, 0
)ini",true}},true);
 shared->start();
 Engine left,right;
 for(auto* mod:{&left,&right}){
  mod->linkPublic(shared);
  mod->load({{"",R"ini(
[TextureOverrideLibrary]
hash = 11112222
run = CustomShader\Shared\Limited
[TextureOverrideLibraryReset]
hash = 11113333
reset_per_frame_limits = CustomShader\Shared\Limited
)ini"}},true);
  mod->start();
 }
 CHECK(left.draw(info).draws.size()==1);
 CHECK(right.draw(info).draws.empty());
 info.bindings["ib"]=Ref::game(0x11113333);
 CHECK(!right.draw(info).unsupported);
 info.bindings["ib"]=Ref::game(0x11112222);
 CHECK(left.draw(info).draws.size()==1);
 ++shared->frameNumber;
 CHECK(right.draw(info).draws.size()==1);
 CHECK(left.draw(info).draws.empty());
}
static void customShaderOutputs(){
 Engine e;
 e.load({{"",R"ini(
[ResourceOuter]
[ResourceInner]
[TextureOverrideDraw]
hash = 33333333
handling = skip
run = CustomShaderOuter
draw = 9, 0
[CustomShaderOuter]
o0 = ref ResourceOuter
draw = 3, 0
pre run = CustomShaderInner
post ps-t12 = ref ResourceInner
post draw = 4, 0
post ps-t12 = null
[CustomShaderInner]
o0 = ref ResourceInner
draw = 5, 0
post clear = o0 0.5
post draw = 6, 0
)ini"}},true);
 e.start();
 const auto game=Ref::attached({7,1});
 auto outer=Ref::attached({8,2}),inner=Ref::attached({9,3});
 outer.attachmentLease=std::make_shared<int>(0);
 inner.attachmentLease=std::make_shared<int>(0);
 e.customResources={{"resourceouter",outer},{"resourceinner",inner}};
 auto draw=drawOf({{"ib",Ref::game(0x33333333)}},{"ib"});
 draw.live=true;draw.attachmentClears=true;
 draw.attachmentAt=[&](const std::string& slot){return slot=="o0"?game:Ref{Ref::Null,0,{}};};
 draw.describeAttachment=[&](auto view)->std::optional<ImageDimensions>{
  if(view==game.attachment||view==outer.attachment||view==inner.attachment)return ImageDimensions{32,16,1,1};
  return {};
 };
 const auto result=e.draw(draw);
 CHECK(!result.unsupported&&result.skip&&result.clears.size()==1&&result.outputs.size()==4&&result.draws.size()==5);
 if(result.draws.size()!=5||result.outputs.size()!=4||result.clears.size()!=1)return;
 const auto& ops=result.outputs;
 CHECK(ops[0].source==outer&&ops[0].beforeDraw==0&&ops[1].source==inner&&ops[1].beforeDraw==1);
 CHECK(ops[2].source==outer&&ops[2].beforeDraw==3&&ops[3].source==game&&ops[3].beforeDraw==4);
 CHECK(result.clears.front().view==inner.attachment&&result.clears.front().order<ops[2].order);
 const auto& sampled=result.draws.at(3);
 CHECK(sampled.bindings.at("ps-t12")==inner);
 CHECK(sampled.outputs.at(0)==outer);
 CHECK(result.draws.at(4).shaderStack.empty()&&result.draws.at(4).bindings.at("ps-t12").kind==Ref::Null);
 draw.attachmentAt=[](const std::string&){return Ref{};};
 const auto missing=e.draw(draw);
 CHECK(missing.unsupported&&std::any_of(missing.unsupportedCommands.begin(),missing.unsupportedCommands.end(),[](const auto& reason){
  return reason.find("无法恢复 CustomShader")!=std::string::npos;
 }));
}
static void shaderRegexSnapshots(){
 Engine e;
 e.load({{"",R"ini(
[ResourceMask]
filename = mask.dds
[ResourceOutline]
filename = outline.dds
[TextureOverrideEffect]
hash = 11
handling = skip
ps-t69 = ResourceMask
y69 = 0.25
z69 = 0
draw = 3, 0
ps-t69 = null
ps-t70 = ResourceOutline
y69 = 0
z69 = 0.75
draw = 3, 0
post x69 = 1
)ini"}},true);
 e.start();
 auto draw=drawOf({{"ib",Ref::game(0x11)}},{"ib"});draw.live=true;draw.shaderRegex=true;
 const auto result=e.draw(draw);
 CHECK(!result.unsupported&&result.skip&&result.draws.size()==2);
 if(result.draws.size()!=2)return;
 CHECK(result.draws[0].shaderRegex.textures[0]==Ref::mod("resourcemask"));
 CHECK_EQ(result.draws[0].shaderRegex.params[1],0.25f);
 CHECK_EQ(result.draws[0].shaderRegex.params[2],0.0f);
 CHECK(result.draws[1].shaderRegex.textures[0].kind==Ref::None);
 CHECK(result.draws[1].shaderRegex.textures[1]==Ref::mod("resourceoutline"));
 CHECK_EQ(result.draws[1].shaderRegex.params[1],0.0f);
 CHECK_EQ(result.draws[1].shaderRegex.params[2],0.75f);
 CHECK(!e.draw(draw).draws[0].shaderRegex);
 // Missing gains use the library defaults. Nonfinite calculations must
 // disable just that contribution without changing the author's variables.
 const std::map<std::string,Ref> mask{{"ps-t69",Ref::mod("resourcemask")}};
 e.params.clear();
 const auto defaults=e.regexInputs(mask);
 CHECK(defaults.params[1]==1.f&&defaults.params[2]==1.f);
 e.params[{69,'y'}]=std::numeric_limits<float>::quiet_NaN();
 e.params[{69,'z'}]=4.f;
 const auto bloom=e.regexInputs(mask);
 CHECK(bloom.params[1]==0.f&&bloom.params[2]==4.f);
 e.params[{69,'y'}]=-2.f;
 e.params[{69,'z'}]=std::numeric_limits<float>::infinity();
 const auto dim=e.regexInputs(mask);
 CHECK(dim.params[1]==-2.f&&dim.params[2]==0.f);
 e.params[{69,'x'}]=std::numeric_limits<float>::quiet_NaN();
 CHECK(!e.regexInputs(mask));
}
static void shaderRegexHsvSnapshots(){
 Engine engine;
 engine.load({{"",R"ini(
[Constants]
global $enabled = 1
[ResourceMask]
filename = mask.dds
[ResourceOutlineA]
filename = outline-a.dds
[ResourceOutlineB]
filename = outline-b.dds
[TextureOverrideEffect]
hash = 11
handling = skip
ps-t69 = ResourceMask
if $enabled == 1
 x69 = 34
else
 x69 = 32
endif
ps-t70 = ResourceOutlineA
y70 = 0.25
z70 = -0.1
w70 = 0.4
draw = 3, 0
ps-t70 = ResourceOutlineB
y70 = -0.5
z70 = 0.2
w70 = -0.3
draw = 3, 3
ps-t70 = null
y70 = 0
z70 = 0
w70 = 0
draw = 3, 6
)ini"}},true);
 engine.start();
 auto draw=drawOf({{"ib",Ref::game(0x11)}},{"ib"});draw.live=true;draw.shaderRegex=true;
 const auto result=engine.draw(draw);
 CHECK(!result.unsupported&&result.skip&&result.draws.size()==3);
 if(result.draws.size()!=3)return;
 const auto& first=result.draws[0].shaderRegex;
 const auto& second=result.draws[1].shaderRegex;
 const auto& reset=result.draws[2].shaderRegex;
 CHECK(first.hsvEnabled()&&second.hsvEnabled()&&!reset.hsvEnabled());
 CHECK_EQ(first.params[5],0.25f);CHECK_EQ(first.params[6],-0.1f);CHECK_EQ(first.params[7],0.4f);
 CHECK_EQ(second.params[5],-0.5f);CHECK_EQ(second.params[6],0.2f);CHECK_EQ(second.params[7],-0.3f);
 CHECK(first.textures[1]==Ref::mod("resourceoutlinea"));
 CHECK(second.textures[1]==Ref::mod("resourceoutlineb"));
 CHECK(reset.textures[1].kind==Ref::None);
 engine.globals.at("$enabled").value=0;
 const auto disabled=engine.draw(draw);
 CHECK(disabled.draws.size()==3&&!disabled.draws[0].shaderRegex.hsvEnabled());
}
static void publicComponents(){
 {
  Engine key;
  key.load({{"","[Constants]\nglobal $active = 0\n[KeyOption]\nkey = x\ntype = cycle\n"
               "global $active\n$active = 0,1\n[TextureOverridePaint]\nhash = 11\ndrawindexed = 0\nthis = ResourcePaint\n[ResourcePaint]\n"}},true);
  key.start();
  CHECK_EQ(key.diag.count(Diagnostic::Warning),size_t(0));
  CHECK(key.diag.count(Diagnostic::Notice)>=2&&key.keys.size()==1);
  auto result=key.draw(drawOf({{"ps-t0",Ref::game(0x11)}},{"ps-t0"}));
  CHECK(!result.unsupported&&!result.skip&&result.draws.empty()&&result.bindings.at("ps-t0").kind==Ref::Mod);
 }
 const std::vector<IniFile> files{
  {"","[TextureOverrideGood]\nhash = 11\nrun = CommandList\\Public\\First\n"
      "[TextureOverrideMissingFilter]\nhash = 12\nrun = CommandList\\Public\\Filter\n"
      "[TextureOverrideUnsupported]\nhash = 13\nrun = CommandList\\Public\\Copy\n"},
  {"Libraries\\One.ini","namespace = Public\n[CommandListFirst]\nrun = CustomShaderPass\n"
    "[CustomShaderPass]\nx70 = 1\ndraw = 3,0\nx70 = 2\ndraw = 3,0\n"
    "[CommandListFilter]\nx70 = ps\ndraw = 3,0\n",true},
  {"Libraries\\Two.ini","namespace = Public\n[Constants]\nglobal $enabled = 0\n"
     "[KeyReady]\nkey = x\ntype = toggle\n$enabled = 1\n"
     "[KeyMissingHost]\nkey = y\ntype = cycle\n$enabled = 0,1\n$pc_master = 0,1\n"
     "[CommandListCopy]\nhandling = skip\nrun = BuiltInCommandListMissing\n",true}
 };
 Engine e;e.load(files,true);e.start();
 CHECK_EQ(e.diag.count(Diagnostic::Limitation),size_t(0));
 CHECK_EQ(e.diag.count(Diagnostic::Warning),size_t(0));
 CHECK_EQ(e.keys.size(),size_t(1));
 auto draw=drawOf({{"ib",Ref::game(0x11)}},{"ib"});
 draw.shaderParams=true;draw.live=true;
 const auto result=e.draw(draw);
 CHECK(!result.unsupported&&result.draws.size()==2);
 if(result.draws.size()==2){
  CHECK_EQ(result.draws[0].shaderParams.at({70,'x'}),1.0f);
  CHECK_EQ(result.draws[1].shaderParams.at({70,'x'}),2.0f);
 }
 draw.bindings["ib"]=Ref::game(0x12);
 CHECK(e.draw(draw).unsupported);
 draw.call["ps"]=730037.1f;
 CHECK(!e.draw(draw).unsupported);
 draw.bindings["ib"]=Ref::game(0x13);
 const auto bad=e.draw(draw);
 CHECK(bad.unsupported&&!bad.skip);
}

// HackerDXGI.cpp RunFrameActions: [Present] pre, input, transitions, frame_number++, the game's Present, [Present]
// post. A key's run list runs when the key is dispatched, before its values are applied; its post part after them.
static void publicScope(){
 auto common=std::make_shared<Engine>();
 common->load({{"Libraries\\Common.ini",R"ini(
namespace = Common
[Constants]
global $starts = 0
global persist $frames = 0
global $completed = 0
$starts = $starts + 1
[Present]
$frames = $frames + 1
post $completed = $frames
[ResourceAlias]
[ResourceAtlas]
filename = atlas.dds
[CommandListPublish]
ResourceAlias = ref ResourceAtlas
[CommandListPaint]
ps-t0 = ref ResourceAlias
)ini",true},{"Libraries\\Nested.ini",R"ini(
namespace = Nested
[CommandListNested]
run = CommandList\Common\Publish
)ini",true}},true);
 common->start();
 const std::string vars=R"ini(
[Constants]
global $private = 0
[Present]
$private = $\Common\frames
)ini";
 Engine first,second;
 first.linkPublic(common);second.linkPublic(common);
 first.load({{"",vars+R"ini(
[ResourcePrivate]
filename = local.dds
[TextureOverridePublish]
hash = aa
run = CommandList\Nested\Nested
[TextureOverridePrivate]
hash = bb
$\Common\frames = 123
Resource\Common\Alias = ref ResourcePrivate
[TextureOverrideRejected]
hash = dd
$\Common\frames = 999
Resource\Common\Alias = null
run = CommandList\Missing\Nope
)ini"}},true);
 second.load({{"",vars+R"ini(
[TextureOverridePaint]
hash = cc
run = CommandList\Common\Paint
)ini"}},true);
 first.start();second.start();
 CHECK_EQ(var(*common,"$\\common\\starts"),1.f);
 CHECK(first.global("$\\common\\frames","")==second.global("$\\common\\frames",""));
 CHECK(first.global("$private","")!=second.global("$private",""));
 common->beginFrame(0.1);first.frame(0.1);second.frame(0.1);
 CHECK_EQ(var(first,"$private"),1.f);CHECK_EQ(var(second,"$private"),1.f);
 CHECK_EQ(var(*common,"$\\common\\completed"),0.f);
 common->advanceFrame();common->finishFrame();
 CHECK_EQ(var(*common,"$\\common\\completed"),1.f);
 auto draw=[](Engine& engine,uint32_t hash){
  auto info=drawOf({{"ib",Ref::game(hash)}},{"ib"});
  info.live=true;
  return engine.draw(info);
 };
 CHECK(!draw(first,0xaa).unsupported);
 const auto painted=draw(second,0xcc);
 CHECK(!painted.unsupported&&painted.bindings.count("ps-t0"));
 if(painted.bindings.count("ps-t0")){CHECK_EQ(painted.bindings.at("ps-t0").resource,"resource\\common\\atlas");}
 common->persistDirty=false;
 CHECK(draw(first,0xdd).unsupported);
 CHECK(!common->persistDirty&&var(*common,"$\\common\\frames")==1.f);
 CHECK(!draw(second,0xcc).unsupported);
 CHECK(!draw(first,0xbb).unsupported);
 CHECK(draw(second,0xcc).unsupported); // The GPU plan cannot resolve an asset from the other MOD.
 CHECK(common->persistDirty&&var(*common,"$\\common\\frames")==123.f);
 first.releasePublicReferences();
 const auto released=draw(second,0xcc);
 CHECK(!released.unsupported&&released.bindings.at("ps-t0").kind==Ref::Null);
}

static void publicTextOwnership(){
 auto library=std::make_shared<Engine>();
 library->load({{"common",R"ini(namespace = common
[ResourceHelp]
[ResourceText]
[ResourceNotification]
[Constants]
global $shown = 0
[Present]
if ResourceHelp !== null
 $shown = $shown + 1
 ResourceText = ref ResourceHelp
endif
if time > 1
 ResourceNotification = null
endif
)ini",true}},true);
 library->start();
 Engine author;
 author.linkPublic(library);
 author.load({{"",R"ini(
[ResourceGuide]
type = Buffer
format = R8_UINT
filename = Guide.txt
[Constants]
Resource\common\Help = ref ResourceGuide
Resource\common\Notification = ref ResourceGuide
[TextureOverrideReuseHelp]
hash = af
Resource\common\Help = ref ResourceGuide
[TextureOverrideReopenHelp]
hash = fa
Resource\common\Help = null
Resource\common\Help = ref ResourceGuide
)ini"}},true);
 author.start();
 DrawInfo present;present.live=present.presentGraphics=true;
 // The reference remains meaningful when the receiving component has no renderer in this frame.
 library->setFrameTime(2);
 {
  DrawUndo undo;
  CHECK(!library->planPresentPre(present,undo).unsupported);
  undo.commit();
 }
 CHECK_EQ(var(*library,"$\\common\\shown"),1.f);
 CHECK(library->customResources.at("resource\\common\\text").owner==author.resourceOwner);
 CHECK(library->customResources.at("resource\\common\\notification").kind==Ref::Null);
 const auto& help=library->customResources.at("resource\\common\\help");
 const auto initialVersion=help.bindingVersion;
 CHECK(initialVersion!=0);
 CHECK(!author.draw(drawOf({{"ib",Ref::game(0xaf)}},{"ib"})).unsupported);
 CHECK_EQ(help.bindingVersion,initialVersion);
 CHECK(!author.draw(drawOf({{"ib",Ref::game(0xfa)}},{"ib"})).unsupported);
 CHECK(help.bindingVersion>initialVersion&&help.owner==author.resourceOwner);
 author.releasePublicReferences();
 CHECK(!library->customResources.count("resource\\common\\text"));
 library->frame(3);
 CHECK_EQ(var(*library,"$\\common\\shown"),1.f);
}

static void sharedGpuRefs(){
 auto lib=std::make_shared<Engine>();
 lib->load({{"lib.ini",R"ini(
namespace = Common
[ResourceData]
[ResourceSurface]
)ini"}},true);
 lib->start();
 Engine producer,consumer;
 producer.linkPublic(lib);consumer.linkPublic(lib);
 producer.load({{"",R"ini(
[ResourceData]
type = StructuredBuffer
stride = 16
array = 4
[ResourceSurface]
[TextureOverrideSend]
hash = ab
Resource\Common\Data = ref ResourceData
ResourceSurface = copy_desc o0
Resource\Common\Surface = ref ResourceSurface
)ini"}},true);
 consumer.load({{"",R"ini(
[ResourceAlias]
[TextureOverrideReceive]
hash = cd
ResourceAlias = ref Resource\Common\Data
cs-u0 = ref ResourceAlias
ps-t0 = ref Resource\Common\Surface
[TextureOverrideRecall]
hash = ef
cs-u0 = ref ResourceAlias
)ini"}},true);
 producer.start();consumer.start();
 auto draw=drawOf({{"ib",Ref::game(0xab)}},{"ib"});draw.live=true;
 auto lease=std::make_shared<int>(1);
 draw.declaredBuffer=[&](uint64_t,const auto&,const auto&){
  Ref r;r.kind=Ref::Buffer;r.buffer={1,7,0,64,16};r.bufferLease=lease;return ResourceAllocation{r};
 };
 draw.attachmentAt=[](const auto&){return Ref::attached({8,2});};
 draw.describeAttachment=[](auto)->std::optional<ImageDimensions>{return ImageDimensions{64,64,1,1};};
 draw.allocateAttachment=[&](uint64_t,const auto&,AttachmentRef,const auto&,bool){
  auto r=Ref::attached({9,3});r.attachmentLease=lease;return AttachmentAllocation{r};
 };
 draw.validBuffer=[&](const Ref& r){return r.bufferLease==lease&&r.buffer.generation==7;};
 draw.validAttachment=[&](const Ref& r){return r.attachmentLease==lease;};
 CHECK(!producer.draw(draw).unsupported);
 draw.bindings["ib"]=Ref::game(0xcd);
 const auto result=consumer.draw(draw);
 CHECK(!result.unsupported&&result.bindings.count("cs-u0")&&result.bindings.count("ps-t0"));
 if(!result.bindings.count("cs-u0"))return;
 const auto& held=result.bindings.at("cs-u0");
 CHECK(held.owner==producer.resourceOwner&&held.liveOwner());
 producer.releasePublicReferences();
 CHECK(!held.liveOwner()&&held.bufferLease==lease&&lib->customResources.empty());
 draw.bindings["ib"]=Ref::game(0xef);
 CHECK(consumer.draw(draw).unsupported);
}

static void storeBuffers(){
 Engine e;
 e.load({{"",R"ini(
[Constants]
global $index = 1
global persist $value = 5
[ResourceInput]
type = StructuredBuffer
data = R32_FLOAT 11 22 33 44
[ResourceAlias]
[TextureOverrideRead]
hash = aa
ResourceAlias = ref ResourceInput
store = $value, ResourceAlias, $index + 1.75
draw = $value, 0
post store = $value, ResourceInput, 10
[TextureOverrideNull]
hash = bb
ResourceAlias = null
store = $value, ResourceAlias, 0
draw = $value, 0
[TextureOverrideUnknown]
hash = cc
$value = 55
ResourceAlias = ref ps-cb0
store = $value, ResourceAlias, 1
handling = skip
[TextureOverrideCallback]
hash = dd
store = $value, ps-cb0, 2
draw = $value, 0
)ini"}},true);
 const std::array<float,4> values{11,22,33,44};
 auto bytes=std::make_shared<std::vector<uint8_t>>(sizeof(values));
 std::memcpy(bytes->data(),values.data(),bytes->size());
 e.cpuBuffers=std::make_shared<const CpuBuffers>(CpuBuffers{{"resourceinput",bytes}});
 e.start();
 auto draw=drawOf({{"ib",Ref::game(0xaa)},{"ps-cb0",Ref::game(0x91)}},{"ib"});
 draw.live=true;
 const auto first=e.draw(draw);
 CHECK(!first.unsupported&&first.draws.size()==1);
 if(!first.draws.empty()){CHECK_EQ(first.draws.front().args.front(),33.f);}
 CHECK_EQ(var(e,"$value"),0.f);
 CHECK(!e.persistDirty);  // StoreCommand assigns directly, like XXMI.
 e.globals.at("$value").value=7.f;
 draw.bindings["ib"]=Ref::game(0xbb);
 const auto empty=e.draw(draw);
 CHECK(!empty.unsupported&&empty.draws.size()==1);
 if(!empty.draws.empty()){CHECK_EQ(empty.draws.front().args.front(),7.f);}
 draw.bindings["ib"]=Ref::game(0xcc);
 const auto unknown=e.draw(draw);
 CHECK(unknown.unsupported&&!e.persistDirty);
 CHECK_EQ(var(e,"$value"),7.f);
 CHECK(e.customResources.at("resourcealias").kind==Ref::Null);
 draw.bindings["ib"]=Ref::game(0xdd);
 unsigned reads=0;
 draw.readCpuBuffer=[&](const Ref& ref,uint64_t offset)->std::optional<float>{
  ++reads;
  if(ref.kind==Ref::Game&&ref.hash==0x91&&offset==8){return 13.f;}
  return {};
 };
 const auto sampled=e.draw(draw);
 CHECK(!sampled.unsupported&&sampled.draws.size()==1&&reads==1);
 if(!sampled.draws.empty()){CHECK_EQ(sampled.draws.front().args.front(),13.f);}
}

static void sharedOverridesAndRandom(){
 auto publicEngine=std::make_shared<Engine>();
 publicEngine->load({{"","namespace = Common\n[Constants]\nglobal persist $held = 3\n"}},true);
 publicEngine->start();
 Engine first,second;
 first.linkPublic(publicEngine);second.linkPublic(publicEngine);
 first.load({{"","[Constants]\nglobal $local = 1\n[KeyHold]\nkey=H\ntype=hold\n$\\Common\\held = 5\n$local=8\ntransition=1000\n"}},true);
 second.load({{"","[Constants]\nglobal $local = 9\n[KeyHold]\nkey=H\ntype=hold\n$\\Common\\held = 7\nrelease_transition=1000\n"}},true);
 first.start();second.start();
 auto frame=[&](double at){publicEngine->beginFrame(at);first.frame(at);second.frame(at);publicEngine->advanceFrame();publicEngine->finishFrame();};
 first.keyDown("KeyHold");frame(1);frame(1.5);
 CHECK_EQ(var(*publicEngine,"$\\common\\held"),4.f);
 CHECK_EQ(var(second,"$local"),9.f);
 second.keyDown("KeyHold");frame(1.5);frame(1.75);
 CHECK_EQ(var(*publicEngine,"$\\common\\held"),7.f);
 first.keyUp("KeyHold");frame(2);
 CHECK_EQ(var(*publicEngine,"$\\common\\held"),3.f);
 second.keyUp("KeyHold");frame(2.25);frame(3.25);
 CHECK_EQ(var(*publicEngine,"$\\common\\held"),3.f);
 first.keyDown("KeyHold");frame(4);frame(5);
 first.releasePublicReferences();frame(6);
 CHECK_EQ(var(*publicEngine,"$\\common\\held"),3.f);

 Engine random=loaded({{"","[Constants]\nglobal $value = 0\n[Present]\n$value = random(1)\n"}});
 std::set<float> values;
 for(int i=0;i<32;i++){random.frame(i);values.insert(var(random,"$value"));}
 CHECK(values.size()>1&&*values.begin()>=0&&*values.rbegin()<1);
 random.seedRandom(41);
 random.frame(33);const auto seeded=var(random,"$value");
 random.frame(34);CHECK(seeded!=var(random,"$value"));
 random.seedRandom(41);
 random.frame(35);CHECK_EQ(var(random,"$value"),seeded);
 Engine inputs=loaded({{"","[Constants]\nglobal $x = 0\n[TextureOverrideVB]\nhash = abcd1234\n$x = random(1)\n"}});
 inputs.seedRandom(41);
 auto vertex=drawOf({{"vb0",Ref::game(0xabcd1234)}},{"vb0"});
 {
  DrawUndo undo;undo.probing=true;
  inputs.draw(vertex,&undo);
  CHECK(undo.indeterminate);
 }
 inputs.draw(vertex);CHECK_EQ(var(inputs,"$x"),seeded);
}

static void attachmentClearCommands(){
 const std::string ini=R"ini(
[ResourceMesh]
[ResourceCaller]
[CommandListNested]
post clear = o1 0.25 0.75
[TextureOverridePlan]
hash = 11223344
ResourceCaller = ref ib
ib = ResourceMesh
clear = o0 0.5
drawindexed = 0, 0, 0
pre run = CommandListNested
drawindexed = 3, 0, 0
pre clear = od depth stencil 0.5 7
ib = ref ResourceCaller
post clear = od stencil 0xab
)ini";
 Engine raw;raw.load({{"",ini}},true);raw.start();
 auto draw=drawOf({{"ib",Ref::game(0x11223344)}},{"ib"});
 draw.live=true;draw.attachmentClears=true;
 const auto selected=raw.draw(draw);
 CHECK(!selected.unsupported&&selected.preDraws==2&&selected.clears.size()==4);
 if(selected.clears.size()==4){
  CHECK(selected.clears[0].colorSlot==0&&selected.clears[0].beforeDraw==0&&!selected.clears[0].afterCaller);
  CHECK((selected.clears[0].value==std::array<float,4>{.5f,.5f,.5f,.5f}));
  CHECK(selected.clears[1].colorSlot==1&&selected.clears[1].beforeDraw==1&&!selected.clears[1].afterCaller);
  CHECK((selected.clears[1].value==std::array<float,4>{.25f,.75f,.75f,.75f}));
  CHECK(!selected.clears[2].colorSlot&&!selected.clears[2].depthOnly&&!selected.clears[2].stencilOnly&&
        selected.clears[2].stencil==7&&selected.clears[2].beforeDraw==2&&!selected.clears[2].afterCaller);
  CHECK(!selected.clears[3].colorSlot&&selected.clears[3].stencilOnly&&selected.clears[3].stencil==0xab&&selected.clears[3].afterCaller);
 }
 ms::LogicSpec spec;
 spec.files.push_back({"","",ini});
 spec.resources={{"resourcemesh","mesh"}};
 spec.parts["Body"]={{"ib","Body","ib"}};
 ms::LogicDriver packed(spec,{},ms::LogicDriver::Source::Live);
 const auto live=packed.drawLive("Body",draw);
 CHECK(live.unsupported.empty()&&live.total==1&&live.pre==1&&live.clears.size()==4);
 if(live.clears.size()==4){
  CHECK(live.clears[1].beforeDraw==0&&live.clears[2].beforeDraw==1&&live.clears[3].beforeDraw==1);
 }
 draw.attachmentClears=false;
 CHECK(raw.draw(draw).unsupported);
}

static void bufferOperations(){
 const std::string ini=R"ini(
[Constants]
global persist $seen = 0
global $value = -1
[ResourceSource]
[ResourceDescription]
[ResourceSaved]
[ResourceEmpty]
[ResourceOriginalIB]
[ResourceMesh]
[TextureOverrideBuffers]
hash = 11223344
$seen = 1
ResourceSource = no_view_cache ref ps-cb0 unless_null
ResourceDescription = copy_description no_view_cache ResourceSource
ResourceDescription = copy_desc ps-cb1 unless_null no_view_cache
ResourceSaved = ref copy ResourceSource no_view_cache
ResourceSaved = copy ResourceEmpty unless_null
store = $value, ResourceSaved, 1
ResourceOriginalIB = ref ib
ib = ResourceMesh
drawindexed = ResourceSaved->size, 0, 0
ib = ref ResourceOriginalIB
post store = $value, ResourceSaved, 1
post ResourceSaved = copy ResourceDescription
[TextureOverrideCopyChain]
hash = 22334455
ResourceDescription = copy ps-cb0
ResourceSaved = copy ResourceDescription
ResourceDescription = copy ps-cb2
store = $seen, ResourceSaved, 1
post store = $value, ResourceDescription, 1
[TextureOverrideBufferDispatch]
hash = 33445566
$seen = 1
ResourceSaved = copy ps-cb0
run = CustomShaderWrite
post store = $value, ResourceSaved, 1
[CustomShaderWrite]
cs = write.hlsl
cs-u0 = ResourceSaved
dispatch = 1, 1, 1
post cs-u0 = null
)ini";
 Engine raw;
 raw.load({{"",ini}},true);
 raw.start();
 auto draw=drawOf({{"ib",Ref::game(0x11223344)},{"ps-cb0",Ref::game(0x9876)},{"ps-cb1",Ref{Ref::Null,0,{}}}},{"ib"});
 draw.live=true;
 draw.bindings.at("ps-cb0").buffer={1,20,4,12};
 draw.bindings["ps-cb2"]=Ref::game(0x5432);
 draw.bindings.at("ps-cb2").buffer={4,22,0,12};
 bool knownSecond=true;
 draw.readCpuBuffer=[&](const Ref& ref,uint64_t offset)->std::optional<float>{
  if(offset!=4)return {};
  if(ref.buffer.handle==1)return 15.f;
  if(ref.buffer.handle==4&&knownSecond)return 20.f;
  return {};
 };
 std::vector<std::string> requests;
 const auto lease=std::make_shared<int>(1);
 draw.allocateBuffer=[&](uint64_t scope,const std::string& name,const Ref& source){
  CHECK(scope&&source.buffer.size==12);
  requests.push_back(name);
  Ref result;
  result.kind=Ref::Buffer;result.hashKnown=false;
  result.buffer={name=="resourcedescription"?2u:3u,21,0,source.buffer.size};
  result.bufferLease=lease;
  return ResourceAllocation{result};
 };
 bool rejectPost=false;
 draw.checkBufferCopy=[&](const Ref& ref)->const char*{return rejectPost&&ref.kind==Ref::Buffer?"无传输源":nullptr;};
 const auto selected=raw.draw(draw);
 CHECK(!selected.unsupported&&selected.draws.size()==1&&selected.copies.size()==2);
 CHECK(var(raw,"$value")==15);
 CHECK(requests==std::vector<std::string>({"resourcedescription","resourcesaved","resourcesaved"}));
 if(selected.copies.size()==2&&selected.draws.size()==1){
  const auto& first=selected.copies.front();const auto& second=selected.copies.back();
  CHECK(first.source.buffer.handle==1&&first.source.buffer.offset==4&&first.destination.buffer.handle==3);
  CHECK(!first.afterCaller&&first.beforeDraw==0&&first.order==0);
  CHECK(second.afterCaller&&second.beforeDraw==1&&second.order==1&&second.source.buffer.handle==2);
  CHECK(selected.draws[0].args.front()==12);
 }
 ms::LogicSpec spec;
 spec.files.push_back({"","",ini});spec.parts["Body"]={{"ib","Body","ib"}};spec.resources={{"resourcemesh","mesh"}};
 ms::LogicDriver packed(spec,{},ms::LogicDriver::Source::Live);
 const auto plan=packed.drawLive("Body",draw);
 CHECK(plan.unsupported.empty()&&plan.total==1&&plan.copies.size()==2);
 CHECK(packed.value("$value")==15);
 rejectPost=true;
 raw.globals.at("$seen").value=0;
 raw.persistDirty=false;
 raw.customResources.clear();
 const auto failed=raw.draw(draw);
 CHECK(failed.unsupported&&raw.customResources.empty()&&!raw.persistDirty&&var(raw,"$seen")==0);
 rejectPost=false;
 draw.bindings.at("ib")=Ref::game(0x33445566);
 const auto gpuWrite=raw.draw(draw);
 CHECK(gpuWrite.unsupported&&gpuWrite.draws.size()==1&&gpuWrite.draws.front().kind=="dispatch");
 CHECK(raw.customResources.empty()&&!raw.persistDirty&&var(raw,"$seen")==0&&var(raw,"$value")==15);
 rejectPost=false;
 draw.bindings["ib"]=Ref::game(0x22334455);
 const auto chained=raw.draw(draw);
 CHECK(!chained.unsupported&&chained.copies.size()==3&&var(raw,"$seen")==15&&var(raw,"$value")==20);
 raw.globals.at("$seen").value=3;
 knownSecond=false;
 const auto unknown=raw.draw(draw);
 CHECK(unknown.unsupported&&var(raw,"$seen")==3&&var(raw,"$value")==20);
}

static void conditionalScratch(){
 Engine engine;
 engine.load({{"",R"ini(
[Constants]
global $extra = 0
[TextureOverrideInput]
hash = 10203040
if $extra
 cs-t2 = copy vb0
endif
run = CommandListStage
run = CommandListStage
[CommandListStage]
cs-u3 = copy vb0
)ini"}},true);
 engine.start();
 auto draw=drawOf({{"vb0",Ref::game(0x10203040)}},{"vb0"});
 draw.live=true;
 draw.bindings.at("vb0").buffer={71,5,0,1024,16};
 draw.checkBufferCopy=[](const Ref&)->const char*{return nullptr;};
 std::map<std::string,uint64_t> cache;
 draw.allocateBuffer=[&](uint64_t,const std::string& key,const Ref& source){
  auto ref=source;ref.kind=Ref::Buffer;
  ref.buffer.handle=cache.try_emplace(key,101+cache.size()).first->second;
  ref.bufferLease=std::make_shared<int>(0);
  return ResourceAllocation{ref};
 };
 for(int i=0;i<100;++i){
  engine.globals.at("$extra").value=float(i%2);
  auto result=engine.draw(draw);
  CHECK(!result.unsupported&&result.copies.size()==2u+i%2);
  if(result.copies.size()!=2u+i%2)return;
  CHECK(result.copies[i%2].destination.buffer.handle==101);
  CHECK(result.copies[i%2+1].destination.buffer.handle==102);
 }
 CHECK(cache.size()==3);
}

static void writableFileBuffers(){
 Engine engine;
 engine.load({{"",R"ini(
[TextureOverrideVertex]
hash = 778899aa
ResourceWork = copy this
run = CustomShaderAdjust
this = ResourceWork

[ResourceWork]
[ResourceA]
type = RWBuffer
stride = 40
filename = a.buf
[ResourceB]
type = RWStructuredBuffer
stride = 40
filename = b.buf
[ResourceTyped]
type = RWBuffer
format = R32_FLOAT
array = 16
[ResourceVectors]
type = RWBuffer
format = DXGI_FORMAT_R32G32B32A32_FLOAT
array = 64
[ResourceInvalidVectors]
type = RWBuffer
format = R32G32B32A32_FLOAT
byte_width = 68
[ResourceScratch]
type = RWByteAddressBuffer
byte_width = 120
[CustomShaderAdjust]
cs = adjust.hlsl
cs-u1 = copy ResourceWork
cs-u4 = copy ResourceA
cs-t0 = copy ResourceA
cs-t1 = copy ResourceB
cs-u2 = ref ResourceA
cs-u3 = ref ResourceB
dispatch = 3,1,1
ResourceWork = copy cs-u1
post cs-u1 = null
)ini"}},true);
 engine.start();
 auto draw=drawOf({{"vb0",Ref::game(0x778899aa)}},{"vb0"});
 draw.live=true;
 draw.bindings.at("vb0").buffer={1,2,0,120,40};
 draw.resolveBuffer=[](const Ref& r){
  auto seed=r;seed.buffer={2,3,0,120,40};
  return ResourceAllocation{seed};
 };
 draw.checkBufferCopy=[](const Ref&)->const char*{return nullptr;};
 std::map<std::string,uint64_t> instances;
 draw.allocateBuffer=[&](uint64_t scope,const std::string& key,const Ref& source){
  CHECK(scope&&source.buffer.size==120);
  auto ref=source;
  ref.kind=Ref::Buffer;
  ref.buffer.handle=instances.try_emplace(key,10+instances.size()).first->second;
  ref.bufferLease=std::make_shared<int>(0);
  return ResourceAllocation{ref};
 };
 auto result=engine.draw(draw);
 for(const auto& line:result.unsupportedCommands)std::cerr<<line<<'\n';
 CHECK(!result.unsupported&&result.draws.size()==1&&result.copies.size()==8);
 CHECK(engine.resourceDefinition("resourcescratch")->buffer->size==120);
 const auto& typed=engine.resourceDefinition("resourcetyped")->buffer;
 CHECK(typed&&typed->size==64&&typed->texel==BufferTexel::Float);
 const auto& vectors=engine.resourceDefinition("resourcevectors")->buffer;
 CHECK(vectors&&vectors->stride==16&&vectors->size==1024&&vectors->texel==BufferTexel::Float4);
 CHECK(engine.resourceDefinition("resourceinvalidvectors")->buffer->error);

 if(result.draws.size()!=1||result.copies.size()!=8)return;
 const auto& dispatch=result.draws[0];
 CHECK(dispatch.kind=="dispatch"&&result.copies.front().source.buffer.handle==1);
 const auto& slots=dispatch.bindings;
 CHECK(slots.at("cs-u2").buffer.handle!=slots.at("cs-u3").buffer.handle);
 CHECK(slots.at("cs-t0").buffer.handle!=slots.at("cs-u2").buffer.handle);
 CHECK(slots.at("cs-u4").buffer.handle!=slots.at("cs-u2").buffer.handle);
 CHECK(!slots.at("cs-u1").fileSeed&&slots.at("cs-u4").fileSeed&&*slots.at("cs-u4").fileSeed=="resourcea");
 CHECK(slots.at("cs-u1").buffer.handle==result.copies.back().source.buffer.handle);
 CHECK(result.copies.back().beforeDraw==1&&result.copies.front().beforeDraw==0);
 CHECK(result.bindings.at("vb0").buffer.handle==result.copies.back().destination.buffer.handle);
}
static void declaredBuffers(){
 const std::string ini=R"ini(
[Constants]
global $first = 0
global $copied = 0
global $post = 0
[ResourceTextPosition]
type = StructuredBuffer
stride = 16
array = 4096
[ResourceSaved]
type = RawBuffer
byte_width = 65536
[TextureOverrideFormat]
hash = 12345678
clear = ResourceTextPosition 0x3f800000 0x42c80000
store = $first, ResourceTextPosition, 16383
ResourceSaved = copy ResourceTextPosition
clear = ResourceTextPosition 0x40000000
store = $copied, ResourceSaved, 0
post store = $post, ResourceTextPosition, 1
[TextureOverrideBad]
hash = 12345679
clear = ResourceTextPosition depth
)ini";
 Engine engine;
 engine.load({{"",ini}},true);
 engine.start();
 auto draw=drawOf({{"ib",Ref::game(0x12345678)}},{"ib"});
 draw.live=true;draw.attachmentClears=true;
 unsigned allocations=0;
 bool ready=false;
 const auto lease=std::make_shared<char>(0);
 draw.declaredBuffer=[&](uint64_t scope,const std::string& name,const BufferDeclaration& spec)->ResourceAllocation{
  CHECK(scope&&spec.size==65536&&!spec.error);
  const bool output=name=="resourcetextposition";
  CHECK(spec.stride==(output?16u:4u));
  ++allocations;
  if(!ready)return {{},"等待初始化"};
  Ref ref;ref.kind=Ref::Buffer;ref.hashKnown=false;ref.buffer={output?1u:2u,1,0,spec.size,spec.stride};ref.bufferLease=lease;
  return {ref};
 };
 draw.allocateBuffer=[](uint64_t,const std::string&,const Ref&)->ResourceAllocation{
  return {{},"声明式目标应保留自己的存储布局"};
 };
 draw.checkBufferCopy=[](const Ref&)->const char*{return nullptr;};
 CHECK(engine.draw(draw).unsupported&&engine.customResources.empty());
 ready=true;allocations=0;
 const auto result=engine.draw(draw);
 CHECK(!result.unsupported&&result.clears.size()==2&&result.copies.size()==1&&allocations==2);
 if(result.clears.size()==2&&result.copies.size()==1){
  CHECK(result.clears[0].bufferPattern==0x3f800000&&result.clears[0].buffer.buffer.handle==1);
  CHECK(result.clears[0].order<result.copies[0].order&&result.copies[0].order<result.clears[1].order);
  CHECK(result.copies[0].destination.buffer.stride==4);
 }
 CHECK(var(engine,"$first")==1&&var(engine,"$copied")==1&&var(engine,"$post")==2);
 CHECK(engine.customResources.at("resourcetextposition").bufferLease==lease);
 draw.bindings.at("ib")=Ref::game(0x12345679);
 const auto bad=engine.draw(draw);
 CHECK(bad.unsupported&&bad.clears.empty());
}

static void attachmentDescriptions(){
 Engine engine;
 engine.load({{"",R"ini(
[Constants]
global persist $changed = 0
[ResourceTemporary]
[ResourceAlias]
[TextureOverrideAllocate]
hash = 11223344
handling = skip
$changed = 1
pre ResourceTemporary = copy_desc o0
pre ResourceTemporary = copy_desc o1 unless_null
pre ResourceAlias = ref ResourceTemporary
draw = ResourceAlias->width, ResourceAlias->height
[TextureOverrideSnapshot]
hash = 22334455
pre clear = o0 0.25
pre ResourceTemporary = copy o0
pre clear = ResourceTemporary 0.5
draw = ResourceTemporary->width, 0
post ResourceTemporary = copy o0
[TextureOverrideResolve]
hash = 22334456
ResourceTemporary = resolve_msaa o0
)ini"}},true);
 engine.start();
 DrawInfo draw=drawOf({{"ib",Ref::game(0x11223344u)}},{"ib"});
 draw.live=true;draw.attachmentClears=true;
 const AttachmentRef source{7,3},temporary{8,4};
 draw.attachmentAt=[&](const std::string& slot){return slot=="o0"?Ref::attached(source):Ref{Ref::Null,0,{}};};
 draw.describeAttachment=[&](auto actual)->std::optional<ImageDimensions>{
  if(actual==source||actual==temporary)return ImageDimensions{64,32,2,3};
  return {};
 };
 bool ready=false;
 unsigned requests=0;
 const auto lease=std::make_shared<int>(0);
 draw.allocateAttachment=[&](uint64_t scope,const std::string& key,AttachmentRef view,std::string_view format,bool){
  CHECK(scope!=0&&key=="resourcetemporary"&&view==source&&format.empty());
  ++requests;
  if(!ready)return AttachmentAllocation{{},"等待分配"};
  auto ref=Ref::attached(temporary);ref.attachmentLease=lease;
  return AttachmentAllocation{ref};
 };
 const auto pending=engine.draw(draw);
 CHECK(pending.unsupported&&pending.unsupportedCommands.front().find("等待分配")!=std::string::npos);
 CHECK(!engine.persistDirty&&var(engine,"$changed")==0&&engine.customResources.empty());
 ready=true;
 const auto selected=engine.draw(draw);
 CHECK(!selected.unsupported&&requests==2&&selected.draws.size()==1);
 if(!selected.draws.empty()){CHECK(selected.draws.front().args==std::vector<float>({64,32}));}
 CHECK(engine.customResources.at("resourcealias")==Ref::attached(temporary));
 draw.bindings["ib"]=Ref::game(0x22334455u);
 draw.checkAttachmentCopy=[&](const Ref& view)->const char*{return view.attachment==source?nullptr:"不活动的附件";};
 const auto snapshot=engine.draw(draw);
 CHECK(!snapshot.unsupported&&snapshot.copies.size()==2&&snapshot.clears.size()==2);
 if(snapshot.copies.size()==2&&snapshot.clears.size()==2){
  CHECK(snapshot.clears[0].order==0&&!snapshot.copies[0].afterCaller&&snapshot.copies[0].order==1&&snapshot.copies[0].beforeDraw==0);
  CHECK(snapshot.clears[1].order==2&&snapshot.clears[1].view==temporary&&snapshot.clears[1].imageLease==lease);
  CHECK(snapshot.copies[1].afterCaller&&snapshot.copies[1].order==3&&snapshot.copies[1].beforeDraw==1);
  CHECK(snapshot.copies[0].source.attachment==source&&snapshot.copies[0].destination.attachment==temporary);
 }
 draw.bindings["ib"]=Ref::game(0x22334456u);
 const auto resolved=engine.draw(draw);
 CHECK(!resolved.unsupported&&resolved.copies.size()==1&&resolved.copies.front().resolve);
 draw.checkAttachmentCopy=[](auto)->const char*{return "缺少 TRANSFER_SRC";};
 const auto unsafe=engine.draw(draw);
 CHECK(unsafe.unsupported&&unsafe.copies.empty());
}

static void scopedViewport(){
 Engine engine;
 engine.load({{"",R"ini(
[ResourceWork]
[TextureOverrideParent]
hash = ca
ResourceWork = copy_desc o0
run = CustomShaderOuter
draw = from_caller
[CustomShaderOuter]
o0 = ref set_viewport ResourceWork
ps-t7 = ref ResourceWork
checktextureoverride = ps-t7
run = CustomShaderInner
draw = 3, 0
[CustomShaderInner]
o0 = ref set_viewport bb
draw = 4, 0
[TextureOverrideWork]
match_type = Texture2D
match_width = 64
match_height = 32
filter_index = 7
)ini"}},true);
 engine.start();
 auto draw=drawOf({{"ib",Ref::game(0xca)}},{"ib"});
 draw.live=draw.attachmentClears=true;
 draw.attachmentAt=[](const auto&){return Ref::attached({1,1});};
 draw.backBufferAt=[](){return Ref::attached({1,1});};
 draw.describeAttachment=[](AttachmentRef view)->std::optional<ImageDimensions>{
  return view.view==1?ImageDimensions{128,64,1,1}:ImageDimensions{64,32,1,1};
 };
 draw.allocateAttachment=[](uint64_t,const auto&,AttachmentRef,const auto&,bool){
  auto ref=Ref::attached({2,2});ref.attachmentLease=std::make_shared<int>(1);return AttachmentAllocation{ref};
 };
 const auto plan=engine.draw(draw);
 for(const auto& reason:plan.unsupportedCommands)std::cerr<<reason<<'\n';
 CHECK(!plan.unsupported&&plan.draws.size()==3);
 if(plan.draws.size()==3){
  CHECK(plan.draws[0].viewport&&plan.draws[0].viewport->at(0)==128);
  CHECK(plan.draws[1].viewport&&plan.draws[1].viewport->at(1)==32);
  CHECK(!plan.draws[2].viewport&&plan.draws[2].fromCaller);
  const auto& ref=plan.draws[1].bindings.at("ps-t7");
  const auto rules=engine.boundMatches(ref,&draw,"ps-t7");
  CHECK(rules.size()==1&&rules.front()->filterIndex==7);
 }
}

static void attachmentBindings(){
 const std::string ini=R"ini(
[ResourceMesh]
[ResourceCaller]
[ResourceSaved]
[ResourceTemporary]
type = Texture2D
format = DXGI_FORMAT_R8G8B8A8_UNORM
[TextureOverrideOutputs]
hash = 11223344
pre ResourceSaved = ref o0
if ResourceTemporary === null
 pre ResourceTemporary = copy_desc o0
endif
pre run = BuiltInCommandListUnbindAllRenderTargets
pre o0 = ref ResourceTemporary
pre o0 = ref o1 unless_null
ResourceCaller = ref ib
ib = ResourceMesh
drawindexed = 0, 0, 0
clear = o0 0.5
drawindexed = rt_width, 0, 0
ib = ref ResourceCaller
post clear = o0 0.75
post o0 = ref ResourceSaved
post clear = o0 0.25
)ini";
 Engine raw;raw.load({{"",ini}},true);raw.start();
 auto draw=drawOf({{"ib",Ref::game(0x11223344)}},{"ib"});
 draw.live=true;draw.attachmentClears=true;
 const AttachmentRef source{7,3},temporary{8,4};
 const auto lease=std::make_shared<int>(0);
 draw.attachmentAt=[&](const std::string& slot){return slot=="o0"?Ref::attached(source):Ref{Ref::Null,0,{}};};
 draw.describeAttachment=[&](AttachmentRef view)->std::optional<ImageDimensions>{
  if(view==source)return ImageDimensions{128,64,1,1};
  if(view==temporary)return ImageDimensions{64,32,1,1};
  return {};
 };
 draw.renderTargetSize=[](){return std::optional(std::array<uint32_t,2>{128,64});};
 unsigned allocations=0;
 draw.allocateAttachment=[&](uint64_t,const std::string&,AttachmentRef view,std::string_view format,bool){
  CHECK(view==source&&format=="dxgi_format_r8g8b8a8_unorm");
  ++allocations;
  auto ref=Ref::attached(temporary);ref.attachmentLease=lease;
  return AttachmentAllocation{ref};
 };
 const auto plan=raw.draw(draw);
 for(const auto& reason:plan.unsupportedCommands){std::cerr<<reason<<'\n';}
 CHECK(!plan.unsupported&&plan.draws.size()==2&&plan.clears.size()==3&&plan.outputs.size()==11);
 if(plan.outputs.size()==11&&plan.clears.size()==3&&plan.draws.size()==2){
  for(unsigned i=0;i<=8;++i){
   CHECK(plan.outputs[i].slot==i&&plan.outputs[i].source.kind==Ref::Null&&!plan.outputs[i].afterCaller);
  }
  CHECK(plan.outputs[9].source.attachment==temporary&&plan.outputs[9].source.attachmentLease==lease&&
        plan.outputs[9].order<plan.clears[0].order);
  CHECK(plan.draws[1].args==std::vector<float>({64,0,0}));
  CHECK(plan.clears[0].view==temporary&&plan.clears[0].beforeDraw==1&&plan.clears[0].imageLease==lease);
  CHECK(plan.clears[1].view==temporary&&plan.clears[1].afterCaller);
  CHECK(plan.outputs[10].afterCaller&&plan.outputs[10].source.attachment==source&&
        plan.clears[1].order<plan.outputs[10].order&&plan.outputs[10].order<plan.clears[2].order);
  CHECK(plan.clears[2].view==source&&plan.clears[2].afterCaller);
 }
 ms::LogicSpec spec;
 spec.files.push_back({"","",ini});
 spec.resources={{"resourcemesh","mesh"}};
 spec.parts["Body"]={{"ib","Body","ib"}};
 ms::LogicDriver packed(spec,{},ms::LogicDriver::Source::VulkanModel);
 const auto live=packed.drawLive("Body",draw);
 for(const auto& reason:live.unsupported){std::cerr<<reason<<'\n';}
 CHECK(live.unsupported.empty()&&live.total==1&&live.pre==1&&live.clears.size()==3&&live.outputs.size()==11);
 CHECK(allocations==2);
 if(live.outputs.size()==11&&live.clears.size()==3){
  CHECK(live.outputs[9].source.attachment==temporary&&live.outputs[9].beforeDraw==0&&live.clears[0].beforeDraw==0);
  CHECK(live.outputs[10].source.attachment==source&&live.outputs[10].afterCaller&&live.outputs[10].beforeDraw==1);
 }
}

static void officialResourceCommands(){
 const std::string root="third_party/gimi-libraries/";
 Engine window;
 window.load({{"main.ini",ms::text(root+"main.ini"),true},
              {"","[ShaderOverrideWindowProbe]\npre run = CommandList\\GIMIv8\\PassWindowInfo\ndraw = x0, y0\n"}},true);
 window.start();
 window.host["window_width"]=0.f;  // Run the official fallback to the size of o0.
 DrawInfo target;
 target.live=true;target.shaderLists={"ShaderOverrideWindowProbe"};
 target.renderTargetSize=[](){return std::optional(std::array<uint32_t,2>{1280,720});};
 const auto dimensions=window.draw(target);
 CHECK(!dimensions.unsupported&&dimensions.draws.size()==1);
 if(!dimensions.draws.empty()){CHECK(dimensions.draws.front().args==std::vector<float>({1280,720}));}

 const auto texfx=root+"Libraries/TexFx/";
 Engine resize;
 resize.load({{"TexFx/Main.ini",ms::text(texfx+"Main.ini"),true},
              {"TexFx/Config.ini",ms::text(texfx+"Config.ini"),true},
              {"TexFx/TransparencyDriver.ini",ms::text(texfx+"hic_sunt_dracones/TransparencyDriver.ini"),true},
              {"","[ShaderOverrideResizeProbe]\npre run = CommandList\\TexFx\\NullFakesIfResMismatch\n"}},true);
 resize.start();
 const std::string fake="resource\\texfx\\fakeo0.f";
 resize.customResources[fake]=Ref::game(2);
 target.shaderLists={"ShaderOverrideResizeProbe"};
 CHECK(!resize.draw(target).unsupported);
 CHECK_EQ(resize.global("$pixels","TexFx")->value,1280.f*720.f);
 CHECK(resize.customResources.at(fake).kind==Ref::Null);
 resize.customResources[fake]=Ref::game(3);
 CHECK(!resize.draw(target).unsupported);
 CHECK(resize.customResources.at(fake)==Ref::game(3));
 target.renderTargetSize=[](){return std::optional(std::array<uint32_t,2>{1920,1080});};
 CHECK(!resize.draw(target).unsupported);
 CHECK_EQ(resize.global("$pixels","TexFx")->value,1920.f*1080.f);
 CHECK(resize.customResources.at(fake).kind==Ref::Null);

 const std::string clearTest="[ShaderOverrideClearProbe]\npre run = CommandList\\TexFx\\ClearFakes\n";
 Engine clear;
 clear.load({{"TexFx/Main.ini",ms::text(texfx+"Main.ini"),true},
             {"TexFx/Config.ini",ms::text(texfx+"Config.ini"),true},
             {"TexFx/TransparencyDriver.ini",ms::text(texfx+"hic_sunt_dracones/TransparencyDriver.ini"),true},
             {"",clearTest}},true);
 clear.start();
 target.shaderLists={"ShaderOverrideClearProbe"};
 target.attachmentClears=true;
 const auto empty=clear.draw(target);
 CHECK(!empty.unsupported&&empty.clears.empty());
 const AttachmentRef view{7,5};
 clear.customResources[fake]=Ref::attached(view);
 target.describeAttachment=[&](auto actual)->std::optional<ImageDimensions>{
  if(actual==view)return ImageDimensions{1920,1080,1,1};
  return {};
 };
 const auto attached=clear.draw(target);
 CHECK(!attached.unsupported&&attached.clears.size()==1);
 if(!attached.clears.empty()){CHECK(attached.clears.front().view==view);}
 target.describeAttachment={};
 CHECK(clear.draw(target).unsupported);

 Engine unknownProperty;
 unknownProperty.load({{"",R"ini(
[Constants]
global persist $changed = 0
[TextureOverrideBefore]
hash = 11223344
$changed = 1
handling = skip
[TextureOverrideUnsupported]
hash = 11223344
match_priority = 1
draw = o0->format, 0
)ini"}},true);
 unknownProperty.start();
 target.shaderLists.clear();target.bindings["ib"]=Ref::game(0x11223344u);target.checks={"ib"};
 const auto rejected=unknownProperty.draw(target);
 CHECK(rejected.unsupported&&var(unknownProperty,"$changed")==0&&!unknownProperty.persistDirty);
 CHECK(!rejected.unsupportedCommands.empty()&&rejected.unsupportedCommands.front().find("o0->format")!=std::string::npos);

 Engine health;
 health.load({{"Libraries\\HealthBar.ini",ms::text(root+"Libraries/HealthBar.ini"),true}},true);
 health.start();
 health.global("$total","global\\HealthBar")->value=1;
 health.global("$hpactive","global\\HealthBar")->value=1;
 DrawInfo bar;
 bar.live=true;
 bar.shaderLists={"ShaderOverride\\global\\HealthBar\\GroundHealthPS"};
 bar.bindings["ps-cb0"]=Ref::game(1);
 const auto missing=health.draw(bar);
 CHECK(missing.unsupported);
 CHECK_EQ(var(health,"$\\global\\healthbar\\health"),-1.f);
 CHECK_EQ(var(health,"$\\global\\healthbar\\barcount"),0.f);
 std::vector<uint8_t> buffer(34*sizeof(float));
 const float value=0.625f;
 std::memcpy(buffer.data()+33*sizeof(float),&value,sizeof(value));
 bar.readCpuBuffer=[&](const Ref& ref,uint64_t offset)->std::optional<float>{
  if(ref==Ref::game(1)&&offset==33*sizeof(float)){return storedFloat(buffer,offset);}
  return {};
 };
 CHECK(!health.draw(bar).unsupported);
 CHECK_EQ(var(health,"$\\global\\healthbar\\health"),value);
}

static void presentResources(){
 Engine e;
 e.load({{"",R"ini(
[Constants]
global persist $count = 0
global $post = 0
[ResourceSaved]
[Present]
pre $count = $count + 1
pre ResourceSaved = ref bb
pre o0 = ref bb
pre clear = o0 1 0 1 1
pre o0 = null
post $post = $count
)ini"}},true);
 e.start();
 CHECK(e.hasPresentPre());
 const auto back=migoto::Ref::attached({31,42});
 DrawInfo info;
 info.live=true;
 info.attachmentClears=true;
 info.attachmentAt=[](const std::string&){return Ref{Ref::Null,0,{}};};
 info.describeAttachment=[&](const AttachmentRef& ref)->std::optional<ImageDimensions>{
  if(ref==back.attachment)return ImageDimensions{8,4,1,1};
  return {};
 };
 e.setFrameTime(1);
 {
  DrawUndo undo;
  const auto failed=e.planPresentPre(info,undo);
  CHECK(failed.unsupported);
 }
 CHECK_EQ(var(e,"$count"),0.f);
 CHECK(!e.persistDirty&&e.customResources.empty());
 info.backBufferAt=[&]{return back;};
 {
  DrawUndo undo;
  const auto plan=e.planPresentPre(info,undo);
  CHECK(!plan.unsupported&&plan.outputs.size()==2&&plan.clears.size()==1);
  CHECK(plan.outputs.at(0).source==back&&plan.outputs.at(1).source.kind==Ref::Null);
  CHECK(plan.clears.at(0).view==back.attachment&&plan.clears.at(0).order==1);
  undo.commit();
 }
 e.frame(1,true);
 CHECK_EQ(var(e,"$count"),1.f);
 CHECK_EQ(var(e,"$post"),1.f);
 CHECK(e.persistDirty&&e.customResources.at("resourcesaved")==back);
 CHECK_EQ(e.frameNumber,uint64_t(1));

 Engine overlay;
 overlay.load({{"",R"ini(
[ResourcePanel]
filename = panel.png
[ResourceSlider]
filename = slider.png
[Present]
o0 = set_viewport no_view_cache bb
ps-t100 = ResourcePanel
x70 = rt_width
run = CustomShaderComposite
clear = ps-t100
clear = bb 0 0 1 1
ps-t100 = ResourceSlider
x70 = cursor_x
run = CustomShaderComposite
ps-t100 = null
[CustomShaderComposite]
draw = 3, 0
)ini"}},true);
 overlay.start();
 {
  DrawUndo undo;
  CHECK(overlay.planPresentPre(info,undo).unsupported);
 }
 info.presentGraphics=true;info.shaderParams=true;
 for(const unsigned width:{800u,1200u}){
  const ms::UiPointer pointer{width,600,300,200,300,200,true,true,true};
  pointer.apply(overlay,width,600);
  info.renderTargetSize=[width]{return std::optional(std::array<uint32_t,2>{width,600});};
  info.describeAttachment=[width,&back](const auto& ref)->std::optional<ImageDimensions>{
   if(ref==back.attachment)return ImageDimensions{width,600,1,1};
   return {};
  };
  DrawUndo undo;
  const auto composite=overlay.planPresentPre(info,undo);
  CHECK(!composite.unsupported&&composite.pointerRead&&composite.preDraws==2&&composite.clears.size()==1);
  if(composite.draws.size()!=2||composite.clears.size()!=1)continue;
  CHECK(composite.draws[0].outputs.at(0)==back&&composite.draws[1].outputs.at(0)==back);
  CHECK(composite.draws[0].bindings.at("ps-t100")==Ref::mod("resourcepanel"));
  CHECK(composite.draws[1].bindings.at("ps-t100")==Ref::mod("resourceslider"));
  CHECK(composite.draws[0].shaderParams.at({70,'x'})==float(width));
  CHECK(composite.draws[1].shaderParams.at({70,'x'})==300.f/float(width));
  CHECK_EQ(composite.clears[0].beforeDraw,size_t(1));
 }

 Engine shared;
 shared.load({{"Writer.ini","namespace = SharedWriter\n[Constants]\nglobal $written = 0\n"
   "[Present]\n$written = 1\nrun = CustomShaderWriter\n[CustomShaderWriter]\ndraw = 3,0\n",true},
   {"Pointer.ini","namespace = SharedPointer\n[Constants]\nglobal $position = 0\nglobal $frames = 0\n"
   "[Present]\n$position = cursor_x\npost $frames = $frames + 1\n",true}},true);
 shared.start();
 shared.host["cursor_x"]=0.25f;
 {
  DrawUndo undo;
  CHECK_EQ(shared.planPresentPre(info,undo).draws.size(),size_t(1));
  // The backend rejected the unrelated shader after planning, so the full transaction rolls back.
 }
 DrawUndo observed;
 const auto recovered=shared.planPublicCpuPresent(info,observed);
 CHECK(!recovered.unsupported&&recovered.pointerRead&&recovered.draws.empty());
 observed.commit();
 shared.frame(2,true);
 CHECK_EQ(shared.global("$written","SharedWriter")->value,0.f);
 CHECK_EQ(shared.global("$position","SharedPointer")->value,0.25f);
 CHECK_EQ(shared.global("$frames","SharedPointer")->value,1.f);
 // A fixed offscreen composite must not freeze the time variable or
 // discard other Present work. A dependent resource copy stays atomic.
 const std::string effect=R"ini(
[Constants]
global $phase = 0
[Present]
$phase = $phase + 1
if $phase >= 4
 $phase = 0
endif
if $phase == 2
 run = CommandListLayer
endif
run = CustomShaderOverlay
[CommandListLayer]
clear = ResourceField 0
run = BuiltInCommandListUnbindAllRenderTargets
run = CustomShaderLayer
run = BuiltInCommandListUnbindAllRenderTargets
run = CustomShaderCombine
[CustomShaderLayer]
o0 = set_viewport no_view_cache ResourceField
draw = 6, 0
[CustomShaderCombine]
o0 = set_viewport bb
ps-t6 = ResourceField
draw = 3, 0
post ps-t6 = null
[CustomShaderOverlay]
o0 = set_viewport bb
draw = 4, 0
[ResourceField]
type = Texture2D
width = 256
height = 128
format = R16G16B16A16_FLOAT
)ini";
 for(const auto& ns:std::array<std::string,2>{"","Mods\\layers\\panel.ini"})for(int mode=0;mode<5;mode++){
  auto source=effect;
  if(mode==3)source+="filename = image.dds\n";
  if(mode==2)source.insert(source.find("run = CustomShaderCombine"),"ResourceSaved = copy ResourceField\n");
  Engine anim;anim.load({{ns,source}},true);anim.start();
  info.isolateComposites=mode!=0;
  info.presentTarget={};
  if(mode==4){
   info.describeAttachment=[&](const AttachmentRef& ref)->std::optional<ImageDimensions>{
    if(ref==back.attachment)return ImageDimensions{1200,600,1,1};
    if(ref.view==41)return ImageDimensions{256,128,1,1};
    return {};
   };
   info.presentTarget=[](uint64_t,const ResourceDef& def){
    CHECK_EQ(def.values.at("width"),"256");
    auto field=Ref::attached({41,2});
    field.attachmentLease=std::make_shared<int>(1);
    return AttachmentAllocation{field};
   };
  }
  for(int frame=1;frame<=12;++frame){
   {
    DrawUndo undo;
    const auto draw=anim.planPresentPre(info,undo);
    if(mode!=1&&mode!=4&&frame>=2){CHECK(draw.unsupported);}
    else{
     CHECK(!draw.unsupported&&draw.draws.size()==1&&draw.clears.empty());
     CHECK_EQ(draw.omittedComposites.size(),size_t(mode==1&&frame%4==2));
     CHECK_EQ(draw.composites.size(),size_t(mode==4&&frame%4==2));
     if(!draw.composites.empty()){
      const auto& layer=*draw.composites[0].plan;
      CHECK(layer.clears.size()==1&&layer.preDraws==2&&layer.draws.size()==2);
      const auto& field=layer.draws.at(0).outputs.at(0);
      CHECK(field.attachmentLease&&field.attachment.view==41&&layer.draws.at(1).bindings.at("ps-t6")==field);
      CHECK(layer.draws.at(1).outputs.at(0)==back&&layer.draws.at(0).viewport.value()[0]==256);
      CHECK(draw.draws.at(0).outputs.at(0)==back);
     }
     undo.commit();
    }
   }
   anim.frame(frame,true);
   CHECK_EQ(anim.privateGlobal("$phase",ns)->value,float((mode==1||mode==4)?frame%4:1));
  }
 }
}

static void timing(){
 Engine e=loaded({{"","[Constants]\nglobal $f = -1\nglobal $g = -1\nglobal $k = 0\nglobal $seen = -1\nglobal $seenpost = -1\nglobal $atdraw = -1\n"
  "[Present]\n$f = frame_number\npost $g = frame_number\n[KeyK]\nkey = VK_A\ntype = activate\n$k = 1\nrun = CommandListKeyRun\n"
  "[CommandListKeyRun]\n$seen = $k\npost $seenpost = $k\n[TextureOverrideD]\nhash = 66666666\n$atdraw = $k\n"}});
 auto drawK=[&]{e.draw(drawOf({{"ib",Ref::game(0x66666666)}},{"ib"}));return var(e,"$atdraw");};
 e.frame(0);CHECK_EQ(var(e,"$f"),0.0f);CHECK_EQ(var(e,"$g"),1.0f);
 e.keyDown("KeyK");CHECK_EQ(drawK(),0.0f);   // queued input waits for the next Present
 e.frame(1.0/60);CHECK_EQ(var(e,"$f"),1.0f);CHECK_EQ(var(e,"$seen"),0.0f);CHECK_EQ(var(e,"$seenpost"),1.0f);CHECK_EQ(var(e,"$k"),1.0f);CHECK_EQ(var(e,"$g"),2.0f);
 CHECK_EQ(drawK(),1.0f);}

// Override.cpp: cycle (wrap, smart resync, back), toggle, hold with the shared save, condition, transitions.
static void keys(){
 Engine e=loaded({{"","[Constants]\nglobal $c = 0\nglobal $t = 0\nglobal $h = 3\nglobal $enabled = 0\nglobal $cond = 0\nglobal $tr = 0\nglobal $nw = 0\n"
  "[KeyCycle]\nkey = 1\nback = 2\ntype = cycle\n$c = 0,1,2\n[KeyNoWrap]\nkey = 3\ntype = cycle\nwrap = false\n$nw = 0,1\n[KeyToggle]\nkey = 4\ntype = toggle\n$t = 1\n"
  "[KeyHold1]\nkey = 5\ntype = hold\n$h = 5\n[KeyHold2]\nkey = 6\ntype = hold\n$h = 7\n[KeyCond]\nkey = 7\ncondition = $enabled == 1\n$cond = 1\n"
  "[KeyTrans]\nkey = 8\n$tr = 10\ntransition = 1000\n"}});
 double t=0;auto press=[&](const char* k){e.keyDown(k);e.frame(t+=0.01);};auto release=[&](const char* k){e.keyUp(k);e.frame(t+=0.01);};
 press("KeyCycle");CHECK_EQ(var(e,"$c"),1.0f);press("KeyCycle");CHECK_EQ(var(e,"$c"),2.0f);press("KeyCycle");CHECK_EQ(var(e,"$c"),0.0f);
 e.keyBack("KeyCycle");e.frame(t+=0.01);CHECK_EQ(var(e,"$c"),2.0f);
 e.globals["$c"].value=0;press("KeyCycle");CHECK_EQ(var(e,"$c"),1.0f);   // smart: resynced to the preset matching $c = 0 first
 // The App's direct choice (no upstream key does this): that preset activated as stepping to it would, then steps go on from it.
 auto state=[&](const char* name){for(auto& s:e.keyStates())if(lower(s.name)==lower(name))return s;return Engine::KeyState{};};
 CHECK_EQ(state("KeyCycle").current,1);
 e.keySelect("KeyCycle",2);CHECK_EQ(var(e,"$c"),1.0f);e.frame(t+=0.01);CHECK_EQ(var(e,"$c"),2.0f);CHECK_EQ(state("KeyCycle").current,2);
 press("KeyCycle");CHECK_EQ(var(e,"$c"),0.0f);
 e.keySelect("KeyCycle",3);e.keySelect("KeyCycle",-1);e.frame(t+=0.01);CHECK_EQ(var(e,"$c"),0.0f);   // out of range: nothing
 e.globals["$c"].value=2;CHECK_EQ(state("KeyCycle").current,2);e.globals["$c"].value=7;CHECK_EQ(state("KeyCycle").current,-1);   // read back as the smart resync would
 e.globals["$c"].value=0;
 press("KeyNoWrap");press("KeyNoWrap");CHECK_EQ(var(e,"$nw"),1.0f);press("KeyNoWrap");CHECK_EQ(var(e,"$nw"),1.0f);
 press("KeyToggle");CHECK_EQ(var(e,"$t"),1.0f);CHECK(state("KeyToggle").active&&state("KeyToggle").matches);press("KeyToggle");CHECK_EQ(var(e,"$t"),0.0f);CHECK(!state("KeyToggle").active);
 e.keySelect("KeyToggle",0);e.frame(t+=0.01);CHECK_EQ(var(e,"$t"),1.0f);press("KeyToggle");CHECK_EQ(var(e,"$t"),0.0f);   // select on another type: a press
 press("KeyHold1");CHECK_EQ(var(e,"$h"),5.0f);press("KeyHold2");CHECK_EQ(var(e,"$h"),7.0f);
 release("KeyHold1");CHECK_EQ(var(e,"$h"),3.0f);   // Hold1's own save is 3; the shared save still has a holder
 release("KeyHold2");CHECK_EQ(var(e,"$h"),3.0f);   // Hold2 saved 5, but the last release takes the shared save   // the last release restores the shared save
 press("KeyCond");CHECK_EQ(var(e,"$cond"),0.0f);CHECK(!state("KeyCond").matches);e.globals["$enabled"].value=1;press("KeyCond");CHECK_EQ(var(e,"$cond"),1.0f);CHECK(state("KeyCond").matches);
 e.keyDown("KeyTrans");e.frame(t=10.0);CHECK_EQ(var(e,"$tr"),0.0f);e.frame(10.25);CHECK_EQ(var(e,"$tr"),2.5f);e.frame(10.5);CHECK_EQ(var(e,"$tr"),5.0f);e.frame(11.0);CHECK_EQ(var(e,"$tr"),10.0f);}

// A single physical shortcut initializes several independent conditional cycles on first use.
// Later presses must only change the enabled group, even at positions after the first.
static void sharedShortcut(){
 // The mobile selector is a request, not a physical step. A failed request
 // must not move the cursor used by the next non-smart keyboard cycle.
 {
  auto palette=loaded({{"",R"ini([Constants]
global $visible = 0
global $palette = 0
global $open = 1
[KeyColour]
key = C
type = cycle
smart = false
condition = $visible == 1 && $open == 1
$palette = 0,1,2
[KeyZClose]
key = Z
$open = 0
[Present]
post $visible = 0
)ini"}});
  auto choose=[&](int value,unsigned seq){
   palette.sampleKeyGuards=true;
   CHECK(palette.appKey(palette.keys[0],Engine::KeyInput::Select,value,seq));
   palette.frame(seq*.01);
  };
  palette.globals["$visible"].value=1;
  choose(0,1);
  CHECK(palette.appResult==Engine::KeyResult::Applied&&palette.keyStates()[0].available==1);
  choose(2,2);
  CHECK(palette.appResult==Engine::KeyResult::Blocked&&palette.keyStates()[0].available==0);
  CHECK_EQ(palette.keys[0].current,0);
  CHECK_EQ(var(palette,"$palette"),0.f);
  palette.globals["$visible"].value=1;
  palette.keyDown("KeyColour");palette.frame(.03);
  CHECK_EQ(var(palette,"$palette"),1.f);
  palette.globals["$visible"].value=1;
  palette.sampleKeyGuards=true;
  CHECK(palette.appKey(palette.keys[1],Engine::KeyInput::Press,-1,3));palette.frame(.04);
  CHECK_EQ(var(palette,"$open"),0.f);
  CHECK_EQ(palette.keyStates()[0].available,0);
 }
 const std::string ini=R"ini([Constants]
global persist $first = 1
global persist $left = -1
global persist $right = -1
global $side = 0
global $other = 0
global $chosen = -1
[KeyA]
key = alt 9
back = ctrl 9
type = cycle
condition = $first || $side == 0
$left = 2,3,4
[KeyB]
key = X
key = 9 VK_MENU
back = 9 VK_CONTROL
type = cycle
condition = $first || $side == 1
$right = 7,8,9
$first = 0
[KeyOther]
key = no_modifiers 9
$other = 1
[Present]
if $side == 0
 $chosen = $left
else
 $chosen = $right
endif
)ini";
 auto probe=loaded({{"",ini}});
 using Outcome=Engine::KeyResult;
 CHECK(probe.appKey(probe.keys.front(),Engine::KeyInput::Press,-1,40));
 probe.frame(0);
 probe.sampleKeyGuards=true;
 CHECK(probe.appKey(probe.keys[1],Engine::KeyInput::Select,2,41));
 probe.frame(0.01);
 auto snapshot=probe.keyStates();
 CHECK(snapshot[0].available==1&&snapshot[1].available==0&&snapshot[1].choices==3);
 {
  std::string cycle="[Constants]\nglobal $style=0\n[KeyLarge]\ntype=cycle\nkey=5\n$style=0";
  for(int i=1;i<=4096;++i)cycle+=","+std::to_string(i);
  auto large=loaded({{"",cycle+"\n"}});
  CHECK(large.keyStates().front().choices==4097);
  CHECK(large.appKey(large.keys.front(),Engine::KeyInput::Select,4096,1));
  large.frame(0);
  CHECK(large.keyStates().front().current==4096);
 }
 CHECK(probe.appSeq==41&&probe.appResult==Outcome::Blocked);
 CHECK(probe.appKey(probe.keys.front(),Engine::KeyInput::Press,-1,42));
 probe.frame(0.02);
 CHECK(probe.appResult==Outcome::Applied);
 CHECK(!probe.appKey(probe.keys.front(),Engine::KeyInput::Select,99,43)&&probe.appResult==Outcome::Rejected);
 auto app=loaded({{"",ini}}),keyboard=loaded({{"",ini}});
 using In=Engine::KeyInput;
 double time=0;
 const auto step=[&](In action){
  CHECK(app.appKey(app.keys.front(),action));
  Buttons buttons;buttons.set(action==In::Back?162:164);buttons.set('9');
  keyboard.physicalInput(buttons,time);keyboard.physicalInput({},time);
  for(int i=0;i<2;i++){time+=0.01;app.frame(time);keyboard.frame(time);}
  for(const auto* name:{"$first","$left","$right","$other","$chosen"})CHECK_EQ(var(app,name),var(keyboard,name));
 };
 step(In::Press);
 CHECK_EQ(var(app,"$first"),0.f);CHECK_EQ(var(app,"$left"),2.f);CHECK_EQ(var(app,"$right"),7.f);
 step(In::Press);
 CHECK_EQ(var(app,"$left"),3.f);CHECK_EQ(var(app,"$right"),7.f);
 app.globals["$side"].value=keyboard.globals["$side"].value=1;
 step(In::Press);
 CHECK_EQ(var(app,"$left"),3.f);CHECK_EQ(var(app,"$chosen"),8.f);
 step(In::Back);
 CHECK_EQ(var(app,"$chosen"),7.f);CHECK_EQ(var(app,"$other"),0.f);
 CHECK(app.appKey(app.keys.front(),In::Select,2));app.frame(time+=0.01);
 CHECK_EQ(var(app,"$left"),3.f);CHECK_EQ(var(app,"$right"),7.f);
 // Multiple files can share a shortcut. A bundled library's independently
 // routed key and a direct numeric choice must not take part in that step.
 Engine files;
 files.load({{"","[Constants]\nglobal $a = -1\n[KeyA]\nkey = H\ntype = cycle\n$a = 1,2\n"},
             {"parts.ini","namespace = Parts\n[Constants]\nglobal $b = -1\n[KeyB]\nkey = H\nkey = VK_H\ntype = cycle\n$b = 5,6\n"},
             {"common.ini","namespace = Common\n[Constants]\nglobal $c = 0\n[KeyC]\nkey = H\n$c = 1\n",true}},true);
 files.start();
 const auto a=std::find_if(files.keys.begin(),files.keys.end(),[](const auto& k){return k.ns.empty();});
 CHECK(a!=files.keys.end());if(a==files.keys.end())return;
 CHECK(files.appKey(*a,In::Select,1));files.frame(0);
 CHECK_EQ(var(files,"$a"),2.f);CHECK_EQ(files.global("$b","Parts")->value,-1.f);
 CHECK(files.appKey(*a,In::Press));files.frame(0.01);
 CHECK_EQ(var(files,"$a"),1.f);CHECK_EQ(files.global("$b","Parts")->value,5.f);
 CHECK_EQ(files.global("$c","Common")->value,0.f);
}

static void physicalInput(){
 const std::string ini="[Constants]\nglobal $menu = 0\nglobal $style = 0\nglobal $drag = 0\nglobal $saved = 0\nglobal $slider = 0\n"
  "[Present]\nif $drag\n $slider = cursor_x\nendif\n"
  "[KeyMenu]\nkey = alt h\ntype = toggle\n$menu = 1\n"
  "[KeyStyle]\nkey = no_modifiers h\nback = VK_XBUTTON1\ntype = cycle\n$style = 0,1,2\n"
  "[KeyDrag]\nkey = VK_LBUTTON\ntype = hold\ncondition = $menu == 1\n$drag = 1\n"
  "[KeyDelayed]\nkey = VK_F10\ndelay = 100\n$saved = 1\n";
 auto engine=loaded({{"",ini}}), unity=loaded({{"",ini}});
 ms::UiInput input;
 uint64_t seen=0,unitySeen=0;
 ms::UiInput::Layout layout;
 const auto frame=[&](Engine& e,uint64_t& revision,double seconds){
  const auto current=input.frame(revision);
  current.pointer.apply(e,1920,1080);current.dispatch(e);e.frame(seconds);
 };
 input.window(960,540,240);
 input.motion(384,294,360,270,true,true);
 input.key(164,true);input.key('H',true);input.key('H',true);input.key('H',false);input.key(164,false);
 frame(engine,seen,0);frame(unity,unitySeen,0);
 CHECK_EQ(var(engine,"$menu"),1.f);CHECK_EQ(var(unity,"$menu"),1.f);CHECK_EQ(var(engine,"$style"),0.f);
 CHECK_EQ(engine.host["cursor_x"],0.375f);CHECK_EQ(engine.host["cursor_y"],0.5f);
 CHECK_EQ(engine.host["cursor_screen_x"],384.f);CHECK_EQ(engine.host["cursor_window_x"],360.f);
 CHECK_EQ(engine.host["res_width"],1920.f);CHECK_EQ(engine.host["cursor_showing"],1.f);
 CHECK_EQ(engine.host["effective_dpi"],240.f);
 input.key('H',true);frame(engine,seen,0.01);frame(engine,seen,0.02);CHECK_EQ(var(engine,"$style"),1.f);
 input.key('H',false);input.key(5,true);input.key(5,false);frame(engine,seen,0.03);CHECK_EQ(var(engine,"$style"),0.f);
 input.position(layout);input.captureIfCurrent(layout,{{0.4f,0.5f,0.7f,0.9f}});
 CHECK(!input.motion(384,294,360,270,false,false));
 CHECK(input.motion(604,444,580,420,false,false));
 CHECK(!input.motion(24,24,0,0,false,false,true));
 CHECK_EQ(input.position(layout).x,580.f);
 input.key(1,true);frame(engine,seen,0.04);CHECK_EQ(var(engine,"$drag"),1.f);CHECK_EQ(engine.host["cursor_showing"],0.f);
 CHECK(!input.motion(744,444,720,420,false,false));
 frame(engine,seen,0.045);CHECK_EQ(var(engine,"$slider"),0.75f);
 input.key(1,false);
 frame(engine,seen,0.046);
 input.motion(504,444,480,420,true,true);
 frame(engine,seen,0.047);CHECK_EQ(var(engine,"$slider"),0.75f);
 input.key(1,true);
 frame(engine,seen,0.048);CHECK_EQ(var(engine,"$drag"),1.f);
 input.reset();input.captureIfCurrent(layout,{{0.f,0.f,1.f,1.f}});frame(engine,seen,0.05);
 CHECK_EQ(var(engine,"$drag"),0.f);CHECK(!engine.host.count("cursor_x"));
 CHECK(!input.motion(604,444,580,420,false,false));
 input.motion(384,294,360,270,true,true);
 input.position(layout);input.captureIfCurrent(layout,{{0.4f,0.5f,0.7f,0.9f}});
 input.window(1920,1080);frame(engine,seen,0.06);CHECK(!engine.host.count("cursor_x"));
 input.captureIfCurrent(layout,{{0.f,0.f,1.f,1.f}});
 CHECK(!input.motion(604,444,580,420,false,false));
 input.position(layout);input.captureIfCurrent(layout,{},{{{0.5f,0.5f,0.7f,0.8f},77,2}});
 CHECK(!input.motion(384,294,360,270,false,false,true));
 CHECK(input.motion(1200,650,1200,650,false,false,true));
 input.key(1,true);input.key(1,false);
 const auto action=input.takeAction();CHECK(action&&action->target==77&&action->action==2);
 frame(engine,seen,0.07);CHECK_EQ(var(engine,"$drag"),0.f);
 input.window(1920,1080,420,{80,24,24,0});
 input.captureIfCurrent(layout,{},{{{0.5f,0.5f,0.7f,0.8f},77,2}});
 CHECK(!input.motion(1200,650,1200,650,false,false,true));
 Buttons buttons;buttons.set(121);
 engine.physicalInput(buttons,10);engine.frame(10);CHECK_EQ(var(engine,"$saved"),0.f);
 engine.physicalInput(buttons,10.2);engine.frame(10.2);CHECK_EQ(var(engine,"$saved"),1.f);
}

// TextureOverride: hash plus draw context (match_first_index), sorted by match_priority then section name;
// filter_index and the texture filter values (CommandList.cpp process_texture_filter); checktextureoverride inside
// a mod's own list.
static void matching(){
 Engine e=loaded({{"","[Constants]\nglobal $order = 0\nglobal $inner = 0\nglobal $f0 = 0\nglobal $f1 = 0\nglobal $f2 = 0\nglobal $f3 = 0\n"
  "[TextureOverrideB_Body]\nhash = aaaa0001\nmatch_first_index = 100\n$order = $order * 10 + 2\n[TextureOverrideA_All]\nhash = aaaa0001\n$order = $order * 10 + 1\n"
  "[TextureOverrideC_Head]\nhash = aaaa0001\nmatch_first_index = 0\n$order = $order * 10 + 3\n[TextureOverrideZ]\nhash = aaaa0001\nmatch_priority = -1\n$order = $order * 10 + 9\n"
  "[TextureOverrideTex]\nhash = bbbb0001\nfilter_index = 7\n[TextureOverrideTex2]\nhash = bbbb0002\n"
  "[TextureOverrideFilter]\nhash = cccc0001\n$f0 = ps-t0\n$f1 = ps-t1 === -0.0\n$f2 = ps-t2\n$f3 = ps-t3\ncheckTextureOverride = ps-t4\n[TextureOverrideInner]\nhash = dddd0001\n$inner = 1\n"}});
 e.draw(drawOf({{"ib",Ref::game(0xaaaa0001)}},{"ib"},{{"first_index",100}}));CHECK_EQ(var(e,"$order"),912.0f);
 e.globals["$order"].value=0;e.draw(drawOf({{"ib",Ref::game(0xaaaa0001)}},{"ib"},{{"first_index",0}}));CHECK_EQ(var(e,"$order"),913.0f);
 e.globals["$order"].value=0;e.draw(drawOf({{"ib",Ref::game(0xaaaa0001)}},{"ib"}));CHECK_EQ(var(e,"$order"),91.0f);   // no first_index known: draw matches fail, reported
 CHECK(count(e,Diagnostic::Limitation,"match_first_index")>=1);
 e.draw(drawOf({{"ib",Ref::game(0xcccc0001)},{"ps-t0",Ref::game(0xbbbb0001)},{"ps-t2",Ref::game(0x12345678)},{"ps-t3",Ref::game(0xbbbb0002)},{"ps-t4",Ref::game(0xdddd0001)}},{"ib"}));
 CHECK_EQ(var(e,"$f0"),7.0f);CHECK_EQ(var(e,"$f1"),1.0f);CHECK_EQ(var(e,"$f2"),0.0f);CHECK_EQ(var(e,"$f3"),1.0f);CHECK_EQ(var(e,"$inner"),1.0f);}

// What a draw selects, and the game-side session asking for an update only when that changes.
// AfterDraw runs the post lists of what each checked slot holds after the pre lists: a slot rebound to a mod
// resource matches nothing (the core's model of upstream, where mod resources carry no tracked hash; unverified).
static void postRematch(){
 // A packed draw may finish with only MOD slots. A remaining live game
 // binding must still run its post commands on a separate binding snapshot.
 {
  auto engine=loaded({{"","[ResourceA]\nfilename = a.ib\n[TextureOverrideMesh]\nhash = 11111111\nib = ResourceA\n"
                            "[TextureOverridePost]\nhash = 22222222\npost ib = null\npost draw = 3,0\n"}});
  auto draw=drawOf({{"ib",Ref::game(0x11111111)}},{"ib","ps-t0"});
  draw.live=draw.packedMaterials=true;
  auto onlyMod=engine.draw(draw);
  CHECK(onlyMod.bindings.at("ib").kind==Ref::Mod&&onlyMod.draws.empty());
  CHECK(count(engine,Diagnostic::Notice,"没有可追踪的 hash")==1);
  draw.bindings["ps-t0"]=Ref::game(0x22222222);
  auto mixed=engine.draw(draw);
  CHECK(mixed.bindings.at("ib").kind==Ref::Mod&&mixed.draws.size()==1);
  CHECK(!mixed.draws.empty()&&mixed.draws.front().bindings.at("ib").kind==Ref::Null);
 }
 Engine e=loaded({{"","[Constants]\nglobal $post = 0\nglobal $post2 = 0\n[ResourceA]\nfilename = a.ib\n"
  "[TextureOverrideRebind]\nhash = f0000001\nib = ResourceA\npost $post = 1\n[TextureOverrideKeep]\nhash = f0000002\npost $post2 = 1\n"}});
 e.draw(drawOf({{"ib",Ref::game(0xf0000001)}},{"ib"}));CHECK_EQ(var(e,"$post"),0.0f);CHECK(count(e,Diagnostic::Notice,"没有可追踪的 hash")>=1);
 e.draw(drawOf({{"ib",Ref::game(0xf0000002)}},{"ib"}));CHECK_EQ(var(e,"$post2"),1.0f);}

static void selection(){
 Engine e=loaded({{"Mods\\S\\s.ini","[Constants]\nglobal $sel = 0\n[ResourceA]\nfilename = a.buf\n[ResourceB]\nfilename = b.buf\n[ResourceSave]\n"
  "[TextureOverrideSel]\nhash = eeee0001\nif $sel == 0\n vb0 = ResourceA\nelse\n vb0 = ResourceB\nendif\nResourceSave = ref ps-t0\nps-t1 = ResourceSave\nhandling = skip\ndrawindexed = auto\n"}});
 DrawInfo d=drawOf({{"ib",Ref::game(0xeeee0001)},{"ps-t0",Ref::game(0x12345678)}},{"ib"});
 auto r=e.draw(d);CHECK(r.skip);CHECK(r.matched==std::vector<std::string>({"TextureOverride\\Mods\\S\\s.ini\\Sel"}));CHECK_EQ(r.draws.size(),size_t(1));CHECK(r.draws[0].automatic);
 CHECK_EQ(describe(e,r.draws[0].bindings["vb0"]),std::string("ResourceA"));CHECK_EQ(describe(e,r.bindings["ps-t1"]),std::string("game:12345678"));
 Session s(e);
 CHECK_EQ(s.tick({{"sel",d}},0.0).size(),size_t(1));CHECK_EQ(s.tick({{"sel",d}},0.1).size(),size_t(0));
 e.globals["$\\mods\\s\\s.ini\\sel"].value=1;auto changed=s.tick({{"sel",d}},0.2);CHECK_EQ(changed.size(),size_t(1));
 CHECK(s.last["sel"].bindings["vb0"]=="ResourceB");
 ImportScan scan(e);CHECK_EQ(scan.resources.size(),size_t(3));CHECK(!scan.finiteStates);   // ResourceSave = ref ps-t0: what it holds is the game's
 bool game=false;for(auto& r:scan.reasons)game|=r.find("使用了游戏资源")!=std::string::npos;CHECK(game);}

// An outfit set a key cycles: three styles with consecutive file names and a drawindexed each. It is finite (every
// write is a key value or a constant), so the importer may prepare all three; nothing about it is an animation.
static void outfits(){
 std::ostringstream o;o<<"[Constants]\nglobal persist $dress = 0\n[KeyDress]\nkey = VK_RIGHT\ntype = cycle\n$dress = 0,1,2\n[TextureOverrideBody]\nhash = 0b0d0001\nhandling = skip\n";
 for(int i=0;i<3;i++)o<<(i?"else if":"if")<<" $dress == "<<i<<"\n ib = ResourceBodyIB."<<i<<"\n drawindexed = 3000,"<<i*3000<<",0\n";
 o<<"endif\n";for(int i=0;i<3;i++)o<<"[ResourceBodyIB."<<i<<"]\nfilename = Body"<<i<<".ib\n";
 Engine e=loaded({{"Mods\\Dress\\dress.ini",o.str()}});ImportScan scan(e);
 CHECK(scan.finiteStates);CHECK_EQ(scan.states,uint64_t(3));CHECK(scan.vars["$\\mods\\dress\\dress.ini\\dress"].finite);CHECK_EQ(scan.resources.size(),size_t(3));
 Session s(e);DrawInfo d=drawOf({{"ib",Ref::game(0x0b0d0001)}},{"ib"});
 CHECK_EQ(s.tick({{"body",d}},0).size(),size_t(1));for(int i=1;i<10;i++)CHECK_EQ(s.tick({{"body",d}},i/60.0).size(),size_t(0));   // no key: no update
 e.keyDown("KeyDress");s.tick({{"body",d}},0.2);CHECK_EQ(s.tick({{"body",d}},0.3).size(),size_t(1));CHECK(s.last["body"].draws[0].find("ResourceBodyIB.1")!=std::string::npos);
 CHECK_EQ(e.persistent().at("$\\mods\\dress\\dress.ini\\dress"),1.0f);CHECK(e.persistDirty);
 Engine again;again.load({{"Mods\\Dress\\dress.ini",o.str()}});again.start(e.persistent());CHECK_EQ(var(again,"$\\mods\\dress\\dress.ini\\dress"),1.0f);}

// ImportScan: which variables what is drawn depends on, and whether their values are a fixed set. Through if
// conditions, draw arguments, assignments from other variables and the ifs around them, locals; a counter, the
// clock, random() and a texture filter are not finite.
static ImportScan scanOf(const std::string& ini){Engine e=loaded({{"Mods\\S\\s.ini",ini}});return ImportScan(e);}
static bool reason(const ImportScan& s,const std::string& text){for(auto& r:s.reasons)if(r.find(text)!=std::string::npos)return true;return false;}
static void finiteness(){
 const std::string head="[Constants]\nglobal $a = 0\nglobal $b = 0\nglobal $n = 3\nglobal $t = 0\n[ResourceA]\nfilename = a.ib\n[ResourceB]\nfilename = b.ib\n";
 std::string k="\\mods\\s\\s.ini\\";
 // A draw count read straight from a variable that a key sets: finite, its values are the key's and the initial one.
 {auto s=scanOf(head+"[KeyN]\nkey = 1\ntype = cycle\n$n = 3,6\n[TextureOverrideP]\nhash = 1\nhandling = skip\nib = ResourceA\ndrawindexed = $n,0,0\n");
  CHECK(s.finiteStates);CHECK(s.vars["$"+k+"n"].readByDraws);CHECK(s.vars["$"+k+"n"].values==std::set<float>({3,6}));CHECK_EQ(s.states,uint64_t(2));}
 // $b decides the draw; Present copies $a + 1 into $b under if $t: $a and $t become draw variables too.
 {auto s=scanOf(head+"[KeyA]\nkey = 1\ntype = cycle\n$a = 0,1,2\n[KeyT]\nkey = 2\ntype = toggle\n$t = 1\n[Present]\nif $t\n $b = $a + 1\nendif\n"
   "[TextureOverrideP]\nhash = 1\nif $b == 2\n ib = ResourceB\nendif\n");
  CHECK(s.finiteStates);CHECK(s.vars["$"+k+"a"].readByDraws);CHECK(s.vars["$"+k+"t"].readByDraws);CHECK(s.vars["$"+k+"b"].values==std::set<float>({0,1,2,3}));CHECK_EQ(s.states,uint64_t(3*2*4));}
 // A local that carries a value into the draw decision.
 {auto s=scanOf(head+"[KeyA]\nkey = 1\ntype = cycle\n$a = 0,1\n[CommandListPick]\nlocal $pick\n$pick = $a * 2\nif $pick == 2\n ib = ResourceB\nendif\n[TextureOverrideP]\nhash = 1\nrun = CommandListPick\n");
  auto& pick=s.vars["CommandList\\Mods\\S\\s.ini\\Pick local $pick"];CHECK(s.finiteStates);CHECK(pick.readByDraws);CHECK(pick.values==std::set<float>({0,2}));}
 // A counter, even one that wraps: not provable here, so not finite.
 {auto s=scanOf(head+"[Present]\nif $a < 20\n $a = $a + 1\nelse\n $a = 0\nendif\n[TextureOverrideP]\nhash = 1\nif $a == 3\n ib = ResourceB\nendif\n");
  CHECK(!s.finiteStates);CHECK(!s.vars["$"+k+"a"].finite);CHECK(reason(s,"可能是计数器"));}
 // The clock, random() and a texture filter make the decision depend on what is outside the mod.
 {auto s=scanOf(head+"[Present]\n$b = time\n[TextureOverrideP]\nhash = 1\nif $b > 5\n ib = ResourceB\nendif\n");CHECK(!s.finiteStates);CHECK(reason(s,"读取了 time"));}
 {auto s=scanOf(head+"[Present]\n$b = random(3)\n[TextureOverrideP]\nhash = 1\nif $b > 1\n ib = ResourceB\nendif\n");CHECK(!s.finiteStates);CHECK(reason(s,"random()"));}
 {auto s=scanOf(head+"[TextureOverrideP]\nhash = 1\nif ps-t0 == 1\n ib = ResourceB\nendif\n");CHECK(!s.finiteStates);CHECK(reason(s,"贴图过滤 ps-t0"));}
 // A transition passes through values in between.
 {auto s=scanOf(head+"[KeyA]\nkey = 1\n$a = 1\ntransition = 100\n[TextureOverrideP]\nhash = 1\nif $a == 1\n ib = ResourceB\nendif\n");CHECK(!s.finiteStates);CHECK(reason(s,"transition"));}
 // A variable only Present uses (not what is drawn) does not count.
 {auto s=scanOf(head+"[Present]\n$t = $t + 1\n[KeyA]\nkey = 1\ntype = cycle\n$a = 0,1\n[TextureOverrideP]\nhash = 1\nif $a == 1\n ib = ResourceB\nendif\n");CHECK(s.finiteStates);CHECK(!s.vars["$"+k+"t"].readByDraws);CHECK_EQ(s.states,uint64_t(2));}
 // A long else-if chain (a merged animation's frame lists): every branch is reached, once; walking every path is
 // exponential in the chain's length and never finishes.
 {std::ostringstream o;o<<head<<"[KeyA]\nkey = 1\ntype = cycle\n$a = ";for(int i=0;i<64;i++)o<<(i?",":"")<<i;o<<"\n[CommandListPick]\n";
  for(int i=0;i<64;i++)o<<(i?"else if":"if")<<" $a == "<<i<<"\n ib = ResourceF"<<i<<"\n";
  o<<"endif\n[TextureOverrideP]\nhash = 1\nrun = CommandListPick\n[TextureOverrideQ]\nhash = 2\nrun = CommandListPick\n";for(int i=0;i<64;i++)o<<"[ResourceF"<<i<<"]\nfilename = f"<<i<<".ib\n";
  auto s=scanOf(o.str());CHECK(s.finiteStates);CHECK_EQ(s.states,uint64_t(64));CHECK_EQ(s.resources.size(),size_t(64));CHECK_EQ(s.bindings.size(),size_t(64));}
 // Deeper than the scan follows: refused with a reason, never cut short as if the rest did not exist.
 {std::ostringstream o;o<<head<<"[TextureOverrideP]\nhash = 1\n";for(int i=0;i<1100;i++)o<<(i?"else if":"if")<<" $a == "<<i<<"\n ib = ResourceA\n";o<<"endif\n";
  auto s=scanOf(o.str());CHECK(!s.finiteStates);CHECK(reason(s,"嵌套过深"));}
 // A list reached under different conditions keeps both: the write in CommandListSet depends on $c and on $d.
 {std::string h=head;h.replace(h.find("[ResourceA]"),0,"global $c = 0\nglobal $d = 0\n");auto s=scanOf(h+"[KeyC]\nkey = 1\ntype = toggle\n$c = 1\n[KeyD]\nkey = 2\ntype = toggle\n$d = 1\n"
   "[Present]\nif $d\n run = CommandListSet\nendif\nif $c\n run = CommandListSet\nendif\n[CommandListSet]\n$b = 1\n[TextureOverrideP]\nhash = 1\nif $b == 1\n ib = ResourceB\nendif\n");
  CHECK(s.finiteStates);CHECK(s.vars["$"+k+"c"].readByDraws);CHECK(s.vars["$"+k+"d"].readByDraws);CHECK(s.vars["$"+k+"b"].values==std::set<float>({0,1}));}
 // What is drawn repeats for 100 frames, then a counter opens a new branch: the repetition is no proof of a cycle,
 // and the scan does not take the counter for finite.
 {std::string ini=head+"[Present]\n$t = $t + 1\n[TextureOverrideP]\nhash = 1\nif $t > 100\n ib = ResourceB\nelse\n ib = ResourceA\nendif\n";
  Engine e=loaded({{"Mods\\S\\s.ini",ini}});Session run(e);std::vector<Session::Pass> passes{{"p",drawOf({{"ib",Ref::game(1)}},{"ib"})}};
  std::map<std::string,Session::Selection> sel;std::set<std::string> early;
  for(int f=0;f<100;f++){run.tick(passes,f/60.0,&sel);early.insert(sel["p"].bindings["ib"]);}
  CHECK_EQ(early.size(),size_t(1));
  for(int f=100;f<103;f++)run.tick(passes,f/60.0,&sel);
  CHECK(sel["p"].bindings["ib"]!=*early.begin());
  ImportScan scan(e);CHECK(!scan.finiteStates);CHECK(!scan.vars["$"+k+"t"].finite);CHECK(reason(scan,"可能是计数器"));}}

// The Present frame loop of a merged GIMI animation (as in the uploaded Traveler MOD, three frames here), run by
// the core and by the old path (model.hpp FrameLoop with the values the old converter extracts), side by side.
static std::string animationIni(const char* speed,int frames){std::ostringstream o;
 o<<"[Constants]\nglobal $speed = "<<speed<<"\nglobal $frameStart = 0\nglobal $frameEnd = "<<frames-1<<"\nglobal $swapvar = 0\nglobal $auxTime = 0\n"
  "[Present]\nif $auxTime % $speed == 0\n    if $swapvar < $frameEnd\n        $swapvar = $swapvar + 1\n    else\n        $swapvar = $frameStart\n    endif\nendif\npost $auxTime=$auxTime+1\n"
  "[TextureOverridePosition]\nhash = 8239be13\nrun = CommandListPosition\n[TextureOverrideIB]\nhash = e7612ed8\nhandling = skip\ndrawindexed = auto\n"
  "[TextureOverrideHead]\nhash = e7612ed8\nmatch_first_index = 0\nrun = CommandListHead\n[CommandListPosition]\n";
 for(int i=0;i<frames;i++)o<<(i?"else if":"if")<<" $swapvar == "<<i<<"\n\tvb0 = ResourcePosition."<<i<<"\n";
 o<<"endif\n[CommandListHead]\n";
 for(int i=0;i<frames;i++)o<<(i?"else if":"if")<<" $swapvar == "<<i<<"\n\tib = ResourceHeadIB."<<i<<"\n\tps-t0 = ResourceHeadDiffuse."<<i<<"\n";
 o<<"endif\n";
 for(int i=0;i<frames;i++)o<<"[ResourcePosition."<<i<<"]\ntype = Buffer\nstride = 40\nfilename = .\\f"<<i<<"\\Position.buf\n[ResourceHeadIB."<<i<<"]\ntype = Buffer\nformat = DXGI_FORMAT_R32_UINT\nfilename = .\\f"<<i<<"\\Head.ib\n[ResourceHeadDiffuse."<<i<<"]\nfilename = .\\f"<<i<<"\\HeadDiffuse.dds\n";
 return o.str();}
static void animation(){
 for(const char* speed:{"0.5","1","2","3","0.3"}){const int frames=3;Engine e=loaded({{"Mods\\Anim\\Anim.ini",animationIni(speed,frames)}});Session s(e);
  ms::AnimationSpec spec;spec.variable="$swapvar";spec.first=0;spec.last=frames-1;spec.step=1;spec.initial=0;spec.counter=0;spec.period=std::strtof(speed,nullptr);spec.counterStep=1;
  for(int i=0;i<frames;i++){ms::AnimationFrame f;f.value=i;spec.frames.push_back(f);}
  ms::FrameLoop old(spec);old.tick(0);
  DrawInfo skin=drawOf({{"vb0",Ref::game(0x8239be13)}},{"vb0"}),head=drawOf({{"ib",Ref::game(0xe7612ed8)}},{"ib"},{{"first_index",0}});
  int mismatches=0;
  for(uint32_t tick=1;tick<=200;tick++){std::map<std::string,Session::Selection> sel;s.tick({{"skin",skin},{"head",head}},tick/60.0,&sel);
   int frame=old.spec.frames[old.current].value;std::string n=std::to_string(frame);
   bool same=sel["skin"].bindings["vb0"]=="ResourcePosition."+n&&sel["head"].draws.size()==1&&sel["head"].draws[0].find("ib=ResourceHeadIB."+n)!=std::string::npos
    &&sel["head"].draws[0].find("ps-t0=ResourceHeadDiffuse."+n)!=std::string::npos;
   if(!same&&mismatches++<3)std::cerr<<"speed "<<speed<<" tick "<<tick<<": old frame "<<frame<<", core "<<sel["skin"].bindings["vb0"]<<"\n";
   old.tick(tick);}
  CHECK_EQ(mismatches,0);
  ImportScan scan(e);CHECK(!scan.finiteStates);CHECK(!scan.vars["$\\mods\\anim\\anim.ini\\swapvar"].finite);CHECK_EQ(scan.resources.size(),size_t(3*frames));}}

// The rehearsal of a Present program (converter side): frames, the order without input, keys, and what it refuses.
static Rehearsal rehearse(const std::string& ini,Rehearsal::Limits lim={}){Engine e=loaded({{"Mods\\R\\r.ini",ini}});return Rehearsal(e,"Mods\\R\\r.ini",lim);}
static bool says(const Rehearsal& r,const std::string& part){if(r.reason.find(part)!=std::string::npos)return true;std::cerr<<"rehearsal: expected \""<<part<<"\", got \""<<r.reason<<"\"\n";return false;}
static void rehearsal(){
 const std::string draws="[TextureOverrideP]\nhash = 1\nif $f == 0\n ib = ResourceA\nelse if $f == 1\n ib = ResourceB\nelse\n ib = ResourceC\nendif\n[ResourceA]\nfilename = a.ib\n[ResourceB]\nfilename = b.ib\n[ResourceC]\nfilename = c.ib\n";
 // The merged GIMI loop, as the old FrameLoop plays it, Present by Present; the clock counter is kept as its phase.
 for(const char* speed:{"0.5","1","2","3"}){std::string ini=animationIni(speed,3);auto r=rehearse(ini);CHECK(r.ok);if(!r.ok){std::cerr<<r.reason<<"\n";continue;}
  CHECK_EQ(r.frames.size(),size_t(3));CHECK(r.phases.size()==1&&r.phases[0].var=="$\\mods\\r\\r.ini\\auxtime");
  ms::AnimationSpec spec;spec.variable="$swapvar";spec.first=0;spec.last=2;spec.step=1;spec.initial=0;spec.counter=0;spec.period=std::strtof(speed,nullptr);spec.counterStep=1;
  for(int i=0;i<3;i++){ms::AnimationFrame f;f.value=i;spec.frames.push_back(f);}ms::FrameLoop old(spec);old.tick(0);
  for(uint32_t t=0;t<60;t++){size_t at=t<r.sequence.size()?t:r.loop+(t-r.loop)%(r.sequence.size()-r.loop);CHECK_EQ(r.frames[r.sequence[at]].at("$swapvar"),old.spec.frames[old.current].value);old.tick(t+1);}}
 // A period that is not a 1/1024 step: the counter is not a phase here, and its full value never repeats.
 {auto r=rehearse(animationIni("0.3",3),{4096,4096,64,3000,64ull<<20});CHECK(!r.ok&&says(r,"在 4096 次 Present 内没有重复")&&says(r,"auxtime"));}
 // Back and forth (not the pattern the converter matches): 0 1 2 1, then the start state again.
 {auto r=rehearse("[Constants]\nglobal $f = 0\nglobal $dir = 1\n[Present]\n$f = $f + $dir\nif $f >= 2\n $dir = -1\nendif\nif $f <= 0\n $dir = 1\nendif\n"+draws);CHECK(r.ok);
  std::vector<int> shown;for(auto i:r.sequence)shown.push_back(r.frames[i].at("$f"));CHECK(shown==std::vector<int>({0,1,2,1}));CHECK_EQ(r.loop,size_t(0));CHECK(r.keys.empty()&&r.keyFrames==0);}
 // What is drawn repeats for 100 Presents, then a counter opens another branch: refused, not cut short.
 {auto r=rehearse("[Constants]\nglobal $t = 0\nglobal $f = 0\n[Present]\n$t = $t + 1\nif $t > 100\n $f = 1\nendif\n"+draws,{1000,4096,64,3000,64ull<<20});
  CHECK(!r.ok&&says(r,"在 1000 次 Present 内没有重复")&&says(r,"$\\mods\\r\\r.ini\\t"));}
 // A key the Present program does not touch: its frames come from key presses only.
 {auto r=rehearse("[Constants]\nglobal $f = 0\nglobal $blink = 0\n[KeyF]\nkey = 1\ntype = cycle\n$f = 0,1,2\n[Present]\nif $blink == 0\n $blink = 1\nelse\n $blink = 0\nendif\n"
   "[TextureOverrideQ]\nhash = 2\nif $blink == 1\n ps-t0 = ResourceA\nendif\n"+draws);CHECK(r.ok);
  CHECK_EQ(r.frames.size(),size_t(6));CHECK_EQ(r.sequence.size(),size_t(2));CHECK_EQ(r.loop,size_t(0));CHECK_EQ(r.keyFrames,size_t(4));CHECK(r.keys==std::vector<std::string>({"Key\\Mods\\R\\r.ini\\F"}));CHECK(!r.notes.empty());}
 // Refused: the clock, a condition on the clock, draws that change a draw variable (a global, a local), too many frames.
 {auto r=rehearse("[Constants]\nglobal $f = 0\n[Present]\n$f = time % 3\n"+draws);CHECK(!r.ok&&says(r,"依赖 MOD 自身变量以外的数据")&&says(r,"time"));}
 {auto r=rehearse("[Constants]\nglobal $f = 0\n[Present]\nif time > 5\n $f = 1\nendif\n"+draws);CHECK(!r.ok&&says(r,"所在条件依赖 MOD 自身变量以外的数据"));}
 {auto r=rehearse("[Constants]\nglobal $f = 0\n[Present]\n$f = 1\n[TextureOverrideZ]\nhash = 3\n$f = 2\n"+draws);CHECK(!r.ok&&says(r,"绘制过程中修改了 $\\mods\\r\\r.ini\\f"));}
 // A Present shader cannot be rehearsed, but game-dependent geometry can still be converted as outfits.
 {const std::string ini="[Constants]\nglobal $f = 0\n[Present]\nrun = CustomShaderHelp\n$f = 1\n";
  auto shaderOnly=rehearse(ini+draws);
  CHECK(!shaderOnly.ok&&!shaderOnly.external&&says(shaderOnly,"运行了自定义着色器"));
  auto driven=rehearse(ini+"[TextureOverrideZ]\nhash = 3\n$f = 2\n"+draws);
  CHECK(!driven.ok&&driven.external&&says(driven,"绘制过程中修改了 $\\mods\\r\\r.ini\\f"));}
 {auto r=rehearse("[Constants]\nglobal $g = 0\n[Present]\n$g = 1 - $g\n[CommandListPick]\nlocal $f\n$f = $g\nif $f == 1\n ib = ResourceA\nendif\n[TextureOverrideP]\nhash = 1\nrun = CommandListPick\n[ResourceA]\nfilename = a.ib\n");
  CHECK(!r.ok&&says(r,"绘制过程中修改了 CommandList\\Mods\\R\\r.ini\\Pick local $f"));}   // a local of a list the draws run
 {auto r=rehearse("[Constants]\nglobal $f = 0\n[Present]\nif $f < 99\n $f = $f + 1\nelse\n $f = 0\nendif\n"+draws);CHECK(!r.ok&&says(r,"不同的帧超过 64 个"));}}

static void namedPresets(){
 Engine e;
 e.load({{"mod.ini",R"ini(namespace = Mod
[Constants]
global $value = 1
global $trace = 0
global $allow = 0
[KeyAllow]
key = h
$allow = 1
[PresetA]
condition = $allow == 1
unique_triggers_required = 2
$value = 3 + 4
x105 = 2
run = CommandListLife
[PresetB]
$value = 9
release_transition = 200 * 5
[CommandListLife]
$trace = $trace * 10 + 1
post $trace = $trace * 10 + 2
[TextureOverrideA]
hash = a1111111
preset = A
[TextureOverrideB]
hash = a2222222
post preset = PresetA
[TextureOverrideC]
hash = a3333333
preset = B
[TextureOverrideD]
hash = a4444444
exclude_preset = A
[ShaderOverrideMissing]
post preset = PresetB
dump = ps-t0
)ini"}},true);
 e.start();
 const auto lookup=[&](const char* name){return e.global(name,"Mod")->value;};
 const auto draw=[&](uint32_t hash){return e.draw(drawOf({{"ib",Ref::game(hash)}},{"ib"}));};
 draw(0xa1111111);draw(0xa2222222);e.frame(0);
 CHECK_EQ(lookup("$value"),1.f);
 e.keyDown("KeyAllow");draw(0xa1111111);draw(0xa1111111);e.frame(0.1);
 CHECK_EQ(lookup("$value"),1.f);
 draw(0xa1111111);draw(0xa2222222);draw(0xa4444444);e.frame(0.2);
 CHECK_EQ(lookup("$value"),1.f);
 draw(0xa1111111);draw(0xa2222222);draw(0xa3333333);e.frame(0.3);
 CHECK_EQ(lookup("$value"),9.f);CHECK_EQ(e.params.at({105,'x'}),2.f);CHECK_EQ(lookup("$trace"),1.f);
 e.frame(0.4);CHECK_EQ(lookup("$trace"),12.f);CHECK_EQ(e.params.at({105,'x'}),0.f);
 e.frame(0.9);CHECK_EQ(lookup("$value"),5.f);
 e.frame(1.5);CHECK_EQ(lookup("$value"),1.f);
 DrawInfo live;live.live=true;live.shaderLists={"ShaderOverride\\Mod\\Missing"};
 CHECK(e.draw(live).unsupported);
 e.frame(2);CHECK_EQ(lookup("$value"),1.f);
}

static void resourcePools(){
 Engine e;
 e.load({{"",R"ini(
[PoolRing]
pool_size = 2
pool_variable_default_value = 3
pool_persist_variables = 1
[PoolCache]
pool_size = 2
pool_index_type = fifo
pool_expiration_timeout_frames = 1
[ResourceFirst]
[ResourceSecond]
[Constants]
global $id = 11
global $seen = 0
global $index = 0
global $ring = 0
global $identity = 0
[TextureOverrideWrite]
hash = a1111111
PoolCache[$id] = ref ResourceFirst
$PoolRing[-1] = $id
[TextureOverrideWriteSecond]
hash = a2222222
PoolCache[$id] = ref ResourceSecond
[TextureOverrideRead]
hash = a3333333
ps-t0 = ref PoolCache[$id] unless_null
$seen = $PoolRing[1]
$index = #PoolCache[$id]
$ring = #PoolRing
$identity = @PoolRing
[TextureOverrideRollback]
hash = a4444444
PoolCache[$id] = ref ResourceFirst
dump = ps-t0
[TextureOverrideResetVariable]
hash = a5555555
PoolRing[1] = ref ResourceFirst
)ini"}},true);
 e.start();
 const auto draw=[&](uint32_t hash){
  auto info=drawOf({{"ib",Ref::game(hash)},{"ps-t0",Ref::game(9)}},{"ib"});info.live=true;
  return e.draw(info);
 };
 const auto set=[&](float id){e.global("$id","")->value=id;};
 CHECK(draw(0xa3333333).bindings.at("ps-t0")==Ref::game(9));
 CHECK_EQ(var(e,"$seen"),3.f);CHECK_EQ(var(e,"$index"),-1.f);CHECK_EQ(var(e,"$ring"),2.f);
 CHECK(var(e,"$identity")>0);
 CHECK(!draw(0xa1111111).unsupported);
 CHECK(draw(0xa3333333).bindings.at("ps-t0")==Ref::mod("resourcefirst"));
 CHECK_EQ(var(e,"$seen"),11.f);CHECK_EQ(var(e,"$index"),0.f);
 set(22);draw(0xa2222222);CHECK_EQ(draw(0xa3333333).bindings.at("ps-t0").resource,"resourcesecond");
 CHECK_EQ(var(e,"$index"),1.f);
 set(33);CHECK(draw(0xa4444444).unsupported);CHECK(draw(0xa3333333).bindings.at("ps-t0")==Ref::game(9));
 set(11);CHECK_EQ(draw(0xa3333333).bindings.at("ps-t0").resource,"resourcefirst");
 set(33);draw(0xa2222222);set(11);CHECK(draw(0xa3333333).bindings.at("ps-t0")==Ref::game(9));
 set(33);e.frame(0.1);e.frame(0.2);CHECK(draw(0xa3333333).bindings.at("ps-t0")==Ref::game(9));
 CHECK_EQ(e.persistent().at("$poolring[1]"),11.f);
 draw(0xa5555555);
 CHECK_EQ(e.persistent().at("$poolring[1]"),3.f);
}

static void poolAliasesAndRanges(){
 Engine e;
 e.load({{"",R"ini(
[PoolItems]
pool_size = 2
pool_persist_variables = 1
[PoolAlias]
pool_size = 1
[PoolCopy]
pool_size = 1
[ResourceFirst]
[ResourceSecond]
[Constants]
global $same = 0
global $size = 0
global $value = 0
[TextureOverrideSetup]
hash = a1111111
PoolCopy[0] = ref ResourceSecond
PoolAlias = ref PoolItems
$PoolAlias[*] = 7
PoolAlias[1] = ref ResourceFirst
[TextureOverrideRead]
hash = a2222222
ps-t[3:4] = ref PoolAlias[-1:0] unless_null
$same = @PoolAlias === @PoolItems
$size = PoolAlias->size
$value = $PoolAlias[0]
[TextureOverrideCopy]
hash = a3333333
PoolCopy = copy_desc PoolItems
ps-t0 = ref PoolCopy[0]
ps-t1 = ref PoolItems[1]
$size = #PoolCopy
[TextureOverrideClear]
hash = a4444444
PoolAlias[*] = null
ps-t0 = ref PoolItems[1] unless_null
$value = $PoolAlias[0]
$PoolAlias[*] = null
PoolAlias = null
$same = @PoolAlias === @PoolItems
[TextureOverrideFailed]
hash = a5555555
PoolCopy = copy_desc PoolAlias
PoolItems[1] = ref ResourceFirst
dump = ps-t1
[TextureOverrideFetch]
hash = a6666666
PoolAlias = ref PoolItems
PoolAlias[0:1] = ref ps-t[3:4] unless_null
ps-t[5:6] = ref PoolItems[0:1]
)ini"}},true);
 e.start();
 const auto draw=[&](uint32_t hash){
  auto info=drawOf({{"ib",Ref::game(hash)},{"ps-t0",Ref::game(9)},
                    {"ps-t3",Ref::game(10)},{"ps-t4",Ref::game(11)}},{"ib"});
  info.live=true;return e.draw(info);
 };
 CHECK(!draw(0xa1111111).unsupported);
 auto read=draw(0xa2222222);
 CHECK_EQ(read.bindings.at("ps-t3").resource,"resourcefirst");
 CHECK(read.bindings.at("ps-t4")==Ref::game(11));
 CHECK_EQ(var(e,"$same"),1.f);CHECK_EQ(var(e,"$size"),2.f);CHECK_EQ(var(e,"$value"),7.f);
 CHECK_EQ(e.persistent().at("$poolitems[0]"),7.f);
 auto copy=draw(0xa3333333);
 CHECK_EQ(copy.bindings.at("ps-t0").resource,"resourcesecond");
 CHECK_EQ(copy.bindings.at("ps-t1").resource,"resourcefirst");
 CHECK_EQ(var(e,"$size"),2.f);
 CHECK(draw(0xa4444444).bindings.at("ps-t0")==Ref::game(9));
 CHECK_EQ(var(e,"$value"),7.f);CHECK_EQ(var(e,"$same"),0.f);
 CHECK_EQ(e.persistent().at("$poolitems[0]"),0.f);
 CHECK(draw(0xa5555555).unsupported);
 CHECK_EQ(e.pool("poolcopy","")->state.size,2u);
 CHECK(e.resourceBindings("poolitems").count(e.pool("poolitems","")->key(1))==0);
 const auto fetched=draw(0xa6666666);
 CHECK(fetched.bindings.at("ps-t5")==Ref::game(10));
 CHECK(fetched.bindings.at("ps-t6")==Ref::game(11));
}

static void nativeComputeReplay(){
 Engine e;
 e.load({{"",R"ini(
[ShaderOverrideCompute]
hash = 12345678
if draw_type == 9 && indirect_offset == 16
    handling = skip
    draw = from_caller
    draw = from_caller
endif
post draw = from_caller
[ShaderOverrideUnsafe]
hash = 87654321
cs-u0 = null
draw = from_caller
)ini"}},true);
 e.start();
 const auto& compute=*e.listSection("ShaderOverrideCompute","");
 CHECK(!observationCommands(compute)&&observationCommands(compute,true));
 DrawInfo call;call.live=true;call.call={{"draw_type",9},{"indirect_offset",16}};
 Engine::CallerReplay replay;
 CHECK(e.observe("ShaderOverrideCompute",call,false,&replay).empty());
 CHECK(replay.skip&&replay.count==2);
 CHECK(e.observe("ShaderOverrideCompute",call,true,&replay).empty());
 CHECK(!replay.skip&&replay.count==1);
 CHECK(!e.observe("ShaderOverrideUnsafe",call,false,&replay).empty());
}

static void indirectCommands(){
 {
  auto decimal=loaded({{"",R"ini(
[TextureOverrideDirect]
hash = a1111111
drawindexedinstanced = 7 / 2, 2.9, 1.5, -1.75, 0.25
dispatch = 7 / 2, 0x02, 0b1
)ini"}});
  auto call=drawOf({{"ib",Ref::game(0xa1111111)}},{"ib"});call.live=true;
  const auto out=decimal.draw(call);
  CHECK(!out.unsupported&&out.draws.size()==2);
  if(out.draws.size()==2){
   auto a=out.draws[0].explicitArguments();
   CHECK(a&&a->count==3&&a->instances==2&&a->first==1&&a->baseVertex==-1&&a->firstInstance==0);
   CHECK(out.draws[1].args==std::vector<float>({3,2,1}));
  }
 }
 Engine e;
 e.load({{"",R"ini(
[ResourceArguments]
[TextureOverrideBatch]
hash = a1111111
drawindexedinstancedindirect = ResourceArguments, 4
dispatchindirect = ResourceArguments, 4
cs-u0 = ref ResourceArguments
dispatch = 1, 1, 1
drawinstancedindirect = ResourceArguments, 4
[TextureOverrideInvalid]
hash = a2222222
drawinstancedindirect = ResourceArguments, 6
)ini"}},true);
 e.start();
 migoto::Ref buffer;buffer.kind=Ref::Buffer;buffer.buffer={11,12,0,24,4};
 e.customResources["resourcearguments"]=buffer;
 auto draw=drawOf({{"ib",Ref::game(0xa1111111)}},{"ib"});draw.live=true;
 draw.readCpuBuffer=[&](const Ref& ref,uint64_t offset)->std::optional<float>{
  const std::array<uint32_t,6> data{99,21,1,29,UINT32_MAX-1,3};
  if(ref!=buffer||offset%4||offset/4>=data.size())return {};
  float result;std::memcpy(&result,&data[offset/4],sizeof(result));return result;
 };
 const auto plan=e.draw(draw);
 CHECK(!plan.unsupported&&plan.draws.size()==4);
 if(plan.draws.size()==4){
  const auto args=plan.draws[0].explicitArguments();
  CHECK(args&&args->indexed&&args->count==21&&args->first==29&&args->baseVertex==-2&&args->firstInstance==3);
  CHECK(plan.draws[1].kind=="dispatch"&&plan.draws[1].indirect&&plan.draws[1].indirect->words);
  CHECK(plan.draws[3].indirect&&!plan.draws[3].indirect->words);
 }
 draw.bindings["ib"]=Ref::game(0xa2222222);
 CHECK(e.draw(draw).unsupported);
}

static void sampledDescriptionRules(){
 Engine e;
 e.load({{"",R"ini(
[Constants]
global $order = 0
[TextureOverrideHash]
hash = 11111111
$order = $order * 10 + 1
[TextureOverrideDescription]
match_type = Texture2D
match_width = 128
match_height = >= 64
match_array = 1
match_mips = != 1
match_priority = -5
$order = $order * 10 + 2
[TextureOverrideUnverified]
match_type = Texture2D
match_width = 128
match_format = R8_TYPELESS
$order = 99
[TextureOverrideFormat]
match_type = D3D11_RESOURCE_DIMENSION_TEXTURE2D
match_format = DXGI_FORMAT_R8G8B8A8_UNORM
match_width = >= 128
match_height = width / 2
match_msaa = 4
match_bind_flags = +shader_resource -render_target
match_priority = -6
$order = $order * 10 + 3
[TextureOverrideBuffer]
match_type = buffer
match_byte_width = 64
match_bind_flags = 0x2 / 0x3
match_first_index = >= 3
$order = $order * 10 + 4
)ini"}},true);
 e.start();
 auto draw=drawOf({{"ps-t0",Ref::game(0x11111111)}},{"ps-t0"});draw.live=true;
 draw.sampledShapes["ps-t0"]={128,64,1,3};
 e.draw(draw);CHECK_EQ(var(e,"$order"),12.f);
 draw.sampledShapes["ps-t0"].mips=1;
 e.draw(draw);CHECK_EQ(var(e,"$order"),121.f);
 draw.sampledShapes["ps-t0"].mips=3;draw.bindings.at("ps-t0").hashKnown=false;
 e.draw(draw);CHECK_EQ(var(e,"$order"),1212.f);
 draw.sampledShapes["ps-t0"]={128,64,1,3,2,1,4,28,0x08,0x68};
 e.global("$order","")->value=0;
 e.draw(draw);CHECK_EQ(var(e,"$order"),32.f);
 draw.sampledShapes["ps-t0"].bindFlags=0x28;
 e.draw(draw);CHECK_EQ(var(e,"$order"),322.f);
 auto indexed=drawOf({{"ib",Ref::game(0)}},{"ib"});indexed.live=true;indexed.bindings["ib"].hashKnown=false;
 indexed.bufferShapes["ib"]={64,0,2,7};indexed.call["first_index"]=3;
 e.draw(indexed);CHECK_EQ(var(e,"$order"),3224.f);
 indexed.call.erase("first_index");
 e.draw(indexed);CHECK_EQ(var(e,"$order"),3224.f);
 Engine shape;
 shape.load({{"",R"ini(
[Constants]
global $hit = 0
[TextureOverrideStride]
match_type = buffer
match_usage = default
match_cpu_access_flags = 0
match_misc_flags = +buffer_structured -buffer_allow_raw_views
match_stride = 16
match_byte_width = >= 64
filter_index = 7
$hit = $hit + 1
[TextureOverrideHeight]
match_type = texture2d
match_height = 64
match_msaa_quality = 0
$hit = $hit + 10
)ini"}},true);
 shape.start();
 shape.draw(draw);CHECK_EQ(var(shape,"$hit"),0.f);
 draw.sampledShapes["ps-t0"].samples=1;
 shape.draw(draw);CHECK_EQ(var(shape,"$hit"),10.f);
 indexed.bufferShapes["ib"].stride=16;
 shape.draw(indexed);CHECK_EQ(var(shape,"$hit"),10.f);
 auto& temp=indexed.bindings["ib"];
 temp.kind=Ref::Buffer;temp.buffer={8,9,0,64,16,0x40};temp.bufferLease=std::make_shared<int>(4);
 shape.draw(indexed);CHECK_EQ(var(shape,"$hit"),11.f);
 temp.buffer.misc=0x20;
 shape.draw(indexed);CHECK_EQ(var(shape,"$hit"),11.f);
 temp.buffer.misc=0x40;
 indexed.validBuffer=[](const Ref&){return false;};
 CHECK(shape.draw(indexed).unsupported);
 CHECK_EQ(var(shape,"$hit"),11.f);
 Engine flags;
 flags.load({{"",R"ini(
[Constants]
global $seen = 0
[TextureOverrideIndex]
match_bind_flags = index_buffer
match_index_count = > 6
$seen = $seen + 1
[TextureOverrideView]
match_type = texture2d
match_height = 64
match_bind_flags = shader_resource render_target
$seen = $seen + 10
)ini"}},true);
 flags.start();
 auto ib=drawOf({{"ib",Ref::game(0)}},{"ib"});ib.live=true;
 ib.bufferShapes["ib"]={64,0,2,7};ib.call["index_count"]=7;
 flags.draw(ib);CHECK_EQ(var(flags,"$seen"),0.f);
 ib.bufferShapes["ib"].knownBindFlags=0x8f;
 flags.draw(ib);CHECK_EQ(var(flags,"$seen"),1.f);
 ib.bufferShapes["ib"].bindFlags=3;
 flags.draw(ib);CHECK_EQ(var(flags,"$seen"),1.f);
 flags.draw(draw);CHECK_EQ(var(flags,"$seen"),1.f);
 draw.sampledShapes.at("ps-t0").knownBindFlags=0xe8;
 flags.draw(draw);CHECK_EQ(var(flags,"$seen"),11.f);
}

static void explicitPointerRegions(){
 Engine e;
 e.load({{"",R"ini(
[Constants]
global $open = 1
[Present]
if $open == 1
    ui_input_rect = 0.1, 0.2, 0.4, 0.3
    ui_input_rect = 0, 0, -1, 1
endif
)ini"}},true);
 e.start();
 DrawInfo present;present.presentGraphics=true;
 {
  DrawUndo undo;
  const auto planned=e.planPresentPre(present,undo);
  CHECK(!planned.unsupported&&planned.pointerRegions.size()==1);
  if(!planned.pointerRegions.empty()){CHECK_EQ(planned.pointerRegions.front()[2],0.4f);}
 }
 e.global("$open","")->value=0;
 DrawUndo undo;CHECK(e.planPresentPre(present,undo).pointerRegions.empty());
}

int main(){
 sharedOverridesAndRandom();
 namedPresets();
 resourcePools();
 poolAliasesAndRanges();
 nativeComputeReplay();
 indirectCommands();
 sampledDescriptionRules();
 explicitPointerRegions();
 publicTextOwnership();
 expressions();namespaces();conditions();prePost();customShaders();frameLimits();customShaderOutputs();shaderRegexSnapshots();shaderRegexHsvSnapshots();publicComponents();publicScope();sharedGpuRefs();storeBuffers();attachmentClearCommands();bufferOperations();conditionalScratch();writableFileBuffers();declaredBuffers();attachmentDescriptions();scopedViewport();attachmentBindings();officialResourceCommands();presentResources();timing();keys();sharedShortcut();physicalInput();matching();postRematch();selection();outfits();finiteness();animation();rehearsal();
 if(failures){std::cerr<<failures<<" failure(s)\n";return 1;}
 std::cout<<"3DMigoto logic core: PASS (float expressions and precedence, namespaces, nested if / else if / locals, run and pre/post placement, abort, "
  "Present / input / transition order, keys: cycle, toggle, hold, condition, transition; TextureOverride draw matching and order, texture filters, "
  "resource selection and change detection, finite outfit cycle and persist, finite-state analysis (draw arguments, assignment and control dependencies, locals, counters, clock, random, texture filters, transitions), Present frame loop vs the old FrameLoop, Present rehearsal (phases, back and forth, key frames, counters and outside input refused); simulated, not a game run)\n";}
