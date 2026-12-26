#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>
namespace ms::abi {
inline const char* buildId="6d85e3141bcd6b508f3e853bab508cc407278eac";   // the build in use (select() below); 7.2 CN by default
// RVAs valid only for the above GNU Build ID (game 7.2). Every method RVA below was carried over from the 7.1 build
// (2b4dd731...) by its declaration in the two dump.cs files: by name and signature where names are not obfuscated, by the
// class's shape and the method's signature where they are (tick: LFEMMJADHPE.Tick, receive: GCGEJOPPGAE's only
// (ulong, bool, uint, GameObject) method, the material proxy DCCKGJFKIID at shape score 1.0). Native code
// and data that no dump declares are notFound+n here until found in this build's libyuanshen.so (pendingRequired):
// distinct values no RVA of this image reaches, never called (the runtime does not start, an optional hook is skipped).
inline const char* pendingRequired="";
// The engine allocation for the skin weights: on (0.7.79 had it off after the 0.7.78 crash, whose cause was the wrong
// nativeAllocator, see below). Off: the mesh's own skin block is reused when it has room. A variable so host tests run both.
inline bool allocVerified=true;
// MemoryManager: its "initialised" byte (Allocate takes the label's allocator only when it is 1).
inline uintptr_t managerActive=0xc4e;
// Native Mesh -> shared data, from get_vertexCount, get_subMeshCount and get_bindposes.
inline uintptr_t meshData=0x48;
// GDLOOHGGLFB.IMOMFDPKKKH() reads from the same static storage as manager.
// Zero disables scene distance on clients with an unverified profile layout.
inline uintptr_t streamingProfileSlot=0;
// JFNAFMMNDLP fields differ across clients, even though the method signatures match.
struct SectorLayout {uintptr_t limit=0,state=0,distance=0;};
inline SectorLayout sector;
// The entity manager: *(base + manager) + managerSlot (7.1: 0x159c1638, 0x8c00). Read from the 7.2 accessor that
// returns it, NKIIBJKODNH.POKJNBEFKHA() at 0xc887d04 (7.1: AHJIDBJFIJE.MKFJCCPNOAC()):
// ADRP X8, 0x15809000; MOV W9, #0x9070; LDR X8, [X8, #0x5a0]; LDR X0, [X8, X9]; RET.
inline uintptr_t managerSlot=0x9070;
// Found in the 7.2 libyuanshen.so (gibox_find_72 over the user's copy), each checked two ways:
//  typeObject 0x43b1824: the 7.1 entry bytes, and the call right before FindObjectsOfType / GetComponentsInChildren.
//  classFromType 0x43b24b4: the 7.1 entry bytes, at one place only.
//  wrapperFor 0x5b4dd98: Texture2D.get_whiteTexture loads a native texture and tail-calls it, as in 7.1; +0xbbe34 from
//   7.1 like findObjectsNative next to it (+0xbbe30), FindObjectsOfType's MOV W1,#1; B target.
//  objectNew 0x43cdaf8: the call right before 4155 of 8290 constructor calls (the next one 246), every
//   MaterialPropertyBlock..ctor call among them: the game's own `new` (7.1 used 0xfa5e86c, another entry).
//  lodBind 0x584ffc4, meshBones 0x579ca94: the 7.1 entry bytes, each the only hit near where the 7.1 address lands with
//   the shift of the pairs above (19 and 34 hits in the whole image); 0xb3530 apart (7.1: 0xb3290).
//  arrayNew 0x43beb7c: what Guid.ToByteArray, BitConverter.GetBytes (short/int/long/uint/ulong), MemoryStream(int),
//   String.ToCharArray and Delegate.GetInvocationList call with X0 = the array type and W1 = the length their source
//   gives (16, 2, 4, 8, 4, 8, 1); 34660 calls (7.1 used 0x43252b8, another entry). Reads the class's element size at +0xb4.
//  nativeAlloc 0x517b2b4: MemoryManager::Reallocate(manager, ptr, size, align, label, options, file, line) (decompiled):
//   a null ptr goes to Allocate(manager, size, align, label, ...) at 0x43b4138, which uses the label's allocator
//   (manager + 0x1e38 + 16 * label for labels up to 0xa8) once the manager's byte +0xc4e is 1, else its fallback +0xc60.
//  nativeAllocator 0x15d92120: the MemoryManager instance (every caller passes *(0x15d92120), created there on first use).
//   0.7.78 used 0x156a0840 by mistake: the bump pointer that instance is placed with (+0x2950 per use), not a manager;
//   its "manager" was unused buffer space (+0xc4e 0, +0xc60 null): the device crash.
//  The native Mesh data offsets GIBox reads (+0x48, then +0x74 vertices, +0xc0 submeshes, +0xe0 bones) are what
//   Mesh.get_vertexCount / get_subMeshCount / get_bindposes read in 7.2 (bindposes: data +0xd0, count +0xe0, so the
//   next dynamic array, the skin, is +0xf0 / label +0xf8 / size +0x100 / capacity +0x108 as before).
// GCGEJOPPGAE (7.1 JDIIHHFJKBM, the entity): its MonoVisualEntityTool backing field (the only field of that type; 7.1:
// 0xf8); MonoVisualEntityTool's SkinnedMeshRenderer[] (the only one; 0x68 in both builds).
inline uintptr_t entityVisual=0x320,visualRenderers=0x68;
// Fields 7.2 reshuffled among others of the same type, so the dump alone cannot tell them apart: the runtime picks them
// from these candidates (every field of that type in the 7.2 classes) by what they hold in the game (Runtime::calibrate):
// the manager's List<GCGEJOPPGAE> (7.1: 0x10) and current avatar's runtime ID (uint, 7.1: 0x288); the entity's config
// ID (uint, 7.1: 0x3a4) and runtime ID (uint, 7.1: 0x430).
inline std::vector<uint16_t> managerLists={0x18,0x30,0x60,0x70,0x98,0x160,0x170,0x180,0x188,0x1e0,0x1f0,0x1f8};
inline std::vector<uint16_t> managerIds={0x230,0x234,0x260,0x2a8,0x2c0};
inline std::vector<uint16_t> entityIds={0x330,0x374,0x3a4,0x3cc,0x3ec,0x3f4,0x448,0x45c,0x464,0x468,0x49c,0x4a4};
// The entity's config and runtime ID fields once the runtime has found them (0 before), for the hand-off diagnostics.
inline std::atomic<uint16_t> liveConfig{0},liveRuntime{0};
// The entity's root GameObject field (7.1: 0x278; 7.2: one of 0x1e0 / 0x268, not identified yet): 0 = not read.
inline std::atomic<uint16_t> liveRoot{0};
#ifdef GIBOX_HOST_TEST
inline constexpr uintptr_t notFound=0x15fff000;   // limit of the host tests' fake image
#else
inline constexpr uintptr_t notFound=0xfffff000;
#endif
inline constexpr bool found(uintptr_t rva){return rva!=0&&rva<notFound;}
// UI.Text.m_Text (the string a Text draws): +0xd8 in both builds (dump.cs, FieldIndex 16499).
inline constexpr uintptr_t uiTextString=0xd8;
enum Offset:uintptr_t {
 tick=0x7e8cb08,manager=0x158095a0,
 // MeshFilter / loading UI: both 7.2 clients are mapped below from their dumps and matching ELF images.
 // The enum contains CN RVAs; the global profile must provide every corresponding entry.
 loadingRender=0x124f5c98,loadingStart=0xd9c7e8c,loadingBackground=0xd9c7ce4,loadingDestroy=0xd9c7f54,
 imageEnable=0x8c625cc,imageDisable=0x8c6266c,imageSprite=0x8c5ec4c,imageSetSprite=0x8c5ec54,
 imageSetOverride=0x8c5f148, // UI.Image.set_overrideSprite; m_OverrideSprite is +0xe0 (CN 7.2 dump).
 imageType=0x8c5f2cc,imageSetType=0x8c5f2d4,imageAspect=0x8c5f304,imageSetAspect=0x8c5f30c,
 graphicRect=0xcc5e23c,rectBounds=0x8ffed28,textureWrap=0xc809098,textureFilter=0xc809008,
 graphicColor=0xcc5df44,graphicSetColor=0xcc5df50,spriteCreate=0xa7ed504,
 imageActive=0x9dd52d0,goActive=0x9577a00,goActiveSelf=0x95779fc,goSetActive=0x95779f8,
 filterMesh=0xc537e84,filterSetMesh=0xc53803c,loginSceneUpdate=0xcc1fdf8,
 profileCtor=0xcbdb42c,profileV3Ctor=0xe987c1c,
 getMesh=0x8f4217c,setMesh=0x8f4235c,getBones=0x8f420b4,getMaterials=0x8f03940,setMaterials=0x8f0399c,
 clone=0x8ffeb20,destroy=0x8ffe3a0,getName=0x8ffe494,getParent=0x8fffc18,
 arrayNew=0x43beb7c,objectNew=0x43cdaf8,pin=0xed0741c,unpin=0xed07434,
 // CN 7.2: BGMCJLBBGJF.PGODCGCKIHI(float), camera proximity/angle opacity.
 cameraFadeSet=0xa0a6c50,
 // CN 7.2 HUD LateUpdateView, UnityEvent.Invoke and the SynthesisPage dispatcher.
 synthesisHudFrame=0xe3269b4,synthesisClick=0x8f41680,synthesisOpen=0xfdba624,
 uiGoTransform=0x95777e8,uiComponentTransform=0x80e5930,uiChildCount=0x9003ae4,uiChild=0x9003d44,
 uiSetParent=0x90023bc,uiSetSibling=0x9003b4c,uiSetName=0x8ffe604,uiFindChild=0x9003bd8,
 uiNewClick=0x8c67888,uiSetClick=0x105f2434,uiSetTransition=0xc6194f4,uiTargetGraphic=0xc6197c0,
 meshInit=0xc53a760, // Mesh..ctor(), CN 7.2 dump MethodIndex 19668; fresh CPU-readable mesh.
 // Mesh.set_isReadable(bool).
 setReadable=0xc53a98c,setIndexFormat=0xc53a828,getBindposes=0xc53a984,
 getPositions=0xc53adcc,setPositions=0xc53addc,setNormals=0xc53adfc,
 getUV=0xc53ae28,setUV=0xc53ae38,setUV2=0xc53ae58,setUV3=0xc53ae78,setUV4=0xc53ae98,
 getColors=0xc53aec4,setColors=0xc53aed8,getTangents=0xc53ae0c,setTangents=0xc53ae18,
 getTriangles=0xc53b1f4,setTriangles=0xc53b298,setSubmeshCount=0xc53a9dc,setSubmeshTriangles=0xc53b7a0,
 meshFinish=0xc53bf14,meshUpload=0xc53c15c,
 // dump.cs: public Mesh.MarkDynamic(), static Time.get_frameCount().
 meshDynamic=0xc53c124,frameCount=0x957a238,
 textureType=0x8dcbaac,textureInit=0x8dcb9d8,texturePixels=0x8dcbe44,textureApply=0x8dcbf68,
 // dump.cs: UnityEngine.Object.set_hideFlags(HideFlags) / get_hideFlags() (MethodIndex 18972 / 18971; HideFlags.DontUnloadUnusedAsset = 32).
 setHideFlags=0x8ffd8a0,getHideFlags=0x8ffe62c,
 mainTexture=0x80e67cc,
 // newString(null, const char*) returns a managed System.String*; the two Material calls take that pointer (a property NAME), not an int ID.
 newString=0x8ed74ac,hasProperty=0x80e72c8,setTexture=0x80e7dbc,
 // Material read-back (dump.cs of this build): private GetTextureImpl(int nameID) -> Texture, get_shader(),
 // GetTexturePropertyNameIDs() -> int[]; static Shader.PropertyToID(string). Until 0.7.93 they sat in the glow trace.
 getTexture=0x80e6d14,getShader=0x80e672c,getTextureIds=0x80e706c,propertyToId=0x9dd6d14,
 // Engine allocator: alloc(*(B+nativeAllocator), 0, bytes, 16, label 15, 0, name, 1); the skin-weight block of a built mesh.
 nativeAlloc=0x517b2b4,nativeAllocator=0x15d92120,
 // Object.FindObjectsOfType(Type): managed entry is "MOV W1,#1 (active scene objects); B 0x5a982c0".
 // The native body reads [Type+0x10] (Il2CppType*), strings "FindAllObjectsOfType: ...". Returns Object[].
 findObjectsOfType=0x8ffe48c,
 // The native body itself: (Type, mode). The object flag word (+0xC) filters by mode: 1 skips persistent objects (bit 20,
 // assets) and inactive ones; 2 skips nothing (the "MOV W1,#2" thunk at 0x49ea170, Resources.FindObjectsOfTypeAll).
 // Capture (0.7.86) calls it with mode 2 for every loaded Mesh (hash-report.txt "loaded, not shown").
 findObjectsNative=0x5b540f0,
 // GameObject.GetComponentsInChildren(Type, bool includeInactive) -> Component[]; Component.get_gameObject.
 componentsInChildren=0x9577734,gameObject=0x80e5b50,
 // LOD pin (0.7.103, gibox_check_lod): GameObject.GetComponentByName(string) (what GetComponent(string) calls) and
 // MiHoYoLodLoader.PauseLodLoaderWithSpecificLodLevel(int) / ResumeLodLoader() / IsLodLoaderSelfPaused() /
 // get_currentLodLevel(); each a single B into the engine, in both builds.
 // UID hiding (0.7.104, uid_hide.hpp): UI.Text.set_text(string), UI.Text.OnPopulateMesh(VertexHelper),
 // UI.VertexHelper.Clear(), Behaviour.set_enabled(bool); dump.cs, same MethodIndex in both builds (29063, 29103,
 // 29439, 16274). The first two are hooked (bodies of 0xbc and 0x5e4+ bytes), the others called.
 uiTextSet=0xcc4f230,uiTextPopulate=0xcc4fbe4,uiVertexClear=0x8c68bdc,behaviourEnabled=0x9dd52cc,
 componentByName=0x9577674,lodPause=0x1352d114,lodResume=0x1352d11c,lodSelfPaused=0x1352d120,lodCurrent=0x1352d074,
 // Optional 7.3 APIs. The legacy CN profile uses the keys themselves as RVAs.
 avatarLodShift=notFound+1,lodGroups,lodCount,lodAt,lodSet,lodApply,lodImmediate,
 objectGetType,arrayCreate,arraySet,lodShiftGroup,sectorUpdate,sectorDecision,
 // JDIIHHFJKBM.AAKKKEMMMCA(this, ulong key, bool success, uint handle, GameObject asset, MethodInfo*): the game's async
 // model hand-off. In handoff-20377 (7 hand-offs, 5 characters, party screen / detail page) the asset arrived as an
 // inactive GameObject whose SkinnedMeshRenderers already had Mesh, materials and bones, on the Tick thread, and nothing
 // changed them until after the entity's ready/activate calls.
 receive=0x9564b4c,
 // The game's own mesh + bone binding (locator capture, PID 25113): both call the engine's internal mesh setter
 // (0x56d82b0, not the managed set_sharedMesh) and then bind bones from the mesh's bone-name hashes (native Mesh +0x90 is
 // their count). This is how the game put its mesh back over ours (hand-off, LOD changes).
 //   lodBind(loader native, Mesh native, renderer native)                    - native LOD switch
 //   meshBones(renderer native, Mesh native, hash container, bone container) - SkinnedMeshRenderer.BindMeshBones
 lodBind=0x584ffc4,meshBones=0x579ca94,
 // Scripting::ScriptingWrapperFor(Object*) -> managed object (Texture2D.whiteTexture tail-calls it).
 wrapperFor=0x5b4dd98,
 // il2cpp Reflection::GetTypeObject(const Il2CppType*) -> System.Type; IL2CPP typeof code calls it right before 0x8ffe48c.
 typeObject=0x43b1824,
 // il2cpp Class::FromIl2CppType(const Il2CppType*, bool) -> Il2CppClass*; reads the type enum at +0xA.
 classFromType=0x43b24b4,
 // Texture-only diagnostics (texture_diag.hpp), read-only getters from dump.cs of this build (it exports no il2cpp_* API,
 // 0.7.49 device log: "missing export il2cpp_domain_get").
 //   Mesh: get_subMeshCount(), get_vertexCount(), get_isReadable(), and the icalls behind GetIndexStart(int) /
 //   GetIndexCount(int), GetIndexStartImpl / GetIndexCountImpl (no managed check that could throw through our frames; called
 //   only for 0 <= submesh < get_subMeshCount()). The build has no Mesh.GetTopology, GetBaseVertex or get_indexFormat.
 //   Texture: static Internal_GetWidth(Texture) / Internal_GetHeight(Texture) (any texture); Texture2D: get_format(),
 //   get_mipmapCount() (called only on objects whose class is Texture2D.whiteTexture's: Texture2D is sealed).
 meshSubmeshes=0xc53a9b8,meshVertices=0xc53a994,meshReadable=0xc53a988,meshIndexStart=0xc53a82c,meshIndexCount=0xc53a874,
 textureWidth=0xc808dc0,textureHeight=0xc808de4,textureFormat=0x8dcbaa8,textureMips=0x8dcb9b0
};
// First 16 code bytes of the hand-off and binding entries (from the handoff and locator captures);
// the hand-off hook is installed only when all match.
struct CodeCheck {Offset rva;const char* hex;};
inline CodeCheck cameraFadeCheck={cameraFadeSet,"ffc300d1e80b00fdfe0f00f9f44f02a9"};
inline CodeCheck synthesisChecks[]={{synthesisHudFrame,"fe4fbfa968a403b008596e391f050071"},
 {synthesisClick,"fe5fbda9f65701a9f44f02a9f30300aa"},{synthesisOpen,"ff4305d1fd7b0fa9fc6f10a9fa6711a9"}};
// BFIFKIIDFKN -> MonoInLevelMainPage -> top layout and native button template.
inline uintptr_t synthesisHud=0x4f0; // Global BFIFKIIDFKN stores the same HUD field at +0x238.
inline constexpr uintptr_t synthesisTop=0x98,synthesisTemplate=0xf0,buttonClickEvent=0xd8;
inline CodeCheck handoffChecks[]={{componentsInChildren,"e403022ae2031f2a23008052e5031f2a"},
 {gameObject,"614d1c16604d1c16c00000b4080840f9"},{receive,"fe4fbfa9288706f0e50304aae403032a"}};
inline CodeCheck loadingChecks[]={{loadingStart,"fe0f1ff848f003f0e10300aa08755a39"},{loadingDestroy,"fe0f1ff848f003f0e10300aa08815a39"},{imageEnable,"fe4fbfa9f30300aa97eaff94e80313aa"},{imageDisable,"fe4fbfa9f30300aaeaeaff9468124439"},{loadingRender,"a898019008d142f9080140f9a80000b4"}};
inline CodeCheck profileChecks[]={{profileCtor,"08c6f990e9c5f9b000b944fd28008052"},{profileV3Ctor,"a9d8f8900814a85220b944fd080c01b9"}};
inline CodeCheck loginSceneCheck{loginSceneUpdate,"fe4fbfa9285e04f0f30300aa09bd5439"};
inline constexpr uintptr_t loginDoorNode=0x38; // MonoLoginScene.doorNode on both 7.2 clients.
inline CodeCheck bindChecks[]={{lodBind,"ff8304d1e9230b6dfd7b0ca9fc6f0da9"},{meshBones,"ff8304d1e85b00fdfd7b0ca9fc6f0da9"}};

// ---------------------------------------------------------------- the global client (com.miHoYo.GenshinImpact, 7.2)
// Build ID 32f920af... Unity methods retain their metadata indices: each Unity method above was carried
// over by MethodIndex and checked by class and signature in the two dump.cs files. The game's own classes keep their
// obfuscated names but not their field order: Tick (LFEMMJADHPE), receive (GCGEJOPPGAE.BEBHBDFCIOK) and the manager
// accessor (NKIIBJKODNH.POKJNBEFKHA, 0xb80253c: ADRP; MOV W9,#0x90e0; LDR; LDR X0,[X8,X9]) by name and signature, the
// fields by their type (the same extraction gives the CN values above from the CN dump). The native code and data were
// found in the user's libyuanshen.so by gibox_find_global (gibox_offsets_global.txt), each checked two ways:
//  findObjectsNative 0x5b53dcc: FindObjectsOfType's MOV W1,#1; B. wrapperFor 0x5b4da54: get_whiteTexture's tail call.
//  classFromType 0x43b2868: the CN entry bytes, at one place only. objectNew 0x43cddec: before 3265 constructor calls (next
//  200), every MaterialPropertyBlock..ctor call. arrayNew 0x43bef58: what Guid.ToByteArray and BitConverter.GetBytes call
//  with W1 = their length. nativeAlloc 0x517af94: aligned W3 and label 15 at its calls. nativeAllocator 0x15d5df20 (not
//  0x1566c640, the global most of those calls read, as in 0.7.99-0.7.101: that one is CN's 0x156a0840, the manager's
//  static storage pointer, while GIBox's CN value is 0x15d92120, the instance): both CN globals sit 0x34200 lower in
//  this build, as manager does (0x158095a0 -> 0x157d53a0), and nativeAlloc reads byte 0x15d5df80 = it + 0x60, as the
//  CN one reads 0x15d92180. managerActive 0xc4e as in CN. manager 0x157d53a0 / managerSlot 0x90e0: the accessor above.
//  typeObject 0x43b1bbc: of the 443 places with its CN entry bytes the nearest to where the pairs above put it (28 bytes
//  off), and the call right before FindObjectsOfType most often (gibox_find_global2).
//  lodBind 0x584fc98, meshBones 0x579c768: the CN entry bytes, the hits nearest to where the pairs put them (14 and 11 bytes
//  off), 0xb3530 apart exactly as in CN; the hooks still check these 16 bytes before installing.
struct Profile {const char* buildId;const char* pending;uintptr_t managerActive,managerSlot,entityVisual,visualRenderers;
 std::vector<uint16_t> managerLists,managerIds,entityIds;std::vector<std::pair<Offset,uintptr_t>> rvas;std::vector<std::pair<Offset,const char*>> checks;uintptr_t synthesisHud=0x4f0,meshData=0x48,streamingProfileSlot=0;SectorLayout sector{};};
inline const Profile& globalProfile(){static const Profile p{"32f920af1fd831959a440d294fa996a09657afb8","",0xc4e,0x90e0,0xc8,0x68,
 {0x18,0x28,0x90,0xb0,0xf8,0x110,0x128,0x158,0x1a8,0x1b8,0x1d0,0x1e8},{0x238,0x254,0x260,0x27c,0x2c4},
 {0x368,0x36c,0x384,0x3ec,0x404,0x428,0x440,0x458,0x460,0x484,0x48c,0x4d8},
 {{tick,0x7e90b3c},{manager,0x157d53a0},{getMesh,0x903ef50},{setMesh,0x903f130},{getBones,0x903ee88},{getMaterials,0x90a5214},{setMaterials,0x90a5270},
  {clone,0x91bf5c4},{destroy,0x91bee44},{getName,0x91bef38},{getParent,0x91c06bc},{arrayNew,0x43bef58},{objectNew,0x43cddec},{pin,0xc130fdc},{unpin,0xc130ff4},
  {setReadable,0xabc4574},{setIndexFormat,0xabc4410},{getBindposes,0xabc456c},{getPositions,0xabc49b4},{setPositions,0xabc49c4},{setNormals,0xabc49e4},
  {getUV,0xabc4a10},{setUV,0xabc4a20},{setUV2,0xabc4a40},{setUV3,0xabc4a60},{setUV4,0xabc4a80},{getColors,0xabc4aac},{setColors,0xabc4ac0},
  {getTangents,0xabc49f4},{setTangents,0xabc4a00},{getTriangles,0xabc4ddc},{setTriangles,0xabc4e80},{setSubmeshCount,0xabc45c4},{setSubmeshTriangles,0xabc5388},
  {meshFinish,0xabc5afc},{meshUpload,0xabc5d44},{meshDynamic,0xabc5d0c},{frameCount,0x97aa9c4},{textureType,0x8f688b0},{textureInit,0x8f687dc},
  {texturePixels,0x8f68c48},{textureApply,0x8f68d6c},{setHideFlags,0x91be344},{getHideFlags,0x91bf0d0},{mainTexture,0x80e9608},{newString,0x9079290},
  {hasProperty,0x80ea104},{setTexture,0x80eabf8},{getTexture,0x80e9b50},{getShader,0x80e9568},{getTextureIds,0x80e9ea8},{propertyToId,0xa7ed1c4},
  {nativeAlloc,0x517af94},{nativeAllocator,0x15d5df20},{findObjectsOfType,0x91bef30},{findObjectsNative,0x5b53dcc},{componentsInChildren,0x97a7ec0},{componentByName,0x97a7e00},{uiTextSet,0x10f32c44},{uiTextPopulate,0x10f335f8},{uiVertexClear,0x10fc44b4},{behaviourEnabled,0xa7eb77c},{lodPause,0x1369a604},{lodResume,0x1369a60c},{lodSelfPaused,0x1369a610},{lodCurrent,0x1369a564},
  {gameObject,0x80e898c},{receive,0x9798c6c},{lodBind,0x584fc98},{meshBones,0x579c768},{wrapperFor,0x5b4da54},{typeObject,0x43b1bbc},
  {classFromType,0x43b2868},{meshSubmeshes,0xabc45a0},{meshVertices,0xabc457c},{meshReadable,0xabc4570},{meshIndexStart,0xabc4414},{meshIndexCount,0xabc445c},
  {textureWidth,0xa865694},{textureHeight,0xa8656b8},{textureFormat,0x8f688ac},{textureMips,0x8f687b4},
  {loadingRender,0x13104728},{loadingStart,0xe421750},{loadingBackground,0xe421748},{loadingDestroy,0xe421630},
  {imageEnable,0x10fbdea4},{imageDisable,0x10fbdf44},{imageSprite,0x10fba524},{imageSetSprite,0x10fba52c},
  {imageSetOverride,0x10fbaa20},{imageType,0x10fbaba4},{imageSetType,0x10fbabac},{imageAspect,0x10fbabdc},
  {imageSetAspect,0x10fbabe4},{graphicRect,0x10f41c20},{rectBounds,0x91bf7cc},{textureWrap,0xa86596c},
  {textureFilter,0xa8658dc},{graphicColor,0x10f41928},{graphicSetColor,0x10f41934},{spriteCreate,0x8435f80},
  {imageActive,0xa7eb780},{goActive,0x97a818c},{goActiveSelf,0x97a8188},{goSetActive,0x97a8184},
  {filterMesh,0xabc1a74},{filterSetMesh,0xabc1c2c},{cameraFadeSet,0xd36e1f4},{synthesisHudFrame,0x115e3014},
  // MonoLoginScene.Update matched against the CN body and its state dispatch at +0x18.
  {loginSceneUpdate,0x10f059dc},{profileCtor,0xb7b8ba4},{profileV3Ctor,0xef43a6c},
  {synthesisClick,0x903e454},{synthesisOpen,0x8947a00},{uiGoTransform,0x97a7f74},{uiComponentTransform,0x80e876c},
  {uiChildCount,0x91c458c},{uiChild,0x91c47ec},{uiSetParent,0x91c2e64},{uiSetSibling,0x91c45f4},
  {uiSetName,0x91bf0a8},{uiFindChild,0x91c4680},{uiNewClick,0x10fc3160},{uiSetClick,0x11d71c74},
  {uiSetTransition,0xaca2cdc},{uiTargetGraphic,0xaca2fa8},{meshInit,0xabc4348}},
 {{componentsInChildren,"e403022ae2031f2a23008052e5031f2a"},{gameObject,"9274261791742617c00000b4080840f9"},{receive,"fe4fbfa968ff0590e50304aae403032a"},
  {lodBind,"ff8304d1e9230b6dfd7b0ca9fc6f0da9"},{meshBones,"ff8304d1e85b00fdfd7b0ca9fc6f0da9"},
  {cameraFadeSet,"ffc300d1e80b00fdfe0f00f9f44f02a9"},
  {synthesisHudFrame,"fe4fbfa9680d02f008a97f391f050071"},
  {synthesisClick,"fe5fbda9f65701a9f44f02a9f30300aa"},
  {synthesisOpen,"ff4305d1fd7b0fa9fc6f10a9fa6711a9"},
  {loadingStart,"fe0f1ff8289b03d0e10300aa08c14e39"},
  {loadingDestroy,"fe0f1ff8289b03d0e10300aa08ad4e39"},
  {imageEnable,"fe4fbfa9f30300aada0afe97e80313aa"},
  {imageDisable,"fe4fbfa9f30300aa2d0bfe9768124439"},
  {loadingRender,"883601b008d141f9087940f9a80000b4"},
  {profileCtor,"0867faf0e966faf0003d41fd28008052"},{profileV3Ctor,"c9aaf8900814a852203d41fd080c01b9"},
  {loginSceneUpdate,"fe4fbfa9a84402f0f30300aa09d55539"}},0x238};return p;}
// 7.3.0_49735282_49816948. Match the two dumps by declaring class and full signature. Method indices
// for game classes differ by region. Only entries used by the current runtime
// are mapped here. Never substitute an RVA from the 7.2 enum for a missing key.
// The per-frame callback is MoleMole.GameManager.Update on the Unity main thread.
// JGJPLLGFOCF.MJJJAMNHNIJ loads the IGCKGGHDHKB singleton (manager + slot).
// The candidate lists contain PFFMKHBGKEA entities. Its MonoVisualEntityTool
// and DBAMOOKHKNE's MonoInLevelMainPage move independently between regions.
inline Profile makeProfile73(bool global){
 Profile p=global?Profile{
  "fb64838841d8e283d2746dda269ef9269838a17f","",0,0x93e0,0x30,0x68,
  {0x20,0x40,0x48,0x88,0xa0,0xb0,0xf8,0x108,0x150,0x188,0x190,0x210},
  {0x230,0x248,0x298,0x2ac,0x2d8},
  {0x3a0,0x3d4,0x3d8,0x3ec,0x428,0x44c,0x45c,0x468,0x4a4,0x4bc,0x4ec,0x514},
  {},{},0x340,0x70,0xaae0,{0x158,0x164,0x180}}:Profile{
  "4747e8f0e2caf1134bc77e435e18a0580ca09b51","",0,0x9200,0x2f0,0x68,
  {0x70,0x80,0x88,0x90,0xa0,0xb0,0xf8,0x128,0x158,0x190,0x1f0,0x208},
  {0x258,0x25c,0x26c,0x2d0,0x2dc},
  {0x364,0x368,0x370,0x3dc,0x474,0x4c0,0x4c4,0x4d8,0x4e0,0x510,0x514,0x518},
  {},{},0x368,0x70,0xa9d0,{0x140,0x174,0x178}};
 // Native entries from the matching ELF images. Callers of FindObjectsOfType
 // obtain their Type via typeObject, which calls classFromType with the type enum
 // at +0xa. Texture2D and MaterialPropertyBlock constructors follow objectNew.
 // FindObjectsOfType itself tail-calls findObjectsNative with mode 1.
 static constexpr struct {Offset key;uintptr_t cn,global;} entries[]={
  {manager,                0x15cce5e8, 0x15d04f28},
  {sectorUpdate,           0x0adf2620, 0x0b2bc944},
  {sectorDecision,         0x0adf49d0, 0x0b2bc12c},
  {typeObject,             0x044e12b0, 0x044e3690},
  {classFromType,          0x044e2290, 0x044e4660},
  {objectNew,              0x044ec5ac, 0x044ee958},
  {findObjectsNative,      0x05c7b798, 0x05c7dca8},
  {tick,                   0x08c6bb04, 0x0939cc10},
  {getMesh,                0x08dba1a8, 0x094edaec},
  {getBones,               0x08dba0dc, 0x094eda20},
  {getMaterials,           0x08d7c3d0, 0x094afcbc},
  {getBindposes,           0x10e9eab4, 0x10ef3f78},
  {getName,                0x08e6fa88, 0x095a33fc},
  {getParent,              0x08e710ac, 0x095a4a20},
  {gameObject,             0x0eb1fff0, 0x0d957444},
  {componentByName,        0x0bf03248, 0x089c3c7c},
  {findObjectsOfType,      0x08e6fa80, 0x095a33f4},
  {meshSubmeshes,          0x10e9eae8, 0x10ef3fac},
  {meshVertices,           0x10e9eac4, 0x10ef3f88},
  {meshReadable,           0x10e9eab8, 0x10ef3f7c},
  {meshIndexStart,         0x10e9e95c, 0x10ef3e20},
  {meshIndexCount,         0x10e9e9a4, 0x10ef3e68},
  {textureWidth,           0x10eae37c, 0x10f03844},
  {textureHeight,          0x10eae3a0, 0x10f03868},
  {textureFormat,          0x08f7443c, 0x096ec424},
  {textureMips,            0x08f74344, 0x096ec32c},
  {getTexture,             0x0eb211b4, 0x0d958608},
  {getShader,              0x0eb20bcc, 0x0d958020},
  {getTextureIds,          0x0eb2150c, 0x0d958960},
  {propertyToId,           0x090cbcb8, 0x0889f124},
  {hasProperty,            0x0eb21768, 0x0d958bbc},
  {lodPause,               0x115b8950, 0x1142c914},
  {lodResume,              0x115b8958, 0x1142c91c},
  {lodSelfPaused,          0x115b895c, 0x1142c920},
  {lodCurrent,             0x115b88b0, 0x1142c874},
  // MonoAvatarLodLevelDownHelper slot 4 and MonoLodLevelDownHelper.get_meshGroups.
  {avatarLodShift,         0x0a928924, 0x0a4ec0a0},
  {lodGroups,              0x10f327f0, 0x10f87c7c},
  // MonoLodLevelDownHelper.Awake's per-group method (MiHoYoLodMeshGroup, int).
  {lodShiftGroup,          0x10f325b0, 0x10f87eec},
  // MiHoYoLodMeshGroup and MiHoYoLodLoader (method indices 56754-55, 56757, 56783, 56777).
  {lodCount,               0x115b8984, 0x1142c948},
  {lodAt,                  0x115b89a0, 0x1142c964},
  {lodSet,                 0x115b89a8, 0x1142c96c},
  {lodApply,               0x115b897c, 0x1142c940},
  {lodImmediate,           0x115b8954, 0x1142c918},
  {objectGetType,          0x07f269c4, 0x07f2a870},
  {arrayCreate,            0x08bb57fc, 0x092e99c4},
  {arraySet,               0x08bb2cc4, 0x092e6e88},
  {uiTextSet,              0x0fb53dd0, 0x09e2bb40},
  {uiTextPopulate,         0x0fb54784, 0x09e2c4f4},
  {uiVertexClear,          0x10f3f6d8, 0x10f94d4c},
  {behaviourEnabled,       0x090ca204, 0x0889d670},
  // HHIKNMLNICD.AANHOPNIPNE(float) writes KKEMLJJHOLK (+0x141c CN, +0x15f0 global).
  // DCBMLGFONBM distributes that value to both visuals before ECFICDJDBAN
  // receives only a thresholded 0/1 shader flag. The two setters share a prologue.
  {cameraFadeSet,          0x0bdcade8, 0x086ec740},
  {synthesisHudFrame,      0x0f869f28, 0x0fce01cc},
  {synthesisClick,         0x08db95bc, 0x094ecf00},
  {synthesisOpen,          0x1185cf80, 0x0ee0cb24},
  {pin,                    0x08af77a8, 0x091a3dac},
  {unpin,                  0x08af77c0, 0x091a3dc4},
  {newString,              0x08d4daac, 0x094812c8},
  {clone,                  0x08e6ffa8, 0x095a391c},
  {destroy,                0x08e6f994, 0x095a3308},
  {uiGoTransform,          0x0bf033bc, 0x089c3df0},
  {uiComponentTransform,   0x0eb1fdd0, 0x0d957224},
  {uiChildCount,           0x08e74eec, 0x095a885c},
  {uiChild,                0x08e7514c, 0x095a8abc},
  {uiSetParent,            0x08e73858, 0x095a71c8},
  {uiSetSibling,           0x08e74f54, 0x095a88c4},
  {uiSetName,              0x08e6fa8c, 0x095a3400},
  {uiFindChild,            0x08e74fe0, 0x095a8950},
  {uiNewClick,             0x10f3e390, 0x10f93a04},
  {uiSetClick,             0x12ae6b68, 0x1332e930},
  {uiSetTransition,        0x0a21f628, 0x0ef49658},
  {uiTargetGraphic,        0x0a21f8f4, 0x0ef49924},
  {goActive,               0x0bf035d0, 0x089c4004},
  {goSetActive,            0x0bf035c8, 0x089c3ffc},
  {imageSetOverride,       0x0fb479f0, 0x09e1f770},
  {imageSetType,           0x0fb47b78, 0x09e1f8f8},
  {imageSetAspect,         0x0fb47bb0, 0x09e1f930},
  {graphicSetColor,        0x0fb55ad8, 0x09e31028},
  {spriteCreate,           0x10eb28c0, 0x10f07d64},
  {textureType,            0x08f74440, 0x096ec428},
  {textureInit,            0x08f7436c, 0x096ec354},
  {texturePixels,          0x08f747d8, 0x096ec7c0},
  {textureApply,           0x08f748fc, 0x096ec8e4},
  {textureWrap,            0x10eae654, 0x10f03b1c},
  {textureFilter,          0x10eae5c4, 0x10f03a8c},
 };
 for(const auto& entry:entries)p.rvas.emplace_back(entry.key,global?entry.global:entry.cn);
 // HHIKNMLNICD.AANHOPNIPNE(float), DBAMOOKHKNE.LateUpdateView(),
 // UnityEvent.Invoke() and JCBGPHHFFOH.FANKCNAFLID(string,string,Action,entity,interaction).
 p.checks={
  {cameraFadeSet,"ffc300d1e80b00fdfe0f00f9f44f02a9"},
  {synthesisHudFrame,global?"fe4fbfa928fd0290087978391f050071":"fe4fbfa9482003f0085963391f050071"},
  {synthesisClick,"fe0f1cf8f85f01a9f65702a9f44f03a9"},
  {synthesisOpen,"ffc307d1fd7b19a9fc6f1aa9fa671ba9"}};
 return p;
}
// The selected build's table, CN value -> this build's (empty for the CN build, whose values are the enum's).
inline std::vector<std::pair<uintptr_t,uintptr_t>>& table(){static std::vector<std::pair<uintptr_t,uintptr_t>> t;return t;}
inline uintptr_t at(Offset o){auto& t=table();if(t.empty())return uintptr_t(o);
 size_t lo=0,hi=t.size();while(lo<hi){size_t m=(lo+hi)/2;if(t[m].first<uintptr_t(o))lo=m+1;else hi=m;}return lo<t.size()&&t[lo].first==uintptr_t(o)?t[lo].second:notFound+0x40;}
// Picks the table for the loaded game's Build ID; false when GIBox has none for it.
inline bool select(const std::string& id){
 // Snapshot CN before the first selection, so switching back also restores field offsets and hook signatures.
 static const Profile cn=[](){Profile p{buildId,pendingRequired,managerActive,managerSlot,entityVisual,visualRenderers,
  managerLists,managerIds,entityIds,{},{},synthesisHud};
  p.checks.push_back({cameraFadeCheck.rva,cameraFadeCheck.hex});
  for(const auto& c:synthesisChecks)p.checks.push_back({c.rva,c.hex});
  for(const auto& c:loadingChecks)p.checks.push_back({c.rva,c.hex});
  for(const auto& c:profileChecks)p.checks.push_back({c.rva,c.hex});
  p.checks.push_back({loginSceneCheck.rva,loginSceneCheck.hex});
  for(const auto& c:handoffChecks)p.checks.push_back({c.rva,c.hex});
  for(const auto& c:bindChecks)p.checks.push_back({c.rva,c.hex});
  return p;}();
 static const Profile cn73=makeProfile73(false),global73=makeProfile73(true);
 const Profile* selected=nullptr;
 for(auto* candidate:{&cn,&globalProfile(),&cn73,&global73}){
  if(id==candidate->buildId){selected=candidate;break;}
 }
 if(!selected)return false;
 const auto& p=*selected;
 buildId=p.buildId;pendingRequired=p.pending;managerActive=p.managerActive;managerSlot=p.managerSlot;entityVisual=p.entityVisual;visualRenderers=p.visualRenderers;
 streamingProfileSlot=p.streamingProfileSlot;sector=p.sector;
 meshData=p.meshData;synthesisHud=p.synthesisHud;managerLists=p.managerLists;managerIds=p.managerIds;entityIds=p.entityIds;
 auto& t=table();t.clear();for(const auto& r:p.rvas)t.push_back({uintptr_t(r.first),r.second});
 std::sort(t.begin(),t.end());
 auto apply=[&](CodeCheck& c){c.hex=nullptr;for(const auto& x:p.checks)if(x.first==c.rva){c.hex=x.second;return;}};
 apply(cameraFadeCheck);
 for(auto& c:synthesisChecks)apply(c);
 for(auto& c:loadingChecks)apply(c);
 for(auto& c:profileChecks)apply(c);
 apply(loginSceneCheck);
 for(auto& c:handoffChecks)apply(c);
 for(auto& c:bindChecks)apply(c);
 return true;}
}
