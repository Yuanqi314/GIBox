package com.gibox.tool;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.*;

public final class DirectImportTest {
    private static void require(boolean value,String message) {
        if(!value)throw new AssertionError(message);
    }
    private static File write(File dir,String name,String value) throws IOException {
        File f=new File(dir,name);
        Files.createDirectories(f.getParentFile().toPath());
        Files.write(f.toPath(),value.getBytes(StandardCharsets.UTF_8));
        return f;
    }
    private static void pendingFolders(File root) throws Exception {
        File library=new File(root,"library"),models=new File(root,"models");
        String ini="[TextureOverrideExample]\nhash = 01234567\n";
        write(new File(library,"Nested/inner"),"main.ini",ini);
        write(new File(library,"Loading"),"load.ini","[ResourceLS.0]\nfilename = a.png\n");
        write(new File(library,"Off"),"DISABLED foo.ini",ini);
        write(new File(library,"DISABLED folder"),"main.ini",ini);
        write(new File(library,".staging"),"main.ini",ini);
        write(new File(library,"Notes"),"notes.ini","[Constants]\nglobal $unused = 0\n");
        write(new File(library,"Library"),"lib.ini","namespace = Example\n[CustomShaderFoo]\ndraw = 3, 0\n");
        write(new File(library,"Already"),"main.ini",ini);
        write(new File(models,"Already"),"model.json","{}");
        File source=GimiPatternsTest.mod(library,"Geometry",GimiPatternsTest.ini("global $creditinfo = 0\n","","",""));
        Map<File,Importer.Mod> pending=new HashMap<>();
        for(Importer.Mod mod:Importer.list(library,models))
            if(Importer.pendingConversion(mod,models))pending.put(mod.source,mod);
        File nested=new File(library,"Nested"),loading=new File(library,"Loading");
        require(pending.keySet().equals(new HashSet<>(Arrays.asList(nested,loading,source))),
                "wrong folder conversion candidates "+pending.keySet());
        Importer.Mod stale=pending.get(nested);
        write(new File(models,stale.name),"model.json","{}");
        require(!Importer.pendingConversion(stale,models),"confirmation could overwrite a newer package");
        Files.delete(new File(loading,"load.ini").toPath());
        require(!Importer.pendingConversion(pending.get(loading),models),"removed INI was still selected");
        Importer.Mod geometry=pending.get(source);
        String original=ModLibrary.signature(source);
        Importer.reconvert(geometry,models,new File(root,"skeletons"),
                bytes->new byte[]{1,0,0,0,1,0,0,0,1,2,3,-1},new StringBuilder(),false);
        require(!Importer.pendingConversion(geometry,models)&&original.equals(ModLibrary.signature(source)),
                "folder conversion changed the source or left it pending");

        // A refresh should reuse the version it already read, but never reuse it
        // after the model is replaced. Exercise both sides of the upgrade gate.
        File built=new File(models,geometry.name);
        Map<String,Object> manifest=Json.obj(Json.read(new File(built,"model.json"),4L<<20),"model");
        for(int version:new int[]{GpuTextures.MODEL_VERSION,0}){
            manifest.put("gpuTextureVersion",version);
            write(built,"model.json",Json.write(manifest));
            Importer.Mod row=Importer.list(library,models).stream().filter(m->m.name.equals(geometry.name)).findFirst().get();
            require(row.needsTextureUpgrade()==(version<GpuTextures.MODEL_VERSION),"stale texture upgrade hint");
        }
    }
    private static void capturedLayouts(File dir) throws Exception {
        List<String> color=Arrays.asList("Diffuse","12345678"),light=Arrays.asList("LightMap","87654321");
        Object a=Json.of("ib","abcd1234","indexes",Arrays.asList(0,3,6),
                "textures",Arrays.asList(Arrays.asList(light,color),Arrays.asList(color,light),Arrays.asList(light,light)));
        Object b=Json.of("ib","abcd1234","indexes",Collections.singletonList(3),
                "textures",Collections.singletonList(Arrays.asList(light,color)));
        write(dir,"pc-hashes.json",Json.write(Json.of("characters",Collections.singletonList(
                Json.of("name","Synthetic","avatar",0,"components",Arrays.asList(a,b))))));
        require(ModTargets.index(dir).materialLayouts.equals(Collections.singletonMap("abcd1234#0",Arrays.asList("lightmap","diffuse"))),
                "only unambiguous complete material layouts should survive");
    }
    private static void allIb(File assets) throws Exception {
        ModTargets.Index index=ModTargets.index(assets);
        Map<String,Object> db=Json.obj(Json.read(new File(assets,"pc-hashes.json"),8L<<20),"PC");
        Set<String> hashes=new HashSet<>();
        int parts=0,roles=0,outfits=0,ambiguous=0,shared=0,unknown=0,correct=0,entries=0;
        for(Object raw:Json.arr(db.get("characters"),"characters",1,1024)){
            Map<String,Object> avatar=Json.obj(raw,"avatar");
            int intended=((Number)avatar.get("avatar")).intValue();
            boolean entry=false;
            Outfits.Outfit skin=Outfits.current().byPc((String)avatar.get("name"));
            for(Object p:Json.arr(avatar.get("components"),"components",1,16)){
                Map<String,Object> comp=Json.obj(p,"part");
                String h=(String)comp.get("ib");
                if(h.isEmpty())continue;
                parts++;hashes.add(h);
                List<Object> starts=Json.arr(comp.get("indexes"),"indexes",0,64);
                ModTargets.Rule match=new ModTargets.Rule();
                match.hash=h;match.resource="ib";
                Set<ModTargets.Target> all=new LinkedHashSet<>();
                for(Object value:starts.isEmpty()?Collections.singletonList(-1):starts){
                    match.first=((Number)value).longValue();
                    Set<ModTargets.Target> targets=index.match(match);
                    require(!targets.isEmpty(),"Missing PC component "+h+" at "+value);
                    all.addAll(targets);
                }
                boolean hit=all.stream().anyMatch(t->t.id==intended&&(skin==null||skin.prefab.equals(t.outfit)));
                if(hit){correct++;entry=true;}
                Set<Integer> ids=new HashSet<>();Set<String> skins=new HashSet<>();
                for(ModTargets.Target t:all){if(t.id>0){ids.add(t.id);if(!t.outfit.isEmpty())skins.add(t.outfit);} }
                if(ids.size()==1&&all.stream().allMatch(t->t.id>0))roles++;
                if(ids.size()==1&&skins.size()==1&&all.stream().allMatch(t->t.id>0))outfits++;
                if(all.size()>1)shared++;
                if(ids.size()>1||skins.size()>1||all.size()>1&&all.stream().anyMatch(t->t.id==0))ambiguous++;
                if(ids.isEmpty())unknown++;
            }
            if(entry)entries++;
        }
        require(parts==196&&hashes.size()==194&&entries==133&&correct==parts,"PC evidence coverage changed");
        System.out.printf(Locale.ROOT,"Direct import database: %d entries, %d IB hashes, %d parts, %d expected targets retained; " +
            "unique character %d, unique official skin %d, multiple candidates %d, shared %d, unrecognized role %d%n",
            entries,hashes.size(),parts,correct,roles,outfits,ambiguous,shared,unknown);
    }
    private static Map<String,List<String>> streams(File dir) throws Exception {
        byte[] blob=Files.readAllBytes(new File(dir,"model.bin").toPath());
        Map<String,Object> manifest=Fixtures.manifest(dir);
        Map<String,List<String>> out=new TreeMap<>();
        for(Object row:Json.arr(manifest.get("parts"),"parts",1,64)){
            Map<String,Object> part=Json.obj(row,"part");
            Map<String,Object> views=Json.obj(part.get("data"),"data");
            for(String field:Arrays.asList("positions","normals","tangents","indices","uv","weights")){
                List<Object> view=Json.arr(views.get(field),field,2,2);
                int offset=((Number)view.get(0)).intValue(),length=((Number)view.get(1)).intValue();
                out.computeIfAbsent(field,k->new ArrayList<>()).add(Base64.getEncoder().encodeToString(Arrays.copyOfRange(blob,offset,offset+length)));
            }
        }
        out.values().forEach(Collections::sort);
        return out;
    }
    private static void mixedCategories(File root) throws Exception {
        File mod=new File(root,"Mixed labels");
        String weapon=Json.write(Json.of("id",0,"kind","武器","outfit",""));
        String first=Json.write(Json.of("id",10000003,"kind","角色","outfit",""));
        String second=Json.write(Json.of("id",10000006,"kind","角色","outfit",""));
        for(String tags:Arrays.asList(weapon+","+first,first+","+weapon)){
            write(mod,ModTargets.FILE,"{\"automatic\":["+tags+"]}");
            ModTargets.Labels labels=ModTargets.read(mod);
            require(labels.automatic.size()==2&&labels.display().size()==1&&labels.display().iterator().next().id==10000003,
                    "an accessory added a standalone row to a character pack");
        }
        ModTargets.setManual(mod,Characters.LOADING,"");
        require(ModTargets.read(mod).display().iterator().next().id==Characters.LOADING,"manual category lost priority");
        ModTargets.setManual(mod,0,"");
        require(ModTargets.read(mod).display().iterator().next().id==10000003,"restoring automatic category failed");
        write(mod,ModTargets.FILE,"{\"automatic\":["+first+","+weapon+","+second+"]}");
        Set<Integer> ids=new LinkedHashSet<>();
        for(ModTargets.Target t:ModTargets.read(mod).display())ids.add(t.id);
        require(ids.equals(new LinkedHashSet<>(Arrays.asList(10000003,10000006))),"multi-character groups changed");
        write(mod,ModTargets.FILE,"{\"automatic\":["+weapon+"],\"candidates\":["+first+"]}");
        require("武器".equals(ModTargets.read(mod).display().iterator().next().kind),"an uncertain character hid a weapon");
    }
    private static void sceneCategories(File root,File assets) throws Exception {
        File library=new File(root,"library"),models=new File(root,"converted");
        File mod=new File(library,"Object");
        for(String hash:Arrays.asList("708a8fef","ddcd0f8b")){
            write(mod,"object.ini","[TextureOverrideObject]\nhash = "+hash+"\nmatch_first_index = 0\n");
            ModTargets.Labels labels=ModTargets.identify(mod,assets);
            require(labels.display().size()==1&&labels.display().iterator().next().kind.equals("其他"),
                    "known non-character geometry missing from Other");
        }
        write(mod,"object.ini","[ShaderOverrideObject]\nhash = 708a8fef\n");
        require(ModTargets.identify(mod,assets).display().isEmpty(),"shader mistaken for geometry");
        write(mod,ModTargets.FILE,"{\"automatic\":[],\"manual\":null}");
        write(new File(models,"Object"),"model.json", Json.write(Json.of("format","gibox-model","version",3,
                "name","Object","generation","one","character",Json.of("id",Characters.SCENE,
                "targets",Collections.singletonList(Json.of("target",Json.of("mesh","LoginScene_Door01_Vo")))))));
        Importer.Mod cached=Importer.list(library,models).get(0);
        require(cached.converted&&cached.id==Characters.LOADING&&cached.targets.display().iterator().next().kind.equals("其他"),
                "empty legacy labels hid the converted Other category");
        ModTargets.setManual(mod,Characters.SCENE,"");
        require(Importer.list(library,models).get(0).targets.display().iterator().next().id==Characters.SCENE,
                "manifest overrode a manual category");
    }
    private static void iniBundles(File root,File assets)throws Exception{
        File mod=new File(root,"Independent parts");
        String staticPart="[TextureOverrideModel]\nhash=13572468\nvb0=ResourceVertices\n"+
            "[TextureOverrideIndex]\nhash=abcdef01\nhandling=skip\ndrawindexed=auto\n"+
            "[TextureOverridePart]\nhash=abcdef01\nmatch_first_index=0\nib=ResourceIndex\n"+
            "[ResourceVertices]\ntype=Buffer\nstride=28\nfilename=one.buf\n"+
            "[ResourceIndex]\ntype=Buffer\nformat=DXGI_FORMAT_R32_UINT\nfilename=one.ib\n";
        File first=write(mod,"one.ini",staticPart);
        File second=write(mod,"two.ini",staticPart.replace("13572468","13572469").replace("abcdef01","abcdef02"));
        ModLibrary.setOverride(mod,"ini",first.getName());
        write(mod,"Citlali.ini","[TextureOverrideImage]\nhash=12121212\nthis=ResourceImage\n");
        require(ModConfig.schemeInis(mod).isEmpty()&&ModConfig.activeInis(mod).size()==3,"independent meshes excluded by stale scheme");
        write(mod,ModTargets.FILE,"{\"automatic\":[],\"manual\":{\"id\":10000063,\"kind\":\"角色\"}}");
        require(ModTargets.read(mod).needsRefresh,"old empty classification");
        ModTargets.refresh(mod,assets);
        ModTargets.Labels labels=ModTargets.read(mod);
        require(!ModTargets.read(mod).needsRefresh&&labels.manual.id==10000063&&labels.automatic.size()==1&&
            labels.automatic.iterator().next().id==10000107,"texture INI label or manual override lost");
        write(mod,second.getName(),staticPart.replace("13572468","13572469"));
        require(ModConfig.schemeInis(mod).size()==2&&!ModConfig.activeInis(mod).contains(second),"conflicting IB schemes were combined");

        Importer.setScheme(mod,"");
        require(Importer.iniOverride(mod).isEmpty()&&ModConfig.activeInis(mod).contains(second),
                "restoring recursive loading lost a conflicting geometry file");
        File sorted=new File(root,"Recursive");
        File nested=write(sorted,"a/q/2.ini","[Constants]\nglobal $x=1\n");
        File peer=write(sorted,"B/m.ini","[Constants]\nglobal $x=2\n");
        File rootFile=write(sorted,"Z.ini","[Constants]\nglobal $x=3\n");
        File local=write(sorted,"a/Z.ini","[Constants]\nglobal $x=4\n");
        File early=write(sorted,"b.ini","[Constants]\nglobal $x=5\n");
        write(sorted,"disabled test/x.ini","[Present]\n");
        write(sorted,"a/DISABLED_local.ini","[Present]\n");
        write(sorted,"a/desktop.ini","[Present]\n");
        require(ModConfig.activeInis(sorted).equals(Arrays.asList(early,rootFile,local,nested,peer)),
                "recursive order must load files before case-insensitively sorted directories");
        File src=new File(root,"Tag evidence");
        StringBuilder table=new StringBuilder("[TextureOverrideSampleTagDiffuse]\nhash=aaaa1111\nfilter_index=23\n"+
            "[ResourceColor]\nfilename=one.dds\n[TextureOverrideSegment]\nhash=bbbb2222\nmatch_first_index=12\n");
        for(int i=0;i<3;i++)table.append("local $t"+i+" = ps-t"+i+"\nif $t"+i+" == 23\nps-t"+i+"=ResourceColor\nendif\n");
        Map<String,Set<String>> ranges=new HashMap<>();
        for(boolean complete:new boolean[]{false,true}){
            File f=write(src,"sample.ini",complete?table.toString():table.toString().replace("$t2 == 23","$t2 == 24"));
            TextureMod.diffuseEvidence(new ModelConverter.Ini(src,f),Collections.singleton("aaaa1111"),ranges,new HashSet<>());
            require(complete?Collections.singleton("aaaa1111").equals(ranges.get("bbbb2222#12")):ranges.isEmpty(),"asymmetric filter accepted or symmetric table lost");
        }
    }
    public static void main(String[] args) throws Exception {
        File assets=new File(args[0]);
        Outfits.use(Outfits.load(new File(assets,"outfits.json")));
        allIb(assets);
        File root=Files.createTempDirectory("gibox-direct-import").toFile();
        try {
            capturedLayouts(new File(root,"PC layouts"));
            pendingFolders(new File(root,"Pending folders"));
            iniBundles(root,assets);
            mixedCategories(root);
            sceneCategories(new File(root,"Scene categories"),assets);
            File mod=new File(root,"Arbitrary label");
            write(mod,"a.ini","[TextureOverrideFirst]\nhash = 24a33401\n");
            File costumes=new File(root,"Classification");
            write(costumes,"a.ini","[TextureOverrideOutfit]\nhash = 83a9116d\n[TextureOverrideBase]\nhash = 33a92492\n");
            ModTargets.refresh(costumes,assets);
            ModTargets.Labels labels=ModTargets.read(costumes);
            require(labels.automatic.size()==1&&labels.automatic.iterator().next().outfit.isEmpty(),"auto classification inferred an outfit");
            String prefab=Outfits.current().byPc("ShenheFrostFlower").prefab;
            ModTargets.setManual(costumes,10000063,prefab);
            ModTargets.refresh(costumes,assets);
            require(prefab.equals(ModTargets.read(costumes).manual.outfit),"refresh lost the manual outfit");
            write(costumes,ModTargets.FILE,"{\"automatic\":[{\"id\":10000063,\"kind\":\"角色\",\"outfit\":\""+prefab+"\"}]}");
            require(ModTargets.read(costumes).automatic.iterator().next().outfit.isEmpty(),"legacy label still suggested a skin");
            String original=ModLibrary.signature(mod);
            ModTargets.refresh(mod,assets);
            ModTargets.setManual(mod,10000003,"");
            require(ModTargets.read(mod).manual.id==10000003&&original.equals(ModLibrary.signature(mod)),
                "manual category changed the conversion signature");

            File source=GimiPatternsTest.mod(root,"Unlabelled GPU model",GimiPatternsTest.ini("global $creditinfo = 0\n","","",""));
            File emptyBones=new File(root,"no-skeleton-library"),models=new File(root,"models");
            ModelConverter.TextureDecoder decoder=bytes->new byte[]{1,0,0,0,1,0,0,0,1,2,3,-1};
            Importer.Result result=Importer.convertAuto(source,models,emptyBones,decoder,new StringBuilder(),false);
            ModelManifest manifest=ModelManifest.read(result.model);
            require(manifest.character()==0&&manifest.names.isEmpty(),"direct model inherited a character identity");
            require(!emptyBones.exists(),"direct model required a skeleton directory");
            File stockBones=GimiPatternsTest.bones(root);
            ModelConverter.Options stockOptions=new ModelConverter.Options().variants(true).fallback("Body");
            stockOptions.indexedVulkan=true;
            File stock=ModelConverter.convert(source,stockBones,new File(models,"stock"),10000107,stockOptions,decoder,new StringBuilder());
            require(streams(stock).equals(streams(result.model)),
                "the same valid geometry with and without skeleton data differs");

            byte[] packed=Files.readAllBytes(new File(result.model,"model.bin").toPath());
            ModTargets.setManual(source,10000003,"");
            Importer.Result relabelled=Importer.convertAuto(source,models,emptyBones,decoder,new StringBuilder(),false);
            require(Arrays.equals(packed,Files.readAllBytes(new File(relabelled.model,"model.bin").toPath())),
                "manual classification altered Vulkan geometry");

            // A nested this assignment is executed by the texture companion. The
            // misleading section name must not bake a texture onto the skinned draw.
            String nestedCfg=GimiPatternsTest.ini("","","","")
                .replace("ps-t0 = ResourceCitlaliHeadDiffuse\n","")
                +"\n[TextureOverrideCitlaliHeadDiffuse]\nhash=abcd9988\nrun=CommandListA\n"
                +"[CommandListA]\npre run=CommandListB\n[CommandListB]\nthis=ref ResourceCitlaliHeadDiffuse\n";
            File nestedThis=GimiPatternsTest.mod(root,"Nested texture",nestedCfg);
            File nestedResult=Importer.convertAuto(nestedThis,models,emptyBones,decoder,new StringBuilder(),false).model;
            List<File> nestedParts=ModelManifest.bundleParts(nestedResult);
            require(nestedParts.size()==2,"nested this missing from model bundle");
            File mesh=nestedParts.get(0),images=nestedParts.get(1);
            Map<String,Object> meta=Json.obj(Json.read(new File(images,"texture.json"),4L<<20),"manifest");
            require(meta.containsKey("gpuIni")&&meta.get("textures").toString().contains("citlaliheaddiffuse"),
                "nested override resource absent from companion "+meta.keySet());
            require(!Fixtures.material(mesh,"Material0").containsKey("main"),"name-based texture baked into model");

            String faces=GimiPatternsTest.ini("global $choice = 0","","","")
                +"\n[TextureOverrideFaceDiffuse]\nhash=ab128888\nrun=CommandListImages\n"
                +"[CommandListImages]\nif $choice == 2\nps-t0 = ResourceSun\nelse if $choice == 3\nps-t0 = ResourceMoon\nendif\n"
                +"[ResourceSun]\nfilename = sun.jpg\n[ResourceMoon]\nfilename = moon.jpeg\n";
            File expressive=GimiPatternsTest.mod(root,"Variants",faces);
            GimiPatternsTest.put(expressive,"sun.jpg",new byte[128]);
            GimiPatternsTest.put(expressive,"moon.jpeg",new byte[129]);
            List<File> variants=ModelManifest.bundleParts(Importer.convertAuto(expressive,models,emptyBones,decoder,new StringBuilder(),false).model);
            require(variants.size()==2,"conditional ps-t0 missing from bundle");
            String textures=Json.obj(Json.read(new File(variants.get(1),"texture.json"),4L<<20),"manifest").get("textures").toString();
            require(textures.contains("resourcesun")&&textures.contains("resourcemoon"),"inactive image dropped "+textures);

            File mixed=GimiPatternsTest.mod(root,"MixedGeometry",GimiPatternsTest.ini("","","",""));
            String staticIni="[TextureOverrideStream]\nhash=88aa9988\nvb0=ResourcePacked\n"
                +"[TextureOverrideIndices]\nhash=99bb9988\nhandling=skip\ndrawindexed=auto\n"
                +"[TextureOverridePart]\nhash=99bb9988\nmatch_first_index=0\nib=ResourceIndex\n"
                +"[ResourcePacked]\ntype=Buffer\nstride=28\nfilename=packed.buf\n"
                +"[ResourceIndex]\ntype=Buffer\nformat=DXGI_FORMAT_R16_UINT\nfilename=part.ib\n";
            GimiPatternsTest.put(mixed,"static.ini",staticIni);
            byte[] vb=new byte[3*28];
            for(int j=0;j<vb.length;j+=28){vb[j+7]=0x3c;vb[j+9]=127;vb[j+24]=127;vb[j+27]=127;}
            GimiPatternsTest.put(mixed,"packed.buf",vb);
            GimiPatternsTest.put(mixed,"part.ib",new byte[]{0,0,1,0,2,0});
            List<File> pieces=ModelManifest.bundleParts(Importer.convertAuto(mixed,models,emptyBones,decoder,new StringBuilder(),false).model);
            int rigidCount=0;
            for(File piece:pieces)if(Boolean.TRUE.equals(Fixtures.part(piece,0).get("rigid")))rigidCount++;
            require(pieces.size()==2&&rigidCount==1,"packed VB0 and skinned geometry mixed");

            File library=new File(root,"android/data/library");
            File nestedMod=new File(library,"Aliased import (2)");
            File nestedIni=new File(nestedMod,"Merged");
            Importer.copy(source,nestedIni,0);
            File aliasedLibrary=new File(root,"user-library");
            Files.createSymbolicLink(aliasedLibrary.toPath(),library.toPath());
            File archivedIni=new File(nestedIni,"Citlali.ini");
            String layout=new String(Files.readAllBytes(archivedIni.toPath()),StandardCharsets.UTF_8)
                .replace("filename = CitlaliPosition.buf","filename = .\\CitlaliPosition.buf");
            write(nestedIni,archivedIni.getName(),layout);
            File aliasMod=new File(aliasedLibrary,nestedMod.getName());
            // Simulate two distinct mount names that survive canonicalization on Android.
            require("Merged/Citlali.ini".equals(ModConfig.relativeInside(aliasMod,archivedIni)),
                "same directory through another mount lost the nested INI path");
            require("".equals(ModConfig.relativeInside(aliasMod,nestedMod)),
                "the MOD root through another mount was not recognized");
            require(ModConfig.relativeInside(aliasMod,new File(library,"OutsidePosition.buf"))==null,
                "a sibling of the MOD was accepted through an alias");
            File aliasedOutput=Importer.convertAuto(aliasMod,models,emptyBones,decoder,new StringBuilder(),false).model;
            require(streams(aliasedOutput).equals(streams(result.model)),"aliased root changed nested geometry paths");
            Files.copy(new File(nestedIni,"CitlaliPosition.buf").toPath(),new File(library,"OutsidePosition.buf").toPath());
            write(nestedIni,archivedIni.getName(),layout.replace(".\\CitlaliPosition.buf","..\\..\\OutsidePosition.buf"));
            try {
                Importer.convertAuto(aliasMod,models,emptyBones,decoder,new StringBuilder(),false);
                throw new AssertionError("accepted a resource outside the aliased MOD root");
            } catch(IllegalArgumentException expected) {
                require(expected.getMessage().contains("资源超出 MOD 目录"),expected.toString());
            }
            File escape=new File(nestedIni,"Redirect.buf");
            Files.createSymbolicLink(escape.toPath(),new File(library,"OutsidePosition.buf").toPath());
            write(nestedIni,archivedIni.getName(),layout.replace(".\\CitlaliPosition.buf","redirect.buf"));
            try {
                Importer.convertAuto(aliasMod,models,emptyBones,decoder,new StringBuilder(),false);
                throw new AssertionError("case-insensitive lookup accepted an external symlink");
            } catch(IllegalArgumentException expected) {
                require(expected.getMessage().contains("资源超出 MOD 目录"),expected.toString());
            }
            Files.delete(escape.toPath());
            Files.delete(aliasedLibrary.toPath());

            File ordered=new File(root,"Ordered keys");
            write(ordered,"z.ini","[Constants]\nglobal $mode=0\n[KeyParent]\nkey=F2\ntype=cycle\n$mode=0,1\n");
            write(ordered,"a/entry.ini","[Constants]\nglobal $mode=0\n[KeyChild]\nkey=F3\ntype=cycle\n$mode=0,1\n"+
                "[TextureOverrideTint]\nhash=edcba987\nthis=ResourceImage\n[ResourceImage]\nfilename=image.dds\n");
            GimiPatternsTest.put(new File(ordered,"a"),"image.dds",new byte[]{11});
            File ot=Importer.convertAuto(ordered,models,emptyBones,decoder,new StringBuilder(),false).model;
            ModelManifest orderedKeys=ModelManifest.read(ot);
            require(orderedKeys.keys.size()==2&&orderedKeys.keys.get(0).section.equals("KeyParent")
                &&orderedKeys.keys.get(1).section.equals("KeyChild")&&orderedKeys.mainKeyFile==1,
                "key event indexes differ from runtime namespace order");
            // Same IB in two folders: report it but do not pick a winner at import time.
            File conflict=new File(root,"Overlapping");
            String variant=GimiPatternsTest.ini("global $creditinfo = 0\n","","","");
            for(int priority:new int[]{2,1})
                GimiPatternsTest.mod(conflict,"part"+priority,variant.replace("hash = 44444444","hash = 44444444\nmatch_priority = "+priority));
            StringBuilder warnings=new StringBuilder();
            File both=Importer.convert(conflict,10000107,models,emptyBones,decoder,warnings,false).model;
            require(ModelManifest.bundleParts(both).size()==2&&warnings.toString().contains("44444444#"),
                "legacy avatar import did not load the complete package: "+warnings);
            for(File part:ModelManifest.bundleParts(both))
                require(new File(part,"logic/1.ini").isFile(),"missing sibling in INI session");
            Importer.setScheme(conflict,"part2/Citlali.ini");
            require(ModConfig.activeInis(conflict).size()==1,"explicit filter lost");
            Importer.setScheme(conflict,"");
            require(ModConfig.activeInis(conflict).size()==2,"recursive load not restored");
            File combined=new File(root,"Combined collection");
            Files.createDirectories(combined.toPath());
            Importer.copy(source,new File(combined,"base"),0);
            Importer.copy(source,new File(combined,"another"),0);
            File second=ModConfig.geometryInis(new File(combined,"another")).get(0);
            String body=new String(Files.readAllBytes(second.toPath()),StandardCharsets.UTF_8);
            body=body.replaceAll("(?m)(hash\\s*=\\s*)([0-9a-fA-F]{8})", "$1b$2").replaceAll("(?m)(hash\\s*=\\s*)(b[0-9a-fA-F]{7})[0-9a-fA-F]", "$1$2");
            Files.write(second.toPath(),body.getBytes(StandardCharsets.UTF_8));
            File combinedOutput=Importer.convertAuto(combined,models,emptyBones,decoder,new StringBuilder(),false).model;
            require(ModelManifest.bundleParts(combinedOutput).size()==2,"converted two meshes as separate MODs");
            require(Importer.list(root,models).stream().filter(m->m.name.equals(combined.getName())).count()==1,
                "the collection does not have one stable App identity");
            for(File part:ModelManifest.bundleParts(combinedOutput)){
                Map<String,Object> json=Json.obj(Json.read(new File(part,"model.json"),4L<<20),"model");
                Map<String,Object> logic=Json.obj(json.get("logic"),"logic");
                require(Json.arr(logic.get("files"),"files",2,2).size()==2,"original INI scope was split");
            }

            File palettes=new File(root,"recorded-palettes");
            write(palettes,"device-hashes.json",Json.write(Json.of("meshes",Arrays.asList(
                Json.of("ib","44444444","bones",2),Json.of("ib","b4444444","bones",2)))));
            File paletteRoot=new File(palettes,"skeletons");
            try(ModelConverter.BoneReview review=new ModelConverter.BoneReview()){
                Importer.convertAuto(combined,models,paletteRoot,decoder,new StringBuilder(),false,review);
                require(!review.needsConfirmation(),"ordinary bundle should publish without a warning");
            }
            File manifestFile=new File(combinedOutput,ModelManifest.BUNDLE);
            byte[] previous=Files.readAllBytes(manifestFile.toPath());
            for(String folder:Arrays.asList("base","another")){
                File blendFile=new File(combined,folder+"/CitlaliBlend.buf");
                java.nio.ByteBuffer blend=java.nio.ByteBuffer.wrap(Files.readAllBytes(blendFile.toPath()))
                    .order(java.nio.ByteOrder.LITTLE_ENDIAN);
                blend.putFloat(4,.25f).putInt(20,12);
                Files.write(blendFile.toPath(),blend.array());
            }
            try(ModelConverter.BoneReview review=new ModelConverter.BoneReview()){
                Importer.convertAuto(combined,models,paletteRoot,decoder,new StringBuilder(),false,review);
                require(review.needsConfirmation()&&review.ignoredLinks()==2,"bundle needs one combined review");
                require(Arrays.equals(previous,Files.readAllBytes(manifestFile.toPath())),"bundle changed before approval");
                review.accept();
                require(!Arrays.equals(previous,Files.readAllBytes(manifestFile.toPath())),"accepted bundle not installed");
                require(ModelManifest.bundleParts(combinedOutput).size()==2,"lost a bundle member");
            }

            File malformed=new File(root,"Section boundary");
            write(malformed,"mixed.ini","[TextureOverrideMesh]\nhash = 12121212\n[Broken\nhash = 32323232\n");
            ModelConverter.Ini parsed=new ModelConverter.Ini(malformed,new File(malformed,"mixed.ini"));
            require(parsed.section("TextureOverrideMesh").lines.equals(Collections.singletonList("hash = 12121212")),
                "broken header changed the preceding hash");

            // A controller owns an absolute selector shared by independent mesh files.
            File switched=new File(root,"Switched models");
            write(switched,"controller.ini","namespace = Menu\\Current\n[Constants]\nglobal persist $choice = -1\n"+
                "[KeyChoose]\nkey = x\ntype = cycle\n$choice = 2,7\n");
            for(int value:new int[]{2,7}){
                String guard="if $\\Menu\\Current\\choice == "+value+"\n";
                StringBuilder guarded=new StringBuilder();
                boolean inside=false;
                for(String line:GimiPatternsTest.ini("","","","").split("\n")){
                    if(inside&&line.startsWith("[")){guarded.append("endif\n");inside=false;}
                    guarded.append(line).append('\n');
                    if(line.startsWith("hash = ")){guarded.append(guard);inside=true;}
                }
                String otherMesh=guarded.substring(guarded.indexOf("[TextureOverride"))
                    .replace("Citlali","Accessory").replace("11111111","11111112").replace("22222222","22222223")
                    .replace("33333333","33333334").replace("44444444","44444445");
                File folder=GimiPatternsTest.mod(switched,"part"+value,guarded+"\n"+otherMesh);
                for(File asset:folder.listFiles())if(!asset.getName().endsWith(".ini"))
                    Files.copy(asset.toPath(),new File(folder,asset.getName().replace("Citlali","Accessory")).toPath());
            }
            require(Importer.schemes(switched).isEmpty(),"linked geometry branches offered as exclusive conversion schemes");
            File selectedOutput=Importer.convertAuto(switched,models,emptyBones,decoder,new StringBuilder(),false).model;
            Set<Integer> enabled=new HashSet<>();
            for(File child:ModelManifest.bundleParts(selectedOutput)){
                Map<String,Object> manifestPart=Json.obj(Json.read(new File(child,"model.json"),4L<<20),"model");
                Map<String,Object> logic=Json.obj(manifestPart.get("logic"),"logic");
                Map<String,Object> selector=Json.obj(logic.get("geometrySelector"),"selector");
                require("$\\menu\\current\\choice".equals(selector.get("variable")),"qualified reference truncated");
                enabled.add(((Number)selector.get("value")).intValue());
                Set<String> inputs=new HashSet<>();
                for(Object rawPass:Json.arr(logic.get("passes"),"passes",1,32)){
                    Map<String,Object> bindings=Json.obj(Json.obj(rawPass,"pass").get("bindings"),"bindings");
                    if(!bindings.containsKey("ib"))inputs.add(bindings.get("vb0")+":"+bindings.get("vb1"));
                }
                require(inputs.equals(new HashSet<>(Arrays.asList("11111111:22222222","11111112:22222223"))),
                    "mixed independent skin sources "+inputs);
                require(Json.arr(logic.get("files"),"files",3,3).size()==3,"lost controller or sibling INI");
            }
            require(enabled.equals(new HashSet<>(Arrays.asList(2,7))),"wrong gated models "+enabled);
            require(new ModelConverter.Expr("$\\Menu\\Current\\choice == 7",
                Collections.singletonMap("$\\menu\\current\\choice",7)).eval()==1,"qualified expression");
            try{
                new ModelConverter.Expr("$\\missing\\choice",Collections.emptyMap()).eval();
                throw new AssertionError("undefined reference silently accepted");
            }catch(IllegalArgumentException expected){
                require(expected.getMessage().contains("$\\missing\\choice"),expected.toString());
            }

            File uiCollection=new File(root,"Texture and profile");
            write(uiCollection,"Texture.ini","[TextureOverrideDiffuse]\nhash = 1d1a05b8\nthis = ResourceDiffuse\n[ResourceDiffuse]\nfilename = Diffuse.png\n");
            write(uiCollection,"Profile.ini","[ShaderOverrideAvatar]\nhash = 683a3517523f9dee\nps-t0 = ResourceAvatar\n[ResourceAvatar]\nfilename = Avatar.png\n");
            byte[] png=java.nio.ByteBuffer.allocate(20).putLong(0x89504e470d0a1a0aL).putInt(0).putInt(0x49444154).putInt(0).array();
            Files.write(new File(uiCollection,"Diffuse.png").toPath(),png);
            Files.write(new File(uiCollection,"Avatar.png").toPath(),png);
            File uiOutput=Importer.convertAuto(uiCollection,models,emptyBones,decoder,new StringBuilder(),false).model;
            List<File> uiParts=ModelManifest.bundleParts(uiOutput);
            require(uiParts.size()==2&&TextureMod.is(uiParts.get(0))&&LoadingImages.Profile.is(uiParts.get(1)),
                "independent texture and dedicated UI were not retained together");

            float[] weights={1.0f,1.0e-8f,0f,0f};
            ModelConverter.validateIndexedWeights(weights);
            require(weights[0]==1.0f&&weights[1]==1.0e-8f,"positive author weight was rewritten");
            try {
                ModelConverter.validateIndexedWeights(new float[]{1f,Float.NaN,0f,0f});
                throw new AssertionError("non-finite author weight accepted");
            } catch(IllegalArgumentException expected) {}
            System.out.println("Direct import: role-free geometry equals full skeleton conversion, one identity for multiple active INIs, manual labels leave blob bytes intact");
        } finally { ModelConverter.remove(root); }
    }
}
