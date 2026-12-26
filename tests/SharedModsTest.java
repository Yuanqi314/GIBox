package com.gibox.tool;
import java.io.*;import java.nio.charset.StandardCharsets;import java.nio.file.*;import java.util.*;
public final class SharedModsTest {
 static void ok(boolean b,String why){if(!b)throw new AssertionError(why);}
 static void put(File root,String name,String text)throws Exception{File file=new File(root,name);Files.createDirectories(file.getParentFile().toPath());Files.write(file.toPath(),text.getBytes(StandardCharsets.UTF_8));}
 static String text(File root,String name)throws Exception{return new String(Files.readAllBytes(new File(root,name).toPath()),StandardCharsets.UTF_8);}
 static Map<String,Object> doc(File root)throws Exception{return Json.obj(Json.read(new File(root,"control.json"),1L<<20),"control");}
 public static void main(String[] args)throws Exception{
  for(int i=100;i<=2000;i++){
   ok(Control.parseSceneDistance(Double.toString(i/100.0))==i,"distance round trip "+i);
   ok(Control.distanceAt(Control.distancePosition(i))==i,"slider round trip "+i);
  }
  ok(Control.distanceAt(0f)==100&&Control.distanceAt(1f)==2000,"distance limits");
  ok(Control.parseSceneDistance(" 1,37 ")==137,"decimal comma");
  for(String input:new String[]{"", "1.", "0.99","20.01","21","1.234","NaN","1e0","-1"})ok(Control.parseSceneDistance(input)==0,"distance accepted "+input);
  File base=Files.createTempDirectory("gibox-shared-mods-").toFile(),files=new File(base,"private"),cn=new File(base,"cn"),global=new File(base,"global"),b=new File(base,"b");
  Map<String,File> roots=new LinkedHashMap<>();roots.put("cn",cn);roots.put("global",global);
  put(cn,"control.json","{\"enabled\":true,\"selected\":[\"A\"],\"variables\":{\"A\":{\"$look\":1}},\"keySeq\":5,\"keys\":{\"A\":[{\"seq\":5}]},\"exportBones\":7,\"logLevel\":\"debug\"}");
  put(global,"control.json","{\"enabled\":false,\"selected\":[\"Other\"],\"keySeq\":12,\"exportBones\":2,\"logLevel\":\"warning\"}");
  put(global,"status.json","global status");put(global,"hash-map.json","global hashes");put(global,"logic-persist/A.json","local persist");
  put(cn,"models/Persisted/model.json","{\"logic\":{\"main\":\"main\"},\"variants\":{\"vars\":[{\"name\":\"$look\",\"values\":[0,1,2]}]}}");
  put(cn,"logic-persist/Persisted.json","{\"format\":\"gibox-logic-persist\",\"main\":\"main\",\"values\":{\"$look\":2}}");
  SharedMods shared=new SharedMods(files,roots);shared.initialize("cn");
  Map<String,Object> settings=Json.obj(Json.parse(shared.loadControl("cn")),"control");
  settings.put("sceneDistancePercent",2000);shared.saveControl("cn",Json.write(settings));
  ok(((Number)doc(cn).get("sceneDistancePercent")).intValue()==2000&&!doc(global).containsKey("sceneDistancePercent"),"scene distance must stay per client");
  ok(doc(global).get("selected").equals(Collections.singletonList("A"))&&Boolean.TRUE.equals(doc(global).get("enabled")),"switch migration");
  ok(((Number)doc(global).get("exportBones")).intValue()==2&&doc(global).get("logLevel").equals("warning"),"local requests/settings changed");
  ok(((Number)((Map<?,?>)((Map<?,?>)doc(cn).get("variables")).get("Persisted")).get("$look")).intValue()==2,"active client's saved style was lost at migration");
  ok(((Number)doc(cn).get("keySeq")).intValue()==12&&((Map<?,?>)doc(cn).get("keys")).isEmpty(),"old key events replayed or sequence regressed");
  ok(new File(cn,"control-before-shared.json").isFile()&&new File(global,"control-before-shared.json").isFile(),"legacy controls not backed up");
  Map<String,Object> changed=Json.obj(Json.parse(shared.loadControl("global")),"control");changed.put("enabled",false);changed.put("selected",Collections.emptyList());changed.put("variables",Json.of("A",Json.of("$look",2)));changed.put("keys",Json.of("A",Arrays.asList(Json.of("seq",13,"section","KeyLook"))));changed.put("keySeq",13);shared.saveControl("global",Json.write(changed));
  ok(Boolean.FALSE.equals(doc(cn).get("enabled"))&&doc(cn).get("selected").equals(Collections.emptyList())&&Json.write(doc(cn).get("variables")).contains("2"),"global choices did not reach CN");
  ok(((Number)doc(cn).get("exportBones")).intValue()==7&&doc(cn).get("logLevel").equals("debug"),"CN diagnostics/request overwritten");
  File source=new File(cn,"models/A");put(source,"model.json","{\"generation\":\"one\"}");put(source,"model.bin","payload-one");put(source,"logic/main.ini","INI");put(source,"learned.json","CN learned");put(source,"texture-mapping.json","CN textures");put(source,"bonemap-Part0.tsv","CN bones");
  File target=new File(global,"models/A");put(target,"model.json","{\"generation\":\"old-global\"}");put(target,"model.bin","old payload");put(target,"learned.json","global old");
  ok(shared.prepare("cn"),"changed deployment should refresh the library");
  ok(!shared.prepare("cn"),"unchanged startup should not scan the library again");
  ok(text(target,"model.bin").equals("payload-one")&&text(target,"logic/main.ini").equals("INI"),"payload not distributed");
  ok(new File(source,"learned.json").isFile()&&!new File(target,"learned.json").exists()&&!new File(target,"texture-mapping.json").exists()&&!new File(target,"bonemap-Part0.tsv").exists(),"runtime metadata leaked across games");
  ok(Arrays.stream(global.listFiles()).anyMatch(x->x.getName().startsWith(".shared-old-")),"conflicting legacy model not backed up");
  ok(text(global,"status.json").equals("global status")&&text(global,"hash-map.json").equals("global hashes")&&text(global,"logic-persist/A.json").equals("local persist"),"runtime outputs overwritten");
  put(target,"learned.json","global new");shared.publish(source);ok(text(target,"learned.json").equals("global new"),"same conversion lost local mapping");
  put(source,"model.json","{\"generation\":\"two\"}");put(source,"model.bin","payload-two");ok(shared.publish(source).isEmpty(),"distribution failed");ok(text(target,"model.bin").equals("payload-two")&&!new File(target,"learned.json").exists(),"new conversion retained incompatible mapping");
  File bad=new File(base,"blocked");Files.write(bad.toPath(),new byte[]{1});Map<String,File> badRoots=new LinkedHashMap<>(roots);badRoots.put("blocked",bad);
  SharedMods partial=new SharedMods(files,badRoots);List<String> failures=partial.publish(source);ok(failures.size()==1&&failures.get(0).contains("blocked")&&text(target,"model.bin").equals("payload-two"),"distribution failure lost a valid client payload");
  Path link=new File(source,"external-link").toPath();Files.createSymbolicLink(link,bad.toPath());boolean refused=false;try{shared.publish(source);}catch(IllegalArgumentException expected){refused=true;}finally{Files.delete(link);}ok(refused&&text(new File(files,"converted/A"),"model.bin").equals("payload-two"),"failed snapshot replaced canonical payload");
  roots.put("b",b);SharedMods reopened=new SharedMods(files,roots);reopened.initialize("global");reopened.prepare("global");ok(text(b,"models/A/model.bin").equals("payload-two")&&Boolean.FALSE.equals(doc(b).get("enabled")),"newly installed game did not get existing conversion/state");
  reopened.delete("A");ok(!source.exists()&&!target.exists()&&!new File(b,"models/A").exists()&&!new File(files,"converted/A").exists(),"deletion did not reach every copy");
  put(b,"models/A/model.json","{\"generation\":\"leftover\"}");put(b,"models/A/model.bin","leftover");ok(reopened.prepare("cn"),"stale model removal should refresh the library");ok(!new File(b,"models/A").exists(),"deleted model resurrected from stale client");
  Map<String,Object> menu=doc(cn);
  menu.put("gameMenu",true);menu.put("gameMenuEdit",101);menu.put("keySeq",98);menu.put("gameMenuKeySeq",98);
  menu.put("selected",Collections.singletonList("B"));menu.put("enabled",true);
  menu.put("keys",Collections.singletonMap("B",Collections.singletonList(Collections.singletonMap("seq",98))));
  put(cn,"control.json",Json.write(menu));reopened.initialize("cn");
  ok(doc(global).get("selected").equals(Collections.singletonList("B"))&&Boolean.TRUE.equals(doc(global).get("enabled")),"in-game selection lost");
  ok(!doc(cn).containsKey("gameMenuEdit")&&!doc(global).containsKey("gameMenu"),"menu setting must be local");
  ok(((Number)doc(global).get("keySeq")).longValue()==98&&!((Map<?,?>)doc(global).get("keys")).containsKey("B"),"game input replayed in another client");
  ok(((Map<?,?>)doc(cn).get("keys")).containsKey("B"),"pending event dropped");
  reopened.initialize("cn");reopened.saveControl("cn",reopened.loadControl("cn"));
  ok(((Map<?,?>)doc(cn).get("keys")).containsKey("B")&&!((Map<?,?>)doc(global).get("keys")).containsKey("B"),"refresh leaked or dropped a local input");
  menu=doc(global);menu.put("selected",Collections.emptyList());menu.put("gameMenuKeySeq",99);menu.put("keySeq",99);
  put(global,"control.json",Json.write(menu));reopened.initialize("cn");
  ok(doc(cn).get("selected").equals(Collections.singletonList("B"))&&!doc(cn).containsKey("gameMenuKeySeq"),"key-only input overwrote shared selection");
  // Confirm against a stale list. Another client or a conversion finishing while the
  // dialog was visible must protect the shared source, including broken manifests.
  File library=new File(files,"library");
  String ini="[TextureOverrideTest]\nhash = 12345678\n";
  for(String name:Arrays.asList("Pending","Cached","OtherClient","Late","Broken","DISABLED Example"))
      put(library,name+"/main.ini",ini);
  put(library,"Library/main.ini","namespace = Lib\n[CommandListFix]\nx = 1\n");
  put(library,"Notes/readme.txt","not a mod");
  put(cn,"models/Broken/model.json","invalid");
  put(base,"external/untouched.txt","keep");
  Files.createSymbolicLink(new File(library,"Pending/link").toPath(),new File(base,"external").toPath());
  List<Importer.Mod> candidates=Importer.list(library,new File(cn,"models"));
  put(files,"converted/Cached/model.json","{}");
  put(global,"models/otherclient/texture.json","{}");
  put(cn,"models/Late/model.json","{}");
  put(library,"AfterPrompt/main.ini",ini);
  List<String> removed=reopened.deleteUnconverted("cn",library,candidates);
  ok(removed.equals(Collections.singletonList("Pending")),"wrong cleanup set: "+removed);
  ok(!new File(library,"Pending").exists()&&new File(library,"AfterPrompt/main.ini").isFile()
      &&text(base,"external/untouched.txt").equals("keep")&&!new File(files,"converted-deleted/Pending").exists(),"unsafe source cleanup");
  ok(reopened.deleteUnconverted("cn",library,candidates).isEmpty(),"cleanup was not idempotent");
  ModelConverter.remove(base);System.out.println("Shared mods: PASS (one payload, migration and backups, global switches/variants/key events, local diagnostics and mappings, late-installed client, deletion)");
 }
}
