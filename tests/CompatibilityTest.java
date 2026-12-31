package com.gibox.tool;

import java.io.File;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.*;

/** Regression inputs matching the uploaded legacy Nahida and HoHE package structures. Host-only. */
public final class CompatibilityTest {
    private static void ok(boolean value,String detail){if(!value)throw new AssertionError(detail);}
    private static final ModelConverter.TextureDecoder DECODE = image -> ByteBuffer.allocate(12).order(ByteOrder.LITTLE_ENDIAN)
        .putInt(1).putInt(1).putInt(image[0]&255).array();
    private static int pixel(File out,Map<String,Object> material,String role)throws Exception{
        return Fixtures.view(out,Json.obj(material.get(role),role).get("data")).getInt(0);
    }
    private static void largeOutfits(File base)throws Exception{
        StringBuilder globals=new StringBuilder(),keys=new StringBuilder(),draws=new StringBuilder();
        int[] sizes={2,3,3,4,9};
        int offset=0;
        for(int k=0;k<sizes.length;k++){
            String name="$group"+k;
            globals.append("global persist ").append(name).append(" = 0\n");
            keys.append("\n[KeyGroup").append(k).append("]\nkey = ").append((char)('a'+k)).append("\ntype = cycle\n").append(name).append(" = ");
            for(int value=0;value<sizes[k];value++){
                if(value!=0)keys.append(',');
                keys.append(value);
                draws.append("if ").append(name).append(" == ").append(value).append("\ndrawindexed = 3,").append(offset).append(",0\nendif\n");
                offset+=3;
            }
            keys.append('\n');
        }
        String ini=GimiPatternsTest.ini(globals.toString(),"",draws.toString(),"").replace("drawindexed = auto\n","")+keys;
        File src=GimiPatternsTest.mod(base,"many-choices",ini),out=new File(base,"many-choices-out");
        for(String part:Arrays.asList("Head","Body")){
            ByteBuffer ib=ByteBuffer.allocate(offset*4).order(ByteOrder.LITTLE_ENDIAN);
            for(int i=0;i<offset;i++)ib.putInt(i%3+(part.equals("Body")?3:0));
            GimiPatternsTest.put(src,"Citlali"+part+".ib",ib.array());
        }
        StringBuilder log=new StringBuilder();
        ModelConverter.convert(src,null,out,10000107,new ModelConverter.Options().variants(true).fallback("Body"),DECODE,log);
        File manifest=new File(out,"model.json");
        Map<String,Object> logic=Json.obj(Json.obj(Json.read(manifest,4L<<20),"model").get("logic"),"logic");
        Json.arr(logic.get("variants"),"variants",648,648);
        Json.arr(logic.get("drawBlocks"),"drawBlocks",1,42);
        ok(ModelManifest.read(out).keys.size()==5,"all cycle keys remain available");
        if(nativeChecker!=null)ok(new ProcessBuilder(nativeChecker,out.getAbsolutePath()).inheritIO().start().waitFor()==0,"all large outfit choices replay");
        System.out.println("Large outfits: PASS (648 choices, 5 keys, manifest "+manifest.length()+" bytes)");
    }
    private static void legacy(File base)throws Exception{
        for(int mode=0;mode<3;mode++){
            String bindings="ps-t0 = ResourceNormalData\nif $swapvar == 4\nps-t1 = ResourceOtherColor\nelse\nps-t1 = ResourceColorData\nendif\nps-t2 = ResourceMaskData\n"
                +(mode==1?"run = CommandList\\global\\ORFix\\NNFix\n":"");
            String text=GimiPatternsTest.ini("global persist $swapvar = 0\n","",bindings,"")
                .replace("44444444",mode==2?"aabbccdd":"8b268d05")
                +"\n[KeySwap]\nkey = r\ntype = cycle\n$swapvar = 0,1,2,3,4\n"
                +"[ResourceNormalData]\nfilename = FalseDiffuse.dds\n[ResourceColorData]\nfilename = FalseLightMap.dds\n"
                +"[ResourceOtherColor]\nfilename = OtherLightMap.dds\n[ResourceMaskData]\nfilename = FalseShadow.dds\n";
            File src=GimiPatternsTest.mod(base,"legacy"+mode,text),out=new File(base,"legacy-out"+mode);
            GimiPatternsTest.put(src,"FalseDiffuse.dds",new byte[]{11});GimiPatternsTest.put(src,"FalseLightMap.dds",new byte[]{22});
            GimiPatternsTest.put(src,"OtherLightMap.dds",new byte[]{44});GimiPatternsTest.put(src,"FalseShadow.dds",new byte[]{33});
            // Same numeric index data, encoded as the original legacy package's R16 stream.
            GimiPatternsTest.put(src,"CitlaliHead.ib",ByteBuffer.allocate(6).order(ByteOrder.LITTLE_ENDIAN).putShort((short)0).putShort((short)1).putShort((short)2).array());
            GimiPatternsTest.put(src,"CitlaliBody.ib",ByteBuffer.allocate(6).order(ByteOrder.LITTLE_ENDIAN).putShort((short)3).putShort((short)4).putShort((short)5).array());
            GimiPatternsTest.put(src,"Citlali.ini",text.replace("R32_UINT","R16_UINT"));
            StringBuilder log=new StringBuilder();ModelConverter.convert(src,null,out,10000073,new ModelConverter.Options().variants(true).fallback("Body"),DECODE,log);
            // Outfit logic data: one record per distinct drawn result, with its value of the variant variable; the
            // native check sets each outfit's values in the logic and needs the driver to pick that outfit.
            Object logicData=Json.obj(Json.read(new File(out,"model.json"),4L<<20),"model").get("logic");
            if(mode==0){List<Object> variants=Json.arr(Json.obj(logicData,"logic").get("variants"),"variants",2,2);
                ok(Json.obj(Json.obj(variants.get(0),"v").get("assignment"),"a").equals(Json.of("$swapvar",0L))||Json.obj(Json.obj(variants.get(0),"v").get("assignment"),"a").get("$swapvar").equals(0.0),"first outfit: "+variants.get(0));
                ok(((Number)Json.obj(Json.obj(variants.get(1),"v").get("assignment"),"a").get("$swapvar")).intValue()==4&&Json.obj(Json.obj(variants.get(1),"v").get("draws"),"d").toString().contains("ps-t1=file:otherlightmap.dds"),"the outfit that differs: "+variants.get(1));
                if(nativeChecker!=null){Process check=new ProcessBuilder(nativeChecker,out.getAbsolutePath()).inheritIO().start();ok(check.waitFor()==0,"the native driver picks every converted outfit");}
                // The mod's cycle key is offered to the App, and the App reads the same list back.
                List<Object> keys=Json.arr(Json.obj(logicData,"logic").get("keys"),"keys",1,8);boolean swap=false;for(Object k:keys)swap|=Json.obj(k,"key").get("section").equals("KeySwap")&&Json.obj(k,"key").get("type").equals("cycle");
                ok(swap&&ModelManifest.read(out).keys.size()==keys.size(),"logic keys: "+keys);}
            if(mode==1){ok(logicData!=null,"NNFix keeps live logic: "+log);
                if(nativeChecker!=null)ok(new ProcessBuilder(nativeChecker,out.getAbsolutePath()).inheritIO().start().waitFor()==0,"native NNFix material snapshots");}
            for(int state=0;state<5;state++)for(Object raw:Fixtures.draws(out,0,Fixtures.set("$swapvar",state))){
                Map<String,Object> draw=Json.obj(raw,"draw"),m=Fixtures.material(out,(String)draw.get("material"));
                if(mode!=1){ok(pixel(out,m,"main")== (state==4?44:22),"identical three-slot layouts must select the same color for any IB");
                    ok(pixel(out,m,"lightmap")==33&&pixel(out,m,"normalmap")==11,"legacy mask/normal roles");}
                else {ok(pixel(out,m,"main")==11&&pixel(out,m,"lightmap")== (state==4?44:22),"explicit NNFix overrides the normal layout");
                    ok(!m.containsKey("normalmap"),"no inferred normal on NNFix");}
            }
            ok((mode!=0)||log.toString().contains("优先于文件名"),"layout decision must be explained");
        }
    }
    private static void geometryRouting(File base)throws Exception{
        String standalone="[TextureOverrideA]\nhash=12345678\npre vb0=reference no_view_cache ResourceLink\n"
            +"draw=3,0\n[ResourceActual]\ntype=Buffer\nformat=R32G32B32_FLOAT\nfilename=Position.buf\n"
            +"[ResourceOther]\ntype=Buffer\nstride=32\nfilename=Blend.buf\n";
        File src=GimiPatternsTest.mod(base,"raw-vertex",standalone.replace("pre vb0","ResourceLink=ref ResourceActual\npre vb0"));
        ok(ModelConverter.independentGeometry(new ModelConverter.Ini(src)),"unbound Blend or filenames routed an independent VB to skin");
        String cfg=GimiPatternsTest.ini("","","","")
            .replace("TextureOverrideCitlaliHead]","TextureOverrideRangeZ]")
            .replace("TextureOverrideCitlaliBody]","TextureOverrideRangeA]")
            .replace("TextureOverrideCitlaliPosition]","TextureOverrideOpaqueX]")
            .replace("TextureOverrideCitlaliBlend]","TextureOverrideOpaqueY]")
            .replace("TextureOverrideCitlaliTexcoord]","TextureOverrideOpaqueZ]")
            .replace("vb0 = ResourceCitlaliPosition","pre vb0 = ref no_view_cache ResourceCitlaliPosition")
            .replace("CitlaliPosition.buf","raw.vb0").replace("CitlaliBlend.buf","weights.data")
            .replace("CitlaliTexcoord.buf","attributes.data");
        src=GimiPatternsTest.mod(base,"geometry-slots",cfg);
        for(String[] rename:new String[][]{{"CitlaliPosition.buf","raw.vb0"},{"CitlaliBlend.buf","weights.data"},{"CitlaliTexcoord.buf","attributes.data"}})
            Files.move(new File(src,rename[0]).toPath(),new File(src,rename[1]).toPath());
        ok(!ModelConverter.independentGeometry(new ModelConverter.Ini(src)),"VB layout lost to filename extension");
        File out=new File(base,"geometry-slots-out");
        ModelConverter.convert(src,null,out,10000107,new ModelConverter.Options().fallback("Body"),DECODE,new StringBuilder());
        List<Object> draws=Fixtures.draws(out,0,Collections.emptyMap());
        ok(draws.size()==2&&Fixtures.number(Json.obj(draws.get(0),"first"),"slot")==0
           &&Fixtures.number(Json.obj(draws.get(1),"second"),"slot")==1,"material order changed by section suffixes "+draws);
    }
    private static void legacyAuxiliarySlots(File base)throws Exception{
        // Legacy auto draws have a metal map and a shadow ramp after the two
        // colour channels. Use opaque filenames to exercise the INI bindings.
        String extra="ps-t1 = ResourceCitlaliHeadLightMap\nps-t2 = ResourceCitlaliHeadMetalMap\n"
            +"ps-t3 = ResourceCitlaliHeadShadowRamp\n";
        String cfg=GimiPatternsTest.ini("","","","").replace("ps-t0 = ResourceCitlaliHeadDiffuse\n",
            "ps-t0 = ResourceCitlaliHeadDiffuse\n"+extra)
            +"[ResourceCitlaliHeadLightMap]\nfilename = a.dds\n[ResourceCitlaliHeadMetalMap]\nfilename = b.dds\n"
            +"[ResourceCitlaliHeadShadowRamp]\nfilename = c.dds\n";
        File src=GimiPatternsTest.mod(base,"legacy-aux",cfg),out=new File(base,"legacy-aux-out");
        GimiPatternsTest.put(src,"CitlaliHeadDiffuse.dds",new byte[]{11});
        GimiPatternsTest.put(src,"a.dds",new byte[]{22});
        GimiPatternsTest.put(src,"b.dds",new byte[]{33});
        GimiPatternsTest.put(src,"c.dds",new byte[]{44});
        ModelConverter.Options options=new ModelConverter.Options().fallback("Body");
        ModelConverter.convert(src,null,out,10000107,options,DECODE,new StringBuilder());
        Map<String,Object> mat=Fixtures.material(out,"Material0");
        ok(pixel(out,mat,"main")==11&&pixel(out,mat,"lightmap")==22&&!mat.containsKey("normalmap"),
            "auxiliary maps shifted the base textures "+mat);
        ModelConverter.Ini ini=new ModelConverter.Ini(src);
        ModelConverter.indexMaterialLayouts(ini,options);
        Map<String,Object> diag=TextureDiag.analyze(src,ini,0,"test",new StringBuilder());
        List<Object> rules=Json.arr(diag.get("rules"),"rules",1,20);
        boolean found=false;
        for(Object row:rules){
            Map<String,Object> rule=Json.obj(row,"rule");
            if(!"TextureOverrideCitlaliHead".equals(rule.get("section")))continue;
            List<Object> textures=Json.arr(rule.get("textures"),"textures",4,4);
            String[] roles={"diffuse","lightmap","unknown","unknown"};
            for(int i=0;i<4;i++)ok(roles[i].equals(Json.obj(textures.get(i),"texture").get("role")),"legacy texture roles "+textures);
            found=true;
        }
        ok(found,"legacy texture rule missing");
        options.materialLayouts=Collections.singletonMap("44444444#0",Arrays.asList("normal","diffuse","lightmap"));
        ini=new ModelConverter.Ini(src);
        ModelConverter.indexMaterialLayouts(ini,options);
        ok(ini.auxiliaryDraws.isEmpty(),"legacy hints displaced a captured layout");
        GimiPatternsTest.put(src,"Citlali.ini",cfg.replace(extra,extra+"ps-t2 = ResourceCitlaliBodyDiffuse\n"));
        ini=new ModelConverter.Ini(src);
        ModelConverter.indexMaterialLayouts(ini,new ModelConverter.Options());
        ok(ini.auxiliaryDraws.isEmpty(),"dynamic slot rebind classified as static");
    }
    private static void slotRouting(File base)throws Exception{
        String statements="ps-t0 = ResourceCitlaliHeadDiffuse\nrun = CommandListSave\n"
            +"ps-t0 = ResourceCitlaliBodyDiffuse\nps-t1 = ref ResourceSaved\n"
            +"ps-t1 = ref null unless_null\nps-t2 = ResourceNormal\n";
        String assets="[ResourceSaved]\n[CommandListSave]\nResourceSaved = ref ps-t0\n"
            +"[ResourceNormal]\nfilename = Normal.dds\n";
        String cfg=GimiPatternsTest.ini("","","","").replace("ps-t0 = ResourceCitlaliHeadDiffuse\n",statements)+assets;
        File src=GimiPatternsTest.mod(base,"slot-routing",cfg),out=new File(base,"slot-routing-out");
        GimiPatternsTest.put(src,"CitlaliHeadDiffuse.dds",new byte[]{11});
        GimiPatternsTest.put(src,"CitlaliBodyDiffuse.dds",new byte[]{22});
        GimiPatternsTest.put(src,"Normal.dds",new byte[]{33});
        ModelConverter.convert(src,null,out,10000107,new ModelConverter.Options().fallback("Body"),DECODE,new StringBuilder());
        Map<String,Object> mat=Fixtures.material(out,"Material0");
        ok(pixel(out,mat,"main")==11&&pixel(out,mat,"normalmap")==22&&pixel(out,mat,"lightmap")==33,
           "an alias captures the original SRV before its source slot changes");
        String raw="[TextureOverrideA]\nhash=1111abcd\nmatch_first_index=0\nif $style == 0\n"
            +"pre ps-t0 = ResourceNormal\nps-t1 = ResourceCitlaliBodyDiffuse\nelse\n"+statements
            +"endif\nps-t69 = ResourceCitlaliHeadDiffuse\n"
            +"[TextureOverrideB]\nhash=1111abcd\nmatch_first_index=9\nps-t0=ResourceNormal\n"
            +"ps-t2=ResourceCitlaliHeadDiffuse\nps-t3=ResourceCitlaliBodyDiffuse\nrun=CommandList\\global\\ORFix\\ORFix\n"
            +"[TextureOverrideC]\nhash=1111abcd\nmatch_first_index=13\nps-t0=ResourceNormal\n"
            +"ps-t1=ResourceCitlaliHeadDiffuse\nps-t2=ResourceCitlaliBodyDiffuse\nrun=CommandList\\global\\ORFix\\NNFix\n"
            +"[ShaderOverrideCustom]\nhash=abcdefff45674567\nps-t1=ResourceNormal\n"
            +assets+"[ResourceCitlaliHeadDiffuse]\nfilename=CitlaliHeadDiffuse.dds\n"
            +"[ResourceCitlaliBodyDiffuse]\nfilename=CitlaliBodyDiffuse.dds\n";
        GimiPatternsTest.put(src,"Citlali.ini","[Constants]\nglobal $style=0\n"+raw);
        Map<String,Object> diag=TextureDiag.analyze(src,new ModelConverter.Ini(src),0,"test",new StringBuilder());
        List<Object> rules=Json.arr(diag.get("rules"),"rules",4,4);
        String[][] expected={{"diffuse","lightmap","normal","normal","diffuse","lightmap","mask"},
                             {"normal","diffuse","lightmap"},{"diffuse","lightmap","unknown"},{"unknown"}};
        for(int i=0;i<expected.length;i++){
            List<Object> ts=Json.arr(Json.obj(rules.get(i),"rule").get("textures"),"textures",expected[i].length,expected[i].length);
            for(int j=0;j<ts.size();j++){
                Map<String,Object> t=Json.obj(ts.get(j),"texture");
                ok(expected[i][j].equals(t.get("role")),"wrong layout "+i+" "+j+" "+ts);
                if(i==0&&j==4)ok("resourcecitlaliheaddiffuse".equals(t.get("resource")),"stale alias "+t);
            }
        }

        ModelConverter.SlotSources state=new ModelConverter.SlotSources();
        state.begin();state.bind("resourcealias","resourceone",false);
        state.alternative(true);state.bind("resourcealias","resourcetwo",false);state.end();
        ok(state.bind("ps-t0","resourcealias",false).equals(new HashSet<>(Arrays.asList("resourceone","resourcetwo"))),
            "both aliases survive a branch join");
        state.begin();state.bind("ps-t1","resourceone",false);state.end();
        ok(state.bind("ps-t2","ps-t1",false).contains("ps-t1"),"the branch without a write inherits the game view");
        StringBuilder filters=new StringBuilder();
        for(int slot=0;slot<3;slot++)filters.append("local $tag"+slot+" = ps-t"+slot+"\n"
            +"if $tag"+slot+" == 31\nps-t"+slot+" = ResourceCitlaliHeadDiffuse\n"
            +"elif $tag"+slot+" == 32\nps-t"+slot+" = ResourceNormal\nendif\n");
        cfg=GimiPatternsTest.ini("","","","").replace("ps-t0 = ResourceCitlaliHeadDiffuse\n",filters.toString())
            +"[ResourceNormal]\nfilename = Normal.dds\n[TextureOverrideFirst]\nhash=abcdef01\nfilter_index=31\n"
            +"[TextureOverrideSecond]\nhash=abcdef02\nfilter_index=32\n";
        GimiPatternsTest.put(src,"Citlali.ini",cfg);
        ModelConverter.Options opt=new ModelConverter.Options().variants(true);
        opt.resourceOnly=true;opt.indexedVulkan=true;
        opt.pcTextures.put("abcdef01",Collections.singletonList(new String[]{"44444444","0","normalmap"}));
        opt.pcTextures.put("abcdef02",Collections.singletonList(new String[]{"44444444","0","diffuse"}));
        for(boolean known:new boolean[]{true,false}){
            File packed=new File(base,"slot-routing-live-"+known);
            if(!known)opt.pcTextures.clear();
            ModelConverter.convert(src,null,packed,10000107,opt,DECODE,new StringBuilder());
            Map<String,Object> logic=Json.obj(Fixtures.manifest(packed).get("logic"),"logic");
            Map<String,Object> rows=Json.obj(logic.get("slotMaterials"),"slots");
            if(known){
                ok(Fixtures.material(packed,(String)rows.get("file:citlaliheaddiffuse.dds")).containsKey("normalmap")
                    &&Fixtures.material(packed,(String)rows.get("file:normal.dds")).containsKey("main"),"filter roles "+rows);
            }else Json.arr(logic.get("unclassifiedSlots"),"unclassified",2,2);
        }
        String nested=cfg.replace("[Constants]","[Constants]\nglobal $mode = 0")
            +"[ResourceAlternate]\nfilename=Alternate.dds\n";
        for(int slot=0;slot<3;slot++){
            String bind="ps-t"+slot+" = ResourceCitlaliHeadDiffuse\n";
            nested=nested.replace(bind,"if $mode == 1\nps-t"+slot+" = ResourceAlternate\nelse\n"+bind+"endif\n");
        }
        GimiPatternsTest.put(src,"Alternate.dds",new byte[]{44});
        GimiPatternsTest.put(src,"Citlali.ini",nested);
        opt.pcTextures.put("abcdef01",Collections.singletonList(new String[]{"44444444","0","normalmap"}));
        opt.pcTextures.put("abcdef02",Collections.singletonList(new String[]{"44444444","0","diffuse"}));
        File conditional=new File(base,"slot-routing-nested");
        ModelConverter.convert(src,null,conditional,10000107,opt,DECODE,new StringBuilder());
        Map<String,Object> routes=Json.obj(Fixtures.manifest(conditional).get("logic"),"logic");
        Map<String,Object> images=Json.obj(routes.get("slotMaterials"),"slots");
        for(String key:Arrays.asList("file:alternate.dds","file:citlaliheaddiffuse.dds"))
            ok(Fixtures.material(conditional,(String)images.get(key)).containsKey("normalmap"),"nested material role "+key);
        opt.pcTextures.clear();
        cfg=cfg.replace("ps-t0 = ResourceCitlaliBodyDiffuse","if $style == 1\nResourceSaved = ref ResourceA\n"
            +"else\nResourceSaved = ref ResourceB\nendif\nps-t0 = ref ResourceSaved")
            .replace("[Constants]","[Constants]\nglobal $style = 0")+
            "[ResourceSaved]\n[ResourceA]\nfilename=A.dds\n[ResourceB]\nfilename=B.dds\n";
        GimiPatternsTest.put(src,"Citlali.ini",cfg);
        for(String file:new String[]{"A.dds","B.dds"})GimiPatternsTest.put(src,file,new byte[]{88});
        File joined=new File(base,"slot-routing-joined");
        ModelConverter.convert(src,null,joined,10000107,opt,DECODE,new StringBuilder());
        Map<String,Object> live=Json.obj(Fixtures.manifest(joined).get("logic"),"logic");
        Map<String,Object> joinedMaterials=Json.obj(live.get("slotMaterials"),"slots");
        ok(joinedMaterials.containsKey("file:a.dds")&&joinedMaterials.containsKey("file:b.dds"),
            "live branch resources incomplete "+joinedMaterials);
    }
    private static void materialSnapshots(File base)throws Exception{
        for(boolean named:new boolean[]{false,true}){
            String apply=named?"Resource\\GIMI\\NatlanGlow = ref ResourceGlow\n"
                +"Resource\\GIMI\\NatlanTattoo = ref ps-t2\n"
                +"Resource\\GIMI\\LightMap = ref ps-t2 unless_null\n"
                +"Resource\\GIMI\\LightMap = ref null unless_null\nrun = CommandList\\GIMI\\SetTextures\n"
                :"run = CommandList\\global\\ORFix\\ORFix\n";
            String draw="run = CommandListApply\nps-t2 = ResourceRamp\ndrawindexed = 3,0,0\n";
            String commands="ps-t1 = ResourceCitlaliHeadDiffuse\nps-t2 = ResourceFirst\n"+draw+
                "if $horns == 1\nps-t69 = ResourceMask\nps-t2 = ResourceSecond\n"+draw+"endif\n";
            String text=GimiPatternsTest.ini("global persist $horns = 1\n","","","namespace = MaterialTest\n")
                .replace("drawindexed = auto\n","")
                .replace("ps-t0 = ResourceCitlaliHeadDiffuse\n",commands)
                .replace("ps-t0 = ResourceCitlaliBodyDiffuse\n","ps-t0 = ResourceCitlaliBodyDiffuse\ndrawindexed = auto\n")
                +"[CommandListApply]\n"+apply+"[KeyHorns]\nkey = h\ntype = cycle\n$horns = 0,1\n";
            String[] names={"First","Second","Ramp","Mask","Glow"};
            for(String n:names)text+="[Resource"+n+"]\nfilename = "+n+".dds\n";
            File src=GimiPatternsTest.mod(base,"material-"+named,text);
            for(int i=0;i<names.length;i++)GimiPatternsTest.put(src,names[i]+".dds",new byte[]{(byte)(71+i)});
            for(boolean nativeCore:new boolean[]{false,true}){
                if(nativeCore&&nativeChecker==null)continue;
                File out=new File(base,"material-"+named+"-"+nativeCore);
                ModelConverter.Options opts=new ModelConverter.Options().variants(true).mapping("CitlaliHead=Body;CitlaliBody=Body");
                if(nativeCore)opts.core(req->runNative("--draws",req,base));
                StringBuilder log=new StringBuilder();ModelConverter.convert(src,null,out,10000107,opts,DECODE,log);
                if(nativeCore)ok(log.toString().contains("由逻辑核心按 XXMI"),"native material conversion: "+log);
                String field=named?"mat-lightmap":"mat-or2";
                Map<String,Object> model=Fixtures.manifest(out);
                String logic=String.valueOf(model.get("logic"));
                ok(logic.contains(field+"=file:first.dds;")&&logic.contains(field+"=file:second.dds;")
                    &&logic.contains("ps-t2=file:ramp.dds;"),"per-draw identities: "+logic);
                ok(new String(Files.readAllBytes(new File(out,"logic/0.ini").toPath()),StandardCharsets.UTF_8).equals(text)
                    &&String.valueOf(model.get("shaderTextures")).contains("69:resource\\materialtest\\mask"),"original INI and TexFx mask");
                for(int horns=0;horns<=1;horns++){
                    List<Integer> pixels=new ArrayList<>();
                    for(Object row:Fixtures.draws(out,0,Fixtures.set("$horns",horns))){
                        Map<String,Object> m=Fixtures.material(out,(String)Json.obj(row,"draw").get("material"));
                        if(m.containsKey("lightmap")){
                            int value=pixel(out,m,"lightmap");pixels.add(value);
                            if(named)ok(pixel(out,m,"natlanglow")==75&&pixel(out,m,"natlantattoo")==value,"GIMI effect snapshot");
                            else ok(!m.containsKey("natlanglow")&&!m.containsKey("natlantattoo"),"unexpected effect channel");
                        }
                    }
                    ok(pixels.equals(horns==1?Arrays.asList(71,72):Collections.singletonList(71)),"packed draw masks: "+pixels);
                }
                if(nativeChecker!=null)ok(new ProcessBuilder(nativeChecker,out.toString()).inheritIO().start().waitFor()==0,
                    "native replay finds each packed choice");
            }
        }
    }
    private static void hohe(File base)throws Exception{
        String key="[KeyWings]\nkey = 6\ntype = cycle\n$wings = 0,1\n";
        String text=GimiPatternsTest.ini("global persist $wings = 1\n","","drawindexed = 3,0,0\n","")
            .replace("drawindexed = auto\n","")
            .replace("ps-t0 = ResourceCitlaliBodyDiffuse\ndrawindexed = 3,0,0\n",
                "ps-t0 = ResourceCitlaliBodyDiffuse\nif $wings == 1\n$\\TexFx\\_1 = 3\n$\\TexFx\\_2 = 3\n$\\TexFx\\_3 = -1\nrun = CommandList\\TexFx\\Component.1\nendif\n")
            +"\n[Present]\npost $wings = 1\n[Present]\nrun = CommandListMenu\n"+key+key
            +"[CommandListMenu]\nif $unknown_menu_only\nrun = CommandListMouseOnly\nendif\n";
        File archive=new File(base,"wrapper"),src=GimiPatternsTest.mod(archive,"HoHE",text),face=new File(src,"face");face.mkdirs();
        GimiPatternsTest.put(src,"help.ini","[Constants]\nglobal $active = 0\n[Present]\npost $active = 0\n");
        GimiPatternsTest.put(face,"face.ini","[TextureOverrideFace]\nhash = 895cd4d0\nrun = CommandList\\GIMI\\SetTextures\n");
        GimiPatternsTest.put(src,"DISABLED-old.ini",text);
        Files.move(new File(src,"CitlaliTexcoord.buf").toPath(),new File(src,"CitlaliTexCoord.buf").toPath());
        File textures=new File(src,"resources");textures.mkdir();GimiPatternsTest.put(textures,"pigment.png",new byte[]{7});
        GimiPatternsTest.put(src,"Citlali.ini",text.replace("filename = CitlaliHeadDiffuse.dds","filename = Resources/Pigment.png"));
        GimiPatternsTest.put(src,"CitlaliBody.ib",ByteBuffer.allocate(24).order(ByteOrder.LITTLE_ENDIAN).putInt(3).putInt(4).putInt(5).putInt(5).putInt(4).putInt(3).array());
        ok(ModLibrary.modRoot(archive).equals(src)&&ModLibrary.ini(src).getName().equals("Citlali.ini"),"main geometry must win over help and face INIs");
        File out=new File(base,"hohe-out");StringBuilder log=new StringBuilder();
        ModelConverter.convert(src,null,out,10000073,new ModelConverter.Options().variants(true).fallback("Body"),DECODE,log);
        ok(Fixtures.draws(out,0,Fixtures.set("$wings",0)).size()==1&&Fixtures.draws(out,0,Fixtures.set("$wings",1)).size()==2,"TexFx-only component is conditional and retained");
        ok(ModelManifest.read(out).vars.keySet().equals(Collections.singleton("$wings")),"mouse/menu conditions must not create model variants");
        List<Object> on=Fixtures.draws(out,0,Fixtures.set("$wings",1));boolean body=false,color=false;
        for(Object raw:on){Map<String,Object>d=Json.obj(raw,"draw"),m=Fixtures.material(out,(String)d.get("material"));
            if(Fixtures.number(d,"slot")==1){body=true;ok(Fixtures.number(d,"count")==3,"TexFx count");}
            else color|=pixel(out,m,"main")==7;
        }
        ByteBuffer ix=Fixtures.data(out,0,"indices"),positions=Fixtures.data(out,0,"positions");
        ok(body&&color&&positions.getFloat(ix.getInt(12)*12)==4&&positions.getFloat(ix.getInt(16)*12)==3&&positions.getFloat(ix.getInt(20)*12)==2,"TexFx first index and signed base vertex survive compaction; PNG and PC filename casing");
        ok(log.toString().contains("重复 Present")&&log.toString().contains("重复按键")&&log.toString().contains("TexFx Component 兼容转换")&&log.toString().contains("face.ini"),"compatibility decisions and limits must be visible");
        if(nativeChecker!=null){
            File replayOut=new File(base,"hohe-replay");
            StringBuilder replayLog=new StringBuilder();
            ModelConverter.convert(src,null,replayOut,10000073,new ModelConverter.Options().variants(true).fallback("Body")
                .core(request->runNative("--draws",request,base)),DECODE,replayLog);
            ok(Fixtures.draws(replayOut,0,Fixtures.set("$wings",0)).size()==1
                &&Fixtures.draws(replayOut,0,Fixtures.set("$wings",1)).equals(on),
                "core replay preserves the conditional Component geometry");
            Map<String,Object> manifest=Json.obj(Json.read(new File(replayOut,"model.json"),4L<<20),"model");
            ok(manifest.containsKey("logic")&&!replayLog.toString().contains("未被逻辑核心完整回放"),replayLog.toString());
            ok(new ProcessBuilder(nativeChecker,replayOut.toString()).inheritIO().start().waitFor()==0,"core replay finds packed Component variants");

            File vulkanOut=new File(base,"hohe-vulkan");
            ModelConverter.Options vulkan=new ModelConverter.Options().variants(true).fallback("Body");
            vulkan.indexedVulkan=true;
            vulkan.transparencyCore=request->runNative("--draws",request,base);
            replayLog.setLength(0);
            ModelConverter.convert(src,null,vulkanOut,10000073,vulkan,DECODE,replayLog);
            ok(Fixtures.manifest(vulkanOut).containsKey("logic")&&
                Fixtures.draws(vulkanOut,0,Fixtures.set("$wings",0)).size()==1&&
                Fixtures.draws(vulkanOut,0,Fixtures.set("$wings",1)).size()==2,
                "Vulkan Component replay is available with the optional core converter disabled: "+replayLog);
            ok(new ProcessBuilder(nativeChecker,vulkanOut.toString()).inheritIO().start().waitFor()==0,
                "native replay finds Component variants from the dedicated Vulkan converter");
        }
        GimiPatternsTest.put(src,"second.ini",text);
        ok(ModLibrary.modRoot(archive).equals(src)&&ModConfig.activeInis(archive).contains(new File(src,"second.ini")),
            "a second geometry entry must not force an exclusive choice");
        ModLibrary.check(archive);List<String> schemes=Importer.schemes(archive);
        ok(schemes.equals(Arrays.asList("HoHE/Citlali.ini","HoHE/second.ini")),"schemes are the model INIs, not help/face sidecars: "+schemes);
        boolean help=false,escape=false;try{Importer.setScheme(archive,"HoHE/help.ini");}catch(IllegalArgumentException e){help=true;}
        try{Importer.setScheme(archive,"../escape.ini");}catch(IllegalArgumentException e){escape=true;}ok(help&&escape,"only model INIs inside the mod can be chosen");
        Importer.setScheme(archive,"HoHE/second.ini");ok(Importer.scheme(archive).equals("HoHE/second.ini")&&ModLibrary.mainIni(archive).getName().equals("second.ini")&&ModLibrary.modRoot(archive).equals(src),"the stored scheme is used");
        File chosenOut=new File(base,"scheme-out");StringBuilder chosenLog=new StringBuilder();
        ModelConverter.convert(src,null,chosenOut,10000073,new ModelConverter.Options().variants(true).fallback("Body").ini(ModLibrary.mainIni(archive)),DECODE,chosenLog);
        ok(chosenLog.toString().contains("模型主 INI：second.ini")&&chosenLog.toString().contains("未导入辅助 INI：Citlali.ini"),"conversion uses the chosen scheme: "+chosenLog);
        Files.delete(new File(src,"second.ini").toPath());
        ok(ModLibrary.mainIni(archive).getName().equals("Citlali.ini")&&Importer.iniOverride(archive).isEmpty(),
            "a stale choice must return to recursive loading");
        ModLibrary.setOverride(archive,"ini",null);GimiPatternsTest.put(src,"second.ini",text);
        // A second section of a name already used: as 3DMigoto (IniHandler), only the first is read, the rest said.
        Files.delete(new File(src,"second.ini").toPath());GimiPatternsTest.put(src,"Citlali.ini",text+"\n[TextureOverrideCitlaliHead]\nib = ResourceCitlaliBodyIB\n");
        {ModelConverter.Ini dup=new ModelConverter.Ini(src);ok(dup.compatibility.stream().anyMatch(msg->msg.contains("重复的 INI 段 [TextureOverrideCitlaliHead]"))&&!dup.sections.get("textureoverridecitlalihead").lines.contains("ib = ResourceCitlaliBodyIB"),"the first of two sections of one name is used: "+dup.compatibility);}
    }
    // A Present program the frame-loop pattern does not cover (back and forth), through the logic core's rehearsal
    // (core_test --rehearse in place of NativeBridge.rehearse): frames by the values the draws read, the order
    // without input, and the native check playing it by the logic driver and by the sequence FrameLoop side by side.
    // A counter that later opens a branch is refused with the rehearsal's reason.
    private static void rehearsedAnimation(File base)throws Exception{
        if(nativeChecker==null)return;
        ModelConverter.Rehearsal native_=request->{File req=File.createTempFile("rehearse-",".json",base);Files.write(req.toPath(),request.getBytes("UTF-8"));
            Process p=new ProcessBuilder(nativeChecker,"--rehearse",req.getAbsolutePath()).redirectErrorStream(true).start();java.io.ByteArrayOutputStream bytes=new java.io.ByteArrayOutputStream();byte[] chunk=new byte[65536];for(int n;(n=p.getInputStream().read(chunk))>0;)bytes.write(chunk,0,n);String reply=new String(bytes.toByteArray(),"UTF-8").trim();ok(p.waitFor()==0,"rehearsal tool: "+reply);return reply;};
        String program="[Present]\n$frame = $frame + $dir\nif $frame >= 2\n$dir = -1\nendif\nif $frame <= 0\n$dir = 1\nendif\n";
        String text=GimiPatternsTest.ini("global $frame = 0\nglobal $dir = 1\n","if $frame == 1\nvb0 = ResourceNextPosition\nendif\n","","")+"[ResourceNextPosition]\nstride = 40\nfilename = Next.buf\n"+program;
        File src=GimiPatternsTest.mod(base,"rehearsed",text),out=new File(base,"rehearsed-out");byte[] next=Files.readAllBytes(new File(src,"CitlaliPosition.buf").toPath());ByteBuffer.wrap(next).order(ByteOrder.LITTLE_ENDIAN).putFloat(0,99);GimiPatternsTest.put(src,"Next.buf",next);
        boolean refused=false;try{ModelConverter.convert(src,null,new File(base,"rehearsed-none"),10000107,new ModelConverter.Options().variants(true),DECODE,new StringBuilder());}catch(IllegalArgumentException e){refused=e.getMessage().contains("暂不支持此 Present 动画程序");}
        ok(refused,"without the rehearsal the program is refused as before");
        StringBuilder log=new StringBuilder();ModelConverter.convert(src,null,out,10000107,new ModelConverter.Options().variants(true).rehearsal(native_),DECODE,log);
        Map<String,Object> anim=Json.obj(Json.obj(Json.read(new File(out,"model.json"),4L<<20),"model").get("animation"),"animation");
        List<Integer> sequence=new ArrayList<>();for(Object x:Json.arr(anim.get("sequence"),"sequence",1,16))sequence.add(((Number)x).intValue());
        ok("present-sequence".equals(anim.get("kind"))&&sequence.equals(Arrays.asList(0,1,2,1))&&((Number)anim.get("loop")).intValue()==0&&Json.arr(anim.get("frames"),"frames",3,3).size()==3,"rehearsed frames and order: "+anim.get("kind")+" "+sequence+" loop "+anim.get("loop"));
        ok(log.toString().contains("由逻辑核心预演 Present 程序得出")&&log.toString().contains("未采用取余循环的原因"),"the conversion log says where the frames come from: "+log);
        ok(Json.arr(Json.obj(Json.obj(Json.read(new File(out,"model.json"),4L<<20),"model").get("logic"),"logic").get("frames"),"logic frames",3,3).size()==3,"logic data for every rehearsed frame");
        Process check=new ProcessBuilder(nativeChecker,out.getAbsolutePath()).inheritIO().start();ok(check.waitFor()==0,"the native loader reads the sequence and the logic driver follows it");
        GimiPatternsTest.put(src,"Citlali.ini",text.replace(program,"[Present]\n$t = $t + 1\nif $t > 100\n$frame = 1\nendif\n").replace("global $dir = 1\n","global $dir = 1\nglobal $t = 0\n"));refused=false;
        ModelConverter.Rehearsal bounded=request->{
            Map<String,Object> options=Json.obj(Json.parse(request),"rehearsal request");
            options.put("limits",Json.of("presents",256,"ms",10000));
            return native_.run(Json.write(options));
        };
        try{ModelConverter.convert(src,null,new File(base,"rehearsed-counter"),10000107,new ModelConverter.Options().variants(true).rehearsal(bounded),DECODE,new StringBuilder());}catch(IllegalArgumentException e){refused=e.getMessage().contains("逻辑核心预演也无法确定")&&e.getMessage().contains("256 次 Present 内没有重复");}
        ok(refused,"a counter that opens a branch later is refused, with the rehearsal's reason");
    }
    static String runNative(String flag,String request,File base)throws Exception{File req=File.createTempFile("native-",".json",base);Files.write(req.toPath(),request.getBytes("UTF-8"));
        Process p=new ProcessBuilder(nativeChecker,flag,req.getAbsolutePath()).redirectErrorStream(true).start();java.io.ByteArrayOutputStream bytes=new java.io.ByteArrayOutputStream();byte[] chunk=new byte[65536];
        for(int n;(n=p.getInputStream().read(chunk))>0;)bytes.write(chunk,0,n);String reply=new String(bytes.toByteArray(),"UTF-8").trim();ok(p.waitFor()==0,"native tool "+flag+": "+reply);return reply;}
    private static void localFilters(File base)throws Exception{
        String cfg=GimiPatternsTest.ini("global $tag = 1\nglobal $speed = 0.5\n","","","")
            .replace("vb0 = ResourceCitlaliPosition","vb0 = ref ResourceCitlaliPosition")
            .replace("ps-t0 = ResourceCitlaliHeadDiffuse","local $Tag = ps-t0\nif $TAG == 17\nps-t0 = ResourceCitlaliHeadDiffuse\nelif $tag == 18\nps-t0 = ResourceCitlaliBodyDiffuse\nendif")
            +"\n[TextureOverrideTag]\nhash=abcd1234\nfilter_index=17\n[TextureOverrideOther]\nhash=12345678\nfilter_index=18\n[Present]\nif $speed > 0.005\n$speed=$speed*0.5\nendif\n"
            +"[CommandListUnused]\nlocal $other = ps-t2\nif $other == 42\nendif\n";
        File src=GimiPatternsTest.mod(base,"local-filters",cfg),out=new File(base,"out-local-filters");
        ModelConverter.Ini parsed=new ModelConverter.Ini(src);
        ok(parsed.choices.get("$tag").equals(Collections.singleton(1))&&!parsed.choices.containsKey("$speed"),"shadowed globals");
        ModelConverter.Options opt=new ModelConverter.Options().variants(true);
        opt.resourceOnly=true;opt.indexedVulkan=true;
        ModelConverter.convert(src,null,out,10000107,opt,DECODE,new StringBuilder());
        Map<String,Object> logic=Json.obj(Fixtures.manifest(out).get("logic"),"logic");
        ok(Boolean.TRUE.equals(logic.get("bindBySlot")),"live material routing");
        ok(Json.obj(logic.get("slotMaterials"),"slots").size()==2&&((Number)logic.get("sampledSlots")).intValue()==1,"live slots");
        ok(Arrays.equals(Files.readAllBytes(new File(src,"Citlali.ini").toPath()),Files.readAllBytes(new File(out,"logic/0.ini").toPath())),"original logic");
        Json.arr(Fixtures.part(out,0).get("runtimeDraws"),"rows",2,2);
        if(nativeChecker!=null){
            Process p=new ProcessBuilder(nativeChecker,"--live-slots",out.getAbsolutePath(),"CitlaliHead").inheritIO().start();
            ok(p.waitFor()==0,"native local filters");
        }
        String indirect=cfg.replace("vb0 = ref ResourceCitlaliPosition","run = CommandListSource\npre vb0 = ref ResourceView")
            .replace("ib = ResourceCitlaliHeadIB","ResourceIndex = ref ResourceCitlaliHeadIB\nib = ref ResourceIndex")
            +"\n[CommandListSource]\nResourceView = ref ResourceCitlaliPosition\n[ResourceView]\n[ResourceIndex]\n";
        File alias=GimiPatternsTest.mod(base,"local-filters-ref",indirect),aliasOut=new File(base,"local-filters-ref-out");
        ModelConverter.convert(alias,null,aliasOut,10000107,opt,DECODE,new StringBuilder());
        ok(Boolean.TRUE.equals(Json.obj(Fixtures.manifest(aliasOut).get("logic"),"logic").get("bindBySlot")),"lost local filter path");
        if(nativeChecker!=null)ok(new ProcessBuilder(nativeChecker,"--live-slots",aliasOut.getAbsolutePath(),"CitlaliHead").inheritIO().start().waitFor()==0,"native local aliases");
        try{
            new ModelConverter.Ini(GimiPatternsTest.mod(base,"local-scope",cfg+"\n[CommandListScope]\nif 1\nlocal $ghost = 4\nendif\nif $ghost == 4\nendif\n"));
            throw new AssertionError("local escaped its branch");
        }catch(IllegalArgumentException ex){ok(ex.getMessage().contains("$ghost"),"unknown globals remain errors");}
    }

    private static void mixedVertexLayouts(File base)throws Exception{
        // Two draws share a position/weight stream and IB hash, but their auxiliary bindings differ.
        for(int stride:new int[]{28,36,20})for(boolean wideFirst:new boolean[]{false,true}){
            String binding=wideFirst?"ib = ResourceCitlaliHeadIB":"ib = ResourceCitlaliBodyIB";
            String cfg=GimiPatternsTest.ini("","","","")
                .replace("stride = 20\nfilename = CitlaliTexcoord.buf","stride = 12\nfilename = narrow.buf")
                .replace(binding,binding+"\nvb1 = ResourceWide")
                +"\n[ResourceWide]\ntype = Buffer\nstride = "+stride+"\nfilename = channels.buf\n";
            File src=GimiPatternsTest.mod(base,"channels-"+stride+wideFirst,cfg),out=new File(base,"out-"+stride+wideFirst);
            ByteBuffer narrow=ByteBuffer.allocate(6*12).order(ByteOrder.LITTLE_ENDIAN);
            ByteBuffer wide=ByteBuffer.allocate(6*stride).order(ByteOrder.LITTLE_ENDIAN);
            for(int i=0;i<6;i++){
                narrow.putInt(-1).putFloat(i).putFloat(.25f);
                wide.putInt(0x12345678);
                for(int k=0;k<stride/8;k++)wide.putFloat(i+k*8).putFloat(.125f*k);
            }
            GimiPatternsTest.put(src,"narrow.buf",narrow.array());
            GimiPatternsTest.put(src,"channels.buf",wide.array());
            ModelConverter.Options opt=new ModelConverter.Options();
            opt.resourceOnly=true;opt.indexedVulkan=true;
            ModelConverter.convert(src,null,out,10000107,opt,DECODE,new StringBuilder());
            Map<String,Object> data=Json.obj(Fixtures.part(out,0).get("data"),"data");
            ByteBuffer pos=Fixtures.data(out,0,"positions"),color=Fixtures.data(out,0,"colors");
            ok(pos.remaining()==72,"one packed group, two layouts");
            for(int k=0;k<4;k++){
                String key=k==0?"uv":"uv"+(k+1);
                ok(data.containsKey(key)==(k<stride/8),"channel count for stride "+stride+" "+key);
                if(k>=stride/8)continue;
                ByteBuffer uv=Fixtures.data(out,0,key);
                for(int i=0;i<6;i++){
                    int index=(int)pos.getFloat(i*12);
                    boolean small=(index<3)!=wideFirst;
                    ok(color.getInt(i*4)==(small?-1:0x12345678),"vertex color preserved");
                    float u=small?(k==0?index:0):index+k*8;
                    float v=small?(k==0?.75f:0):1-.125f*k;
                    ok(uv.getFloat(i*8)==u&&uv.getFloat(i*8+4)==v,"UV width or remap changed "+key+" at "+i);
                }
            }
        }
    }
    // The 3DMigoto backend: the logic core runs the INI and its draws are converted (a static model, an outfit model, a
    // frame animation). A standard GIMI
    // mod gives the same model as the converter's own evaluation; with an IB-level drawindexed = auto and a part's own
    // draw, 3DMigoto draws both for that part (the old evaluation only the part's own), and the log names it; a core
    // that cannot run leaves the converter's own evaluation, with the reason.
    private static void runtimeGeometry(File base)throws Exception{
        String constants="global persist $look = 0\nglobal persist $trim = 1\nglobal $frame = 0\n"+GimiPatternsTest.varDecls(24);
        String config=GimiPatternsTest.ini(constants,"","","")
            .replace("handling = skip\ndrawindexed = auto","handling = skip")
            .replace("ps-t0 = ResourceCitlaliHeadDiffuse\n\n","ps-t0 = ResourceCitlaliHeadDiffuse\ndrawindexed = auto\n\n")
            .replace("ps-t0 = ResourceCitlaliBodyDiffuse\n","ps-t0 = ResourceCitlaliBodyDiffuse\n"
                +"vb0 = ResourceCitlaliPosition\nvb1 = ResourceCitlaliBlend\nvb2 = ResourceCitlaliTexcoord\n"
                +"if $frame == 0 && $look == 0\ndrawindexed = 3,0,0\nelse\nib = ResourceAlternateIB\n"
                +"vb0 = ResourceAlternatePosition\nvb1 = ResourceAlternateBlend\n"
                +"ps-t0 = ResourceCitlaliHeadDiffuse\ndrawindexed = 6,0,0\nendif\n")
            +"\n[Present]\n$frame = ($frame + 1) % 2\n"
            +"[KeyAppearance]\nkey = H\ntype = cycle\n$look = 0,1\n$trim = 1,0\n"
            +"[KeySecond]\nkey = J\ntype = cycle\n$v0 = 0,1,2\n"
            +"[ResourceAlternateIB]\ntype = Buffer\nformat = DXGI_FORMAT_R16_UINT\nfilename = Alternate.ib\n"
            +"[ResourceAlternatePosition]\ntype = Buffer\nstride = 40\nfilename = AlternatePosition.buf\n"
            +"[ResourceAlternateBlend]\ntype = Buffer\nstride = 32\nfilename = AlternateBlend.buf\n";
        File src=GimiPatternsTest.mod(base,"runtime-geometry",config),out=new File(base,"runtime-geometry-out");
        GimiPatternsTest.put(src,"Alternate.ib",ByteBuffer.allocate(12).order(ByteOrder.LITTLE_ENDIAN)
            .putShort((short)5).putShort((short)4).putShort((short)3).putShort((short)3).putShort((short)4).putShort((short)5).array());
        byte[] position=Files.readAllBytes(new File(src,"CitlaliPosition.buf").toPath());
        ByteBuffer.wrap(position).order(ByteOrder.LITTLE_ENDIAN).putFloat(3*40,9);
        GimiPatternsTest.put(src,"AlternatePosition.buf",position);
        byte[] blend=Files.readAllBytes(new File(src,"CitlaliBlend.buf").toPath());
        ByteBuffer.wrap(blend).order(ByteOrder.LITTLE_ENDIAN).putInt(3*32+16,0);
        GimiPatternsTest.put(src,"AlternateBlend.buf",blend);
        ModelConverter.Options options=new ModelConverter.Options().variants(true).mapping("CitlaliHead=body;CitlaliBody=body");
        options.indexedVulkan=true;
        StringBuilder log=new StringBuilder();
        try{ModelConverter.convert(src,null,out,10000107,options,DECODE,log);}
        catch(IllegalArgumentException ex){throw new AssertionError(log.toString(),ex);}
        Map<String,Object> manifest=Fixtures.manifest(out),part=Fixtures.part(out,0);
        ok(!manifest.containsKey("animation")&&!manifest.containsKey("variants"),"live geometry requires no enumerated assignments: "+log);
        List<Object> rows=Json.arr(part.get("runtimeDraws"),"runtime draws",3,3);
        Set<Object> resourceKeys=new HashSet<>();
        for(Object draw:rows)resourceKeys.addAll(Json.arr(Json.obj(draw,"draw").get("resourceKeys"),"source keys",1,32));
        ok(resourceKeys.size()>=3,"head and both Body ranges have distinct original-INI identities: "+resourceKeys);
        ok(resourceKeys.stream().anyMatch(key->key.toString().contains("position=file:alternateposition.buf")
            &&key.toString().contains("blend=file:alternateblend.buf")),
            "the projected row keeps its own Position and Blend resources");
        ok(Fixtures.draws(out,0,new HashMap<>()).size()==2,"the fallback mesh retains the default draws");
        Map<String,Object> logic=Json.obj(manifest.get("logic"),"logic");
        List<Object> keys=Json.arr(logic.get("keys"),"keys",2,2);
        ok(Json.arr(Json.obj(keys.get(0),"appearance").get("presets"),"appearance",2,2).size()==2
            &&Json.arr(Json.obj(keys.get(1),"secondary").get("presets"),"secondary",3,3).size()==3,
            "two independent cycles retain two and three authored positions");
        if(nativeChecker!=null){
            Process nativeLoad=new ProcessBuilder(nativeChecker,out.getAbsolutePath()).inheritIO().start();
            ok(nativeLoad.waitFor()==0,"the native loader accepts runtime geometry and its Unity fallback");
        }
    }
    private static void geometryReferences(File base)throws Exception{
        String cfg=GimiPatternsTest.ini(GimiPatternsTest.varDecls(21),"","","")
            .replace("handling = skip\ndrawindexed = auto","handling = skip")
            .replace("ps-t0 = ResourceCitlaliHeadDiffuse\n","ps-t0 = ResourceCitlaliHeadDiffuse\ndrawindexed = auto\n")
            .replace("ps-t0 = ResourceCitlaliBodyDiffuse\n","ps-t0 = ResourceCitlaliBodyDiffuse\n"
                +"vb0 = ResourceCitlaliPosition\npre run = CommandListSave\n"
                +"if $v20 == 1\nResourceChosen = ref ResourceOther\nps-t69 = ResourceMask\nelse\nResourceChosen = reference ResourceSaved\nendif\n"
                +"pre vb0 = no_view_cache ref ResourceChosen\nResourceChosen = null\n"
                +"ib = ref ResourceIndex\ndrawindexed = auto\n")
            +"\n[CommandListSave]\nResourceSaved = ref vb0\nResourceIndex = ref ib\n"
            +"[ResourceChosen]\n[ResourceSaved]\n[ResourceIndex]\n[ResourceMask]\nfilename = mask.dds\n"
            +"[ResourceOther]\ntype = Buffer\nstride = 40\nfilename = alternate.bin\n";
        File src=GimiPatternsTest.mod(base,"slot-ref",cfg),out=new File(base,"slot-ref-out");
        byte[] data=Files.readAllBytes(new File(src,"CitlaliPosition.buf").toPath());data[0]^=1;
        GimiPatternsTest.put(src,"alternate.bin",data);
        GimiPatternsTest.put(src,"mask.dds",new byte[128]);
        ok(ModelConverter.runtimeGeometrySections(new ModelConverter.Ini(src),src)!=null,"indirect vertex and index references lost");
        ModelConverter.Options opt=new ModelConverter.Options().variants(true);
        opt.indexedVulkan=opt.resourceOnly=true;
        StringBuilder log=new StringBuilder();
        ModelConverter.convert(src,null,out,0,opt,DECODE,log);
        List<Object> rows=Json.arr(Fixtures.part(out,0).get("runtimeDraws"),"aliased draws",3,3);
        ok(rows.toString().contains("alternate.bin")&&rows.toString().contains("citlaliposition.buf"),"slot snapshots "+rows);
        ok(Arrays.equals(Files.readAllBytes(new File(src,"Citlali.ini").toPath()),Files.readAllBytes(new File(out,"logic/0.ini").toPath())),"keep original INI");
        if(nativeChecker!=null)ok(new ProcessBuilder(nativeChecker,"--live-branches",out.getAbsolutePath(),"CitlaliBody","$v20").inheritIO().start().waitFor()==0,"native slot references");
        for(String replacement:new String[]{"ResourceCitlaliBlend","null","ResourceMissing","copy ResourceOther"}){
            GimiPatternsTest.put(src,"Citlali.ini",cfg.replace("ref ResourceOther",replacement));
            ok(ModelConverter.runtimeGeometrySections(new ModelConverter.Ini(src),src)==null,"unproven alias "+replacement);
        }
    }
    private static void liveProviderSlots(File base)throws Exception{
        StringJoiner flags=new StringJoiner(" || ");
        for(int i=0;i<18;i++)flags.add("$v"+i+" == 1");
        String text=GimiPatternsTest.ini(GimiPatternsTest.varDecls(20),"","","")
            .replace("vb0 = ResourceCitlaliPosition","if "+flags+"\nvb0 = ResourceA\nelse\nvb0 = ResourceCitlaliPosition\nendif")
            .replace("vb1 = ResourceCitlaliBlend","if $v18 == 0\nvb1 = ResourceCitlaliBlend\nelse\nvb1 = ResourceB\nendif")
            .replace("vb1 = ResourceCitlaliTexcoord","if $v19 == 1\nResourceView = ref ResourceC\nvb1 = ref ResourceView\nelse\nvb1 = ResourceCitlaliTexcoord\nendif")
            +"\n[ResourceView]\n[ResourceA]\ntype = Buffer\nstride = 40\nfilename = first.buf\n"
            +"[ResourceB]\ntype = Buffer\nstride = 32\nfilename = second.buf\n"
            +"[ResourceC]\ntype = Buffer\nstride = 20\nfilename = third.buf\n";
        File src=GimiPatternsTest.mod(base,"live-providers",text),out=new File(base,"live-providers-out");
        String[] inputs={"CitlaliPosition","CitlaliBlend","CitlaliTexcoord"},outputs={"first","second","third"};
        for(int i=0;i<3;i++){
            byte[] data=Files.readAllBytes(new File(src,inputs[i]+".buf").toPath());
            if(i==1)ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN).putInt(16,1);
            else data[0]^=1;
            GimiPatternsTest.put(src,outputs[i]+".buf",data);
        }
        ModelConverter.Options options=new ModelConverter.Options().variants(true);
        options.indexedVulkan=options.resourceOnly=true;
        StringBuilder log=new StringBuilder();
        ModelConverter.convert(src,null,out,0,options,DECODE,log);
        Map<String,Object> m=Fixtures.manifest(out);
        ok(!m.containsKey("variants")&&m.containsKey("logic")&&Fixtures.part(out,0).containsKey("runtimeDraws"),"provider fallback "+log);
        Map<String,Object> part=Fixtures.part(out,0);
        ok(Boolean.TRUE.equals(part.get("splitAttributes")),"UVs must not multiply the four skin input pairs");
        String rows=Json.arr(part.get("runtimeDraws"),"independent banks",10,10).toString().toLowerCase(Locale.ROOT);
        for(String file:outputs)ok(rows.contains(file+".buf"),"missing file view "+file+" "+rows);
        if(nativeChecker!=null){
            Process check=new ProcessBuilder(nativeChecker,out.getAbsolutePath()).inheritIO().start();
            ok(check.waitFor()==0,"native provider layout");
        }
        // Separate input hashes are still separate checks. Both guards read
        // the same global in the same skin pass without intervening writes.
        String synced=text.replace("if "+flags,"if $v0 == 1")
            .replace("if $v18 == 0\nvb1 = ResourceCitlaliBlend\nelse\nvb1 = ResourceB",
                     "if $v0==1\nvb1 = ResourceB\nelse\nvb1 = ResourceCitlaliBlend");
        GimiPatternsTest.put(src,"Citlali.ini",synced);
        File locked=new File(base,"live-lockstep");
        ModelConverter.convert(src,null,locked,0,options,DECODE,new StringBuilder());
        Map<String,Object> lockPart=Fixtures.part(locked,0);
        List<Object> lockRows=Json.arr(lockPart.get("runtimeDraws"),"correlated guards",6,6);
        System.out.println("Provider packing: independent="+new File(out,"model.bin").length()+" paired="+new File(locked,"model.bin").length());
        for(Object row:lockRows)ok(row.toString().contains("first.buf")==row.toString().contains("second.buf"),"unreachable pair "+row);
        ok(Json.obj(lockPart.get("sourceSkin"),"separate inputs").equals(Json.of("position","11111111","blend","22222222")),
            "preserve both source hashes");
        if(nativeChecker!=null)ok(new ProcessBuilder(nativeChecker,"--live-paired",locked.getAbsolutePath())
            .inheritIO().start().waitFor()==0,"paired inputs from separate checks");
        // Same pure selector, different spelling of literals, spaces and grouping.
        String expressions=synced.replace("if $v0 == 1","if (($v0 & 0x01) / 2) >= 0.5")
            .replace("if $v0==1","if ($v0&0b1)/2.0>=.5");
        GimiPatternsTest.put(src,"Citlali.ini",expressions);
        File correlated=new File(base,"live-expression-pair");
        ModelConverter.convert(src,null,correlated,0,options,DECODE,new StringBuilder());
        Json.arr(Fixtures.part(correlated,0).get("runtimeDraws"),"equivalent expression trees must keep the two providers paired",6,6);
        ok(Arrays.equals(Files.readAllBytes(new File(locked,"model.bin").toPath()),Files.readAllBytes(new File(correlated,"model.bin").toPath())),
            "equivalent provider guards changed the packaged streams");
        if(nativeChecker!=null)ok(new ProcessBuilder(nativeChecker,"--live-paired",correlated.getAbsolutePath())
            .inheritIO().start().waitFor()==0,"paired expression playback");
        GimiPatternsTest.put(src,"Citlali.ini",expressions.replace(">=.5",">=.75"));
        File unequal=new File(base,"live-expression-different");
        ModelConverter.convert(src,null,unequal,0,options,DECODE,new StringBuilder());
        Json.arr(Fixtures.part(unequal,0).get("runtimeDraws"),"different thresholds must remain independent",10,10);
        String mutated=synced.replace("if $v0==1","$v0 = 0\nif $v0==1");
        GimiPatternsTest.put(src,"Citlali.ini",mutated);
        File uncertain=new File(base,"live-uncertain");
        ModelConverter.convert(src,null,uncertain,0,options,DECODE,new StringBuilder());
        Json.arr(Fixtures.part(uncertain,0).get("runtimeDraws"),"mutable guards must remain independent",10,10);
        // Equal initial values and exit counts alone cannot correlate two selectors.
        GimiPatternsTest.put(src,"Citlali.ini",synced.replace("if $v0==1","if $v18==1"));
        File distinct=new File(base,"live-distinct");
        ModelConverter.convert(src,null,distinct,0,options,DECODE,new StringBuilder());
        Json.arr(Fixtures.part(distinct,0).get("runtimeDraws"),"distinct guards must remain independent",10,10);
        // Two separate checks have the same decision tree. The first two
        // leaves repeat a complete pair, and the last two share Position.
        String nested=synced.replace("if $v0 == 1\nvb0 = ResourceA\nelse\nvb0 = ResourceCitlaliPosition\nendif",
            "vb0 = ResourceCitlaliPosition\nif ($v0 == 1 || $v3 == 1)\nif $v4\nvb0 = ref ResourceA\nelse\nvb0 = ResourceA\nendif\nelse if $v18 == 1\nvb0 = ResourceCitlaliPosition\nendif")
            .replace("if $v0==1\nvb1 = ResourceB\nelse\nvb1 = ResourceCitlaliBlend\nendif",
            "vb1 = ResourceCitlaliBlend\nif ($v0==1||$v3==1)\nif $v4\nvb1 = ResourceB\nelse\nvb1 = ref ResourceB\nendif\nelse if $v18==1\nvb1 = ResourceB\nendif");
        nested=nested.replace("else if $v18==1","elif $v18==1");
        GimiPatternsTest.put(src,"Citlali.ini",nested);
        ModelConverter.Ini checked=new ModelConverter.Ini(src);
        ModelConverter.Section blendCheck=checked.section("TextureOverrideCitlaliBlend");
        Map<String,Integer> state=new HashMap<>(checked.vars);
        state.put("$v18",1);
        ok(checked.active(blendCheck,state).contains("vb1 = ResourceB"),"elif missed its selected weight");
        ModelConverter.Section flow=new ModelConverter.Section("CommandListFlow");
        Collections.addAll(flow.lines,"if $v0 == 0","vb0 = ResourceA","elif 1 / $v0 == 1","vb0 = ResourceB",
            "else if $v0 == 2","vb0 = ResourceC","else","if 1 / $v0","vb0 = null","endif","endif");
        for(int i=0;i<3;i++){
            state.put("$v0",i);
            ok(checked.active(flow,state).equals(Collections.singletonList("vb0 = Resource"+"ABC".charAt(i))),
                "only evaluate and bind the first matching arm "+i);
        }
        File tree=new File(base,"live-tree");
        ModelConverter.convert(src,null,tree,0,options,DECODE,new StringBuilder());
        List<Object> treeRows=Json.arr(Fixtures.part(tree,0).get("runtimeDraws"),"three reachable pairs plus UV",8,8);
        for(Object row:treeRows)ok(!row.toString().contains("first.buf")||row.toString().contains("second.buf"),"crossed exits "+row);
        if(nativeChecker!=null)ok(new ProcessBuilder(nativeChecker,"--live-tree",tree.getAbsolutePath())
            .inheritIO().start().waitFor()==0,"nested shared input playback");
        GimiPatternsTest.put(src,"Citlali.ini",nested.replace("$v18==1","$v17==1"));
        File divergent=new File(base,"live-divergent");
        ModelConverter.convert(src,null,divergent,0,options,DECODE,new StringBuilder());
        Json.arr(Fixtures.part(divergent,0).get("runtimeDraws"),"different nested selectors",10,10);
        // A single checked override can write both skin inputs. Its exits are
        // tuples; mixing A with the original weights is never a legal choice.
        String joint=text.substring(0,text.indexOf("[TextureOverrideCitlaliPosition]"))
            +"[TextureOverrideInput]\nhash = 11111111\nrun = CommandListBoth\nhandling = skip\ndraw = 6,0\n"
            +"[CommandListBoth]\nif "+flags+"\nResourceView = ref ResourceA\nvb0 = ref ResourceView\nvb1 = ResourceB\n"
            +"else\nvb0 = ResourceCitlaliPosition\nvb1 = ResourceCitlaliBlend\nendif\n"
            +text.substring(text.indexOf("[TextureOverrideCitlaliTexcoord]"));
        GimiPatternsTest.put(src,"Citlali.ini",joint);
        ok(ModelConverter.runtimeGeometrySections(new ModelConverter.Ini(src),src)!=null,"joint provider fell back to enumeration");
        File paired=new File(base,"paired-output");
        ModelConverter.convert(src,null,paired,0,options,DECODE,new StringBuilder());
        Map<String,Object> pairedPart=Fixtures.part(paired,0);
        ok(!pairedPart.containsKey("sourceSkin"),"one override is not evidence for two PC input hashes");
        List<Object> pairedRows=Json.arr(pairedPart.get("runtimeDraws"),"two pairs plus independent UV per part",6,6);
        for(Object row:pairedRows){
            String sig=row.toString();
            ok(sig.contains("first.buf")==sig.contains("second.buf"),"mixed mutually exclusive inputs "+sig);
        }
        if(nativeChecker!=null)ok(new ProcessBuilder(nativeChecker,"--live-paired",paired.getAbsolutePath())
            .inheritIO().start().waitFor()==0,"paired input playback");
        // A static pair is still a single check, including when only the
        // independently supplied UV stream has a selector.
        String constant=joint.substring(0,joint.indexOf("[CommandListBoth]"))
            +"[CommandListBoth]\nvb0 = ResourceCitlaliPosition\nvb1 = ResourceCitlaliBlend\n"
            +joint.substring(joint.indexOf("[TextureOverrideCitlaliTexcoord]"));
        for(boolean uv:new boolean[]{true,false}){
            String cfg=uv?constant:constant.replace("if $v19 == 1\nResourceView = ref ResourceC\nvb1 = ref ResourceView\nelse\nvb1 = ResourceCitlaliTexcoord\nendif","vb1 = ResourceCitlaliTexcoord");
            GimiPatternsTest.put(src,"Citlali.ini",cfg);
            File fixedPair=new File(base,"constant-pair-"+uv);
            ModelConverter.convert(src,null,fixedPair,0,options,DECODE,new StringBuilder());
            ok(!Fixtures.part(fixedPair,0).containsKey("sourceSkin"),"constant pair invented a second hash, UV selector="+uv);
            Map<String,Object> logic=Json.obj(Fixtures.manifest(fixedPair).get("logic"),"constant logic");
            Map<String,Object> pass=Json.obj(Json.arr(logic.get("passes"),"passes",1,64).get(0),"skin");
            ok("vb1".equals(pass.get("pairedOutput"))&&Json.obj(pass.get("bindings"),"bindings").size()==1,
                "constant pair checked twice "+pass);
            if(nativeChecker!=null)ok(new ProcessBuilder(nativeChecker,uv?"--live-pair-uv":"--live-pair-fixed",fixedPair.getAbsolutePath())
                .inheritIO().start().waitFor()==0,"static input pair playback");
        }
        // The same Position may legitimately have two Blend views. Do not
        // infer the missing fourth pair. Moving the slots changes no layout.
        String triples=joint.replace("else\nvb0 = ResourceCitlaliPosition",
            "else if $v18 == 1\nvb0 = ResourceCitlaliPosition\nvb1 = ResourceB\nelse\nvb0 = ResourceCitlaliPosition");
        int attributes=triples.indexOf("[TextureOverrideCitlaliTexcoord]");
        triples=triples.substring(0,attributes).replace("vb0 =","vb3 =").replace("vb1 =","vb5 =")+triples.substring(attributes);
        File moved=new File(base,"paired-moved");
        GimiPatternsTest.put(src,"Citlali.ini",triples);
        ModelConverter.convert(src,null,moved,0,options,DECODE,new StringBuilder());
        List<Object> movedRows=Json.arr(Fixtures.part(moved,0).get("runtimeDraws"),"three pairs plus UV per part",8,8);
        for(Object row:movedRows)ok(!row.toString().contains("first.buf")||row.toString().contains("second.buf"),
            "invented a fourth combination "+row);
        if(nativeChecker!=null)ok(new ProcessBuilder(nativeChecker,"--live-paired",moved.getAbsolutePath())
            .inheritIO().start().waitFor()==0,"non-default slots and shared position");
        GimiPatternsTest.put(src,"Citlali.ini",joint.replace("ib = ResourceCitlaliHeadIB",
            "ib = ResourceCitlaliHeadIB\nvb0 = ResourceCitlaliPosition"));
        File fixedPart=new File(base,"paired-fixed");
        ModelConverter.convert(src,null,fixedPart,0,options,DECODE,new StringBuilder());
        List<Object> fixedRows=Json.arr(Fixtures.part(fixedPart,0).get("runtimeDraws"),"one local slot",6,6);
        for(Object row:fixedRows)if(Fixtures.number(Json.obj(row,"pinned"),"sourceSlot")==0)
            ok(!row.toString().contains("first.buf"),"pinned Position switched with the paired Blend");
        GimiPatternsTest.put(src,"Citlali.ini",joint+"\n[TextureOverrideOther]\nhash = 11111111\nhandling = skip\n");
        ok(ModelConverter.runtimeGeometrySections(new ModelConverter.Ini(src),src)==null,"do not synthesize ambiguous triggers");
        for(String unsafe:new String[]{"vb1 = null","vb1 = ResourceC","vb1 = ResourceA","vb1 = ref vb7","vb1 = ResourceB\nvb2 = ResourceC"}){
            GimiPatternsTest.put(src,"Citlali.ini",joint.replace("vb1 = ResourceB",unsafe));
            ok(ModelConverter.runtimeGeometrySections(new ModelConverter.Ini(src),src)==null,"invalid stream pair "+unsafe);
        }
        // A draw can pin the default Position even when its provider switches.
        // Sharing the initial file must not import the provider's other views.
        String fixed=text.replace("ib = ResourceCitlaliHeadIB","ib = ResourceCitlaliHeadIB\nvb0 = ResourceCitlaliPosition");
        GimiPatternsTest.put(src,"Citlali.ini",fixed);
        File pinned=new File(base,"live-pinned-out");
        ModelConverter.convert(src,null,pinned,0,options,DECODE,new StringBuilder());
        List<Object> independent=Json.arr(Fixtures.part(pinned,0).get("runtimeDraws"),"pinned and inherited",8,8);
        for(Object row:independent){
            Map<String,Object> info=Json.obj(row,"pinned stream");
            if(Fixtures.number(info,"sourceSlot")==0)ok(!info.toString().contains("first.buf"),"local VB inherited an unrelated alternate");
        }
        // A temporary used and released inside each branch is not a
        // persistent geometry dimension. Only two VB0 views reach the draw.
        StringBuilder sequence=new StringBuilder(),declarations=new StringBuilder();
        for(int i=0;i<20;i++){
            String alias="ResourceTemp"+i;
            declarations.append("[").append(alias).append("]\n");
            sequence.append("if $v").append(i).append(" == 1\n").append(alias)
                .append(" = ref ResourceA\nvb0 = ref ").append(alias).append("\nendif\n");
        }
        String many=text.replace("if "+flags+"\nvb0 = ResourceA\nelse\nvb0 = ResourceCitlaliPosition\nendif",
            "vb0 = ResourceCitlaliPosition\n"+sequence)+declarations;
        GimiPatternsTest.put(src,"Citlali.ini",many);
        ok(ModelConverter.runtimeGeometrySections(new ModelConverter.Ini(src),src)!=null,"temporary aliases multiplied 20 independent conditions");
        File compact=new File(base,"live-temps-out");
        ModelConverter.convert(src,null,compact,0,options,DECODE,new StringBuilder());
        Json.arr(Fixtures.part(compact,0).get("runtimeDraws"),"only distinct file views",10,10);
        GimiPatternsTest.put(src,"Citlali.ini",text.replace("vb0 = ResourceA","vb0 = null"));
        ok(ModelConverter.runtimeGeometrySections(new ModelConverter.Ini(src),src)==null,"a null slot cannot be projected as a file view");
        GimiPatternsTest.put(src,"Citlali.ini",text.replace("vb0 = ResourceA","vb0 = ResourceB"));
        ok(ModelConverter.runtimeGeometrySections(new ModelConverter.Ini(src),src)==null,"do not join incompatible layouts");
    }
    private static void nestedRuntimeDraws(File base)throws Exception{
        StringJoiner predicate=new StringJoiner(" || ");
        StringBuilder keys=new StringBuilder();
        for(int i=0;i<20;i++){
            predicate.add("$v"+i+" == 1");
            keys.append("[KeyPick").append(i).append("]\nkey = ").append((char)('A'+i))
                .append("\ntype = cycle\n$v").append(i).append(" = 0,1\n");
        }
        String text=GimiPatternsTest.ini(GimiPatternsTest.varDecls(20),"","","")
            .replace("handling = skip\ndrawindexed = auto","handling = skip")
            .replace("ps-t0 = ResourceCitlaliHeadDiffuse\n","ps-t0 = ResourceCitlaliHeadDiffuse\ndrawindexed = auto\n")
            .replace("ps-t0 = ResourceCitlaliBodyDiffuse\n","ps-t0 = ResourceCitlaliBodyDiffuse\nrun = CommandListChoose\nrun = CommandListRender\n")
            +"\n[CommandListChoose]\nif "+predicate+"\nrun = CommandListOther\nendif\n"
            +"[CommandListOther]\nib = ResourceCitlaliHeadIB\nps-t0 = ResourceCitlaliHeadDiffuse\nps-t69 = ResourceMask\n"
            +"[CommandListRender]\ndrawindexed = 3,0,0\n[ResourceMask]\nfilename = Mask.dds\n"+keys;
        File src=GimiPatternsTest.mod(base,"nested-runtime",text),out=new File(base,"nested-runtime-out");
        GimiPatternsTest.put(src,"Mask.dds",new byte[128]);
        ModelConverter.Options options=new ModelConverter.Options().variants(true);
        options.indexedVulkan=options.resourceOnly=true;
        StringBuilder log=new StringBuilder();
        ModelConverter.convert(src,null,out,0,options,DECODE,log);
        Map<String,Object> m=Fixtures.manifest(out),logic=Json.obj(m.get("logic"),"logic");
        ok(!m.containsKey("variants")&&!log.toString().contains("只用初始值"),"unexpected enumeration: "+log);
        Json.arr(logic.get("keys"),"independent key cycles",20,20);
        Json.arr(Fixtures.part(out,0).get("runtimeDraws"),"three reachable draw bindings",3,3);
        ok(m.containsKey("shaderTextures"),"non-default effect mask missing");
        if(nativeChecker!=null){
            Process p=new ProcessBuilder(nativeChecker,"--live-branches",out.getAbsolutePath(),"CitlaliBody","$v19").inheritIO().start();
            ok(p.waitFor()==0,"native live branch selection failed");
        }
        // A shader mask can be captured through a temporary SRV. Only the
        // view at the read belongs to the effect, not the later slot write.
        String routed=text.replace("ps-t69 = ResourceMask",
            "ps-t7 = ResourceMask\nrun = CommandListSnapshot\nps-t7 = ResourceCitlaliBodyDiffuse\n"
            +"ps-t7 = null\nps-t69 = no_view_cache ref ResourceSaved\nps-t70 = ref ps-t69")
            +"\n[CommandListSnapshot]\nResourceSaved = ref ps-t7\n[ResourceSaved]\n";
        File routedOut=new File(base,"nested-effects");
        GimiPatternsTest.put(src,"Citlali.ini",routed);
        ModelConverter.convert(src,null,routedOut,0,options,DECODE,new StringBuilder());
        Map<String,Object> routedManifest=Fixtures.manifest(routedOut);
        Map<String,Object> images=Json.obj(routedManifest.get("shaderTextures"),"referenced effect views");
        for(String prefix:new String[]{"69:","70:"})ok(images.keySet().stream().anyMatch(key->key.startsWith(prefix)&&key.contains("\\mask")),
            "secondary effect source missing "+images.keySet());
        ok(!images.keySet().toString().contains("bodydiffuse"),"late slot assignment changed a captured resource");
        Json.arr(Fixtures.part(routedOut,0).get("runtimeDraws"),"temporary slots should not add geometry",3,3);
        if(nativeChecker!=null)ok(new ProcessBuilder(nativeChecker,"--live-effects",routedOut.getAbsolutePath(),"CitlaliBody","$v19")
            .inheritIO().start().waitFor()==0,"live mask via temporary SRV");
        // Saving a register and restoring it after rebind must also work
        // when the final destination is a packed material slot.
        File saved=new File(base,"nested-srv-material");
        GimiPatternsTest.put(src,"Citlali.ini",text.replace("ps-t0 = ResourceCitlaliHeadDiffuse\nps-t69",
            "ps-t7 = ResourceCitlaliHeadDiffuse\nResourceTemp = ref ps-t7\nps-t7 = null\nps-t0 = ref ResourceTemp\nps-t69")
            +"\n[ResourceTemp]\n");
        ModelConverter.convert(src,null,saved,0,options,DECODE,new StringBuilder());
        Json.arr(Fixtures.part(saved,0).get("runtimeDraws"),"material views",3,3);
        ok(Arrays.equals(Files.readAllBytes(new File(saved,"model.bin").toPath()),Files.readAllBytes(new File(out,"model.bin").toPath())),
            "equivalent SRV paths should preserve material and mask bytes");
        if(nativeChecker!=null)ok(new ProcessBuilder(nativeChecker,"--live-branches",saved.getAbsolutePath(),"CitlaliBody","$v19")
            .inheritIO().start().waitFor()==0,"live material reference");
        // A helper INI may own the only effect references. A second
        // command list with the same temporary slot is not its caller.
        File helpers=GimiPatternsTest.mod(base,"peer-effects",GimiPatternsTest.ini("","","",""));
        GimiPatternsTest.put(helpers,"helper.ini","namespace = Overlay\n[CommandListSelect]\n"
            +"if $pick\nps-t9 = ResourceA\nelse\nps-t9 = ResourceB\nendif\n"
            +"ps-t9 = ref unless_null null\npre ps-t69 = ref ps-t9\n"
            +"[CommandListUnrelated]\nps-t9 = ResourceC\n[Constants]\nglobal $pick = 0\n"
            +"[ResourceA]\nfilename = A.dds\n[ResourceB]\nfilename = B.dds\n[ResourceC]\nfilename = C.dds\n");
        for(String letter:new String[]{"A","B","C"})GimiPatternsTest.put(helpers,letter+".dds",new byte[128]);
        File peers=new File(base,"peer-effects-out");
        ModelConverter.convert(helpers,null,peers,0,options,DECODE,new StringBuilder());
        String views=Json.obj(Fixtures.manifest(peers).get("shaderTextures"),"helper views").keySet().toString();
        ok(views.contains("69:resource\\overlay\\a")&&views.contains("69:resource\\overlay\\b")
            &&!views.contains("69:resource\\overlay\\c"),"section-local slot reachability "+views);
        // The instance range belongs to the live call, not to the packed mesh.
        String instanced=text.replace("drawindexed = auto","drawindexedinstanced = auto")
            .replace("drawindexed = 3,0,0","drawindexedinstanced = 3, INSTANCE_COUNT + $v19, 0, 0, FIRST_INSTANCE + 2");
        File instances=new File(base,"nested-instances");
        GimiPatternsTest.put(src,"Citlali.ini",instanced);
        ok(ModelConverter.runtimeGeometrySections(new ModelConverter.Ini(src),src)!=null,"five-argument instanced draw lost the live geometry path");
        ModelConverter.convert(src,null,instances,0,options,DECODE,new StringBuilder());
        Json.arr(Fixtures.part(instances,0).get("runtimeDraws"),"instance arguments must not multiply geometry",3,3);
        ok(Arrays.equals(Files.readAllBytes(new File(instances,"model.bin").toPath()),Files.readAllBytes(new File(out,"model.bin").toPath())),
            "instance-only changes must preserve geometric data");
        if(nativeChecker!=null)ok(new ProcessBuilder(nativeChecker,"--live-instances",instances.getAbsolutePath(),"CitlaliBody","$v19")
            .inheritIO().start().waitFor()==0,"live instance range and automatic draw");
        String formula=instanced.replace("3, INSTANCE_COUNT + $v19, 0, 0, FIRST_INSTANCE + 2",
            "7 / 2, INSTANCE_COUNT + $v19 + 0.5, (0b11 & 0x4), -0.25, FIRST_INSTANCE + 2.75");
        File calc=new File(base,"formula-instances");
        GimiPatternsTest.put(src,"Citlali.ini",formula);
        ok(ModelConverter.runtimeGeometrySections(new ModelConverter.Ini(src),src)!=null,"constant expressions lost the live geometry path");
        ModelConverter.convert(src,null,calc,0,options,DECODE,new StringBuilder());
        ok(Arrays.equals(Files.readAllBytes(new File(instances,"model.bin").toPath()),Files.readAllBytes(new File(calc,"model.bin").toPath())),
            "expression ranges must address the same packed geometry");
        Json.arr(Fixtures.part(calc,0).get("runtimeDraws"),"constant ranges",3,3);
        if(nativeChecker!=null)ok(new ProcessBuilder(nativeChecker,"--live-instances",calc.getAbsolutePath(),"CitlaliBody","$v19")
            .inheritIO().start().waitFor()==0,"real-time instance expressions with constant geometry");
        for(String invalid:new String[]{"3,1,0,0","3,1,$v19,0,0","3,,0,0,0","3,1,0,-1,0,0",
                "3 / 0,1,0,0,0","3,1,frame_number,0,0","random(4),1,0,0,0","-1,1,0,0,0","3,1,0,1e40,0"}){
            GimiPatternsTest.put(src,"Citlali.ini",instanced.replace("3, INSTANCE_COUNT + $v19, 0, 0, FIRST_INSTANCE + 2",invalid));
            ok(ModelConverter.runtimeGeometrySections(new ModelConverter.Ini(src),src)==null,"unsafe instanced range "+invalid);
        }
        String inherited=text.replace("handling = skip\n\n","handling = skip\ndrawindexed = auto\n\n")
            .replace("ps-t0 = ResourceCitlaliHeadDiffuse\ndrawindexed = auto","ps-t0 = ResourceCitlaliHeadDiffuse")
            .replace("run = CommandListRender\n","");
        File auto=new File(base,"nested-runtime-auto");
        GimiPatternsTest.put(src,"Citlali.ini",inherited);
        ModelConverter.convert(src,null,auto,0,options,DECODE,new StringBuilder());
        Json.arr(Fixtures.part(auto,0).get("runtimeDraws"),"hash-wide auto and nested conditional IB",3,3);
        if(nativeChecker!=null){
            Process p=new ProcessBuilder(nativeChecker,"--live-branches",auto.getAbsolutePath(),"CitlaliBody","$v19").inheritIO().start();
            ok(p.waitFor()==0,"inherited drawindexed = auto must read the current child's bindings");
        }
        File autoInstances=new File(base,"nested-instances-auto");
        GimiPatternsTest.put(src,"Citlali.ini",inherited.replace("drawindexed = auto","drawindexedinstanced = auto"));
        ModelConverter.convert(src,null,autoInstances,0,options,DECODE,new StringBuilder());
        Json.arr(Fixtures.part(autoInstances,0).get("runtimeDraws"),"inherited instance range",3,3);
        if(nativeChecker!=null)ok(new ProcessBuilder(nativeChecker,"--live-auto-instances",autoInstances.getAbsolutePath(),"CitlaliBody","$v19")
            .inheritIO().start().waitFor()==0,"hash-wide instanced auto must inherit both caller instance fields");
        GimiPatternsTest.put(src,"Citlali.ini",inherited.replace("drawindexed = auto","match_first_index = 6\ndrawindexed = auto"));
        ok(ModelConverter.runtimeGeometrySections(new ModelConverter.Ini(src),src)==null,"a scoped auto cannot supply other segments");
        GimiPatternsTest.put(src,"Citlali.ini",inherited.replace("drawindexed = auto","match_priority = -1\ndrawindexed = auto"));
        ok(ModelConverter.runtimeGeometrySections(new ModelConverter.Ini(src),src)==null,"auto before the child cannot read its IB");
        GimiPatternsTest.put(src,"Citlali.ini",text.replace("run = CommandListOther","run = CommandListChoose"));
        ok(ModelConverter.runtimeGeometrySections(new ModelConverter.Ini(src),src)==null,"recursive run must not expand");
    }
    private static void conditionalMaterialDraws(File base)throws Exception{
        // Sixteen independent toggles, but only two source ranges and no default Body draw.
        StringBuilder switches=new StringBuilder(),condition=new StringBuilder();
        for(int i=0;i<16;i++){
            switches.append("\n[KeyChoice").append(i).append("]\nkey = ").append((char)('A'+i))
                .append("\ntype = cycle\n$v").append(i).append(" = 0,1\n");
            if(i!=0)condition.append(" || ");
            condition.append("$v").append(i).append(" == 1");
        }
        String text=GimiPatternsTest.ini(GimiPatternsTest.varDecls(16),"","","")
            .replace("handling = skip\ndrawindexed = auto","handling = skip")
            .replace("ps-t0 = ResourceCitlaliHeadDiffuse\n","ps-t0 = ResourceCitlaliHeadDiffuse\nrun = CommandList\\TexFx\\T.1\ndrawindexed = 3,0,0\n")
            .replace("ps-t0 = ResourceCitlaliBodyDiffuse\n","ps-t0 = ResourceCitlaliBodyDiffuse\nrun = CommandList\\global\\ORFix\\NNFix\n"
                +"if "+condition+"\ndrawindexed = 3,0,0\nelse\ndrawindexed = 0\nendif\n")+switches;
        File src=GimiPatternsTest.mod(base,"conditional-materials",text),out=new File(base,"conditional-materials-out");
        ModelConverter.Options options=new ModelConverter.Options().variants(true);
        options.indexedVulkan=options.resourceOnly=true;
        StringBuilder log=new StringBuilder();
        ModelConverter.convert(src,null,out,0,options,DECODE,log);
        Map<String,Object> part=Fixtures.part(out,0);
        ok(part.containsKey("runtimeDraws")&&!log.toString().contains("只用初始值"),"material calls should not force enumeration: "+log);
        Json.arr(part.get("runtimeDraws"),"both geometry ranges",2,2);
        Json.arr(part.get("sourceDraws"),"both source segments",2,2);
        Map<String,Object> fields=Json.obj(Json.obj(Fixtures.manifest(out).get("logic"),"logic").get("fields"),"fields");
        ok(Json.obj(fields.get("CitlaliBody"),"conditional fields").containsKey("mat-nn-color"),
            "non-default material snapshots must be available to the live INI");
        ok(Fixtures.draws(out,0,new HashMap<>()).size()==1,"conditional segment is hidden at startup");
        // The union of alternatives is not a single frame. The material
        // call reads its inputs before a later PS write, including in a local list.
        StringBuilder choices=new StringBuilder();
        for(int n=0;n<72;n++)choices.append(n==0?"if ":"elif ").append("$v0 == ").append(n)
            .append("\nrun = CommandListPalette\nps-t0 = ResourceCitlaliBodyDiffuse\ndrawindexed = 3,0,0\n");
        choices.append("endif\nendif\n"); // orphan endif follows the same tolerance as the interpreter
        String many=text.replace("run = CommandList\\global\\ORFix\\NNFix\nif "+condition+
            "\ndrawindexed = 3,0,0\nelse\ndrawindexed = 0\nendif\n",choices.toString())+
            "\n[CommandListPalette]\nif $v1\nps-t0 = ResourceCitlaliHeadDiffuse\nelse\nps-t0 = ResourceCitlaliBodyDiffuse\nendif\n"+
            "run = CommandList\\global\\ORFix\\NNFix\n";
        GimiPatternsTest.put(src,"Citlali.ini",many);
        log.setLength(0);
        File bulk=new File(base,"conditional-bulk");
        ModelConverter.convert(src,null,bulk,0,options,DECODE,log);
        Map<String,Object> projected=Fixtures.part(bulk,0);
        ok(projected.containsKey("runtimeDraws")&&!log.toString().contains("只用初始值"),"lost live alternatives: "+log);
        Json.arr(projected.get("runtimeDraws"),"two material snapshots plus head",3,3);
        GimiPatternsTest.put(src,"Citlali.ini",text+"\n[CommandList\\TexFx\\T.1]\ndrawindexed = 3,0,0\n");
        ok(ModelConverter.runtimeGeometrySections(new ModelConverter.Ini(src),src)==null,"a local list can draw and cannot be projected as a material call");
    }
    private static void staticBackend(File base)throws Exception{
        if(nativeChecker==null)return;ModelConverter.CoreDraws core=r->runNative("--draws",r,base);
        String text=GimiPatternsTest.ini("global $x = 0\n","","","");File src=GimiPatternsTest.mod(base,"backend",text);
        StringBuilder plain=new StringBuilder(),log=new StringBuilder();File a=new File(base,"backend-plain"),b=new File(base,"backend-core");
        ModelConverter.convert(src,null,a,10000107,new ModelConverter.Options(),DECODE,plain);ModelConverter.convert(src,null,b,10000107,new ModelConverter.Options().core(core),DECODE,log);
        Object pa=Json.obj(Json.read(new File(a,"model.json"),4L<<20),"m").get("parts"),pb=Json.obj(Json.read(new File(b,"model.json"),4L<<20),"m").get("parts");
        ok(log.toString().contains("3dm 后端：由逻辑核心按 XXMI 的方式运行 INI 决定绘制（2 次），与转换器自己的求值一致")&&!plain.toString().contains("3dm 后端"),"the backend's draws agree on a standard mod: "+log);
        ok(String.valueOf(pa).equals(String.valueOf(pb))&&Arrays.equals(Files.readAllBytes(new File(a,"model.bin").toPath()),Files.readAllBytes(new File(b,"model.bin").toPath())),"and the converted model is the same, byte for byte");
        GimiPatternsTest.put(src,"Citlali.ini",text.replace("ps-t0 = ResourceCitlaliBodyDiffuse\n","ps-t0 = ResourceCitlaliBodyDiffuse\ndrawindexed = 3, 0, 0\n"));
        GimiPatternsTest.put(src,"CitlaliBody.ib",ByteBuffer.allocate(24).order(ByteOrder.LITTLE_ENDIAN).putInt(3).putInt(4).putInt(5).putInt(0).putInt(1).putInt(2).array());   // its own draw: the first 3; auto: all 6
        StringBuilder both=new StringBuilder(),old=new StringBuilder();File c=new File(base,"backend-both"),d=new File(base,"backend-old");
        ModelConverter.convert(src,null,c,10000107,new ModelConverter.Options().core(core),DECODE,both);ModelConverter.convert(src,null,d,10000107,new ModelConverter.Options(),DECODE,old);
        long ic=0,id=0;for(Object x:Json.arr(Json.obj(Json.read(new File(c,"model.json"),4L<<20),"m").get("parts"),"parts",1,4))ic+=Fixtures.number(Json.obj(x,"p"),"indices");
        for(Object x:Json.arr(Json.obj(Json.read(new File(d,"model.json"),4L<<20),"m").get("parts"),"parts",1,4))id+=Fixtures.number(Json.obj(x,"p"),"indices");
        ok(both.toString().contains("与转换器自己的求值不同，按 3dm 后端转换")&&both.toString().contains("3dm 后端有、旧求值没有：CitlaliBody count=auto start=0 ib=CitlaliBody.ib")&&ic==id+6,"the IB-level auto draw is drawn for the part too, as on PC: "+ic+" vs "+id+"\n"+both);
        String nested=text.replace("drawindexed = auto", "run = CustomShaderOuter")
            +"\n[CustomShaderOuter]\ncull = none\nrun = CustomShaderInner\n"
            +"[CustomShaderInner]\nblend = add one one\nrun = CustomShaderCompute\ndraw = 3, 2\ndraw = auto\ndrawinstanced = 6, 5, 7, 9\npost drawindexed = auto\n"
            +"[CustomShaderCompute]\ndispatch = 1, 2, 3\n";
        File nestedSrc=GimiPatternsTest.mod(base,"nested-shader",nested),nestedOut=new File(base,"nested-shader-out");
        StringBuilder nestedLog=new StringBuilder();
        ModelConverter.convert(nestedSrc,null,nestedOut,10000107,new ModelConverter.Options().core(core),DECODE,nestedLog);
        Map<String,Object> nestedModel=Json.obj(Json.read(new File(nestedOut,"model.json"),4L<<20),"nested model");
        ok(nestedLog.toString().contains("由逻辑核心按 XXMI")&&nestedModel.containsKey("logic")&&
            String.valueOf(pa).equals(String.valueOf(nestedModel.get("parts")))&&
            Arrays.equals(Files.readAllBytes(new File(a,"model.bin").toPath()),Files.readAllBytes(new File(nestedOut,"model.bin").toPath())),
            "scoped non-indexed draws and dispatches must remain live without contributing packed index ranges: "+nestedLog);
        ok(new ProcessBuilder(nativeChecker,nestedOut.getAbsolutePath()).inheritIO().start().waitFor()==0,
            "replay must include nested CustomShader post draws from the importer");
        // An outfit model (every outfit) and a frame animation (every frame): the same model either way, and the
        // logic data the game side matches against.
        String outfit=GimiPatternsTest.ini("global $look = 0\n","if $look == 1\nvb0 = ResourceNextPosition\nendif\n","","")+"[ResourceNextPosition]\nstride = 40\nfilename = Next.buf\n[KeyLook]\nkey = 1\ntype = cycle\n$look = 0,1\n";
        String program="[Present]\nif $counter % $speed == 0\nif $frame < $last\n$frame = $frame + 1\nelse\n$frame = $first\nendif\nendif\npost $counter = $counter + 1\n";
        String animated=GimiPatternsTest.ini("global $speed = 0.5\nglobal $counter = 0\nglobal $frame = 0\nglobal $first = 0\nglobal $last = 2\n","if $frame == 1\nvb0 = ResourceNextPosition\nendif\n","","")+"[ResourceNextPosition]\nstride = 40\nfilename = Next.buf\n"+program;
        for(String[] k:new String[][]{{"backend-outfit",outfit,"2 次"},{"backend-animation",animated,"6 次"}}){File m=GimiPatternsTest.mod(base,k[0],k[1]);byte[] next=Files.readAllBytes(new File(m,"CitlaliPosition.buf").toPath());ByteBuffer.wrap(next).order(ByteOrder.LITTLE_ENDIAN).putFloat(0,99);GimiPatternsTest.put(m,"Next.buf",next);
            File x=new File(base,k[0]+"-plain"),y=new File(base,k[0]+"-core");StringBuilder lx=new StringBuilder(),ly=new StringBuilder();
            ModelConverter.convert(m,null,x,10000107,new ModelConverter.Options().variants(true),DECODE,lx);ModelConverter.convert(m,null,y,10000107,new ModelConverter.Options().variants(true).core(core),DECODE,ly);
            ok(ly.toString().contains("与转换器自己的求值一致")&&Arrays.equals(Files.readAllBytes(new File(x,"model.bin").toPath()),Files.readAllBytes(new File(y,"model.bin").toPath())),k[0]+": the same model through the backend: "+ly);
            Map<String,Object> jx=Json.obj(Json.read(new File(x,"model.json"),4L<<20),"m"),jy=Json.obj(Json.read(new File(y,"model.json"),4L<<20),"m");
            ok(String.valueOf(jx.get("parts")).equals(String.valueOf(jy.get("parts")))&&String.valueOf(jx.get("logic")).equals(String.valueOf(jy.get("logic")))&&jy.get("logic")!=null,k[0]+": parts and logic data the same");
            Process check=new ProcessBuilder(nativeChecker,y.getAbsolutePath()).inheritIO().start();ok(check.waitFor()==0,k[0]+": the native driver follows it");}
        // GIMI can change a mesh's normal map while continuing to use the game's diffuse.
        String normalBinding="Resource\\GIMI\\NormalMap = ref ResourceEyesNormal\nrun = CommandList\\GIMI\\SetTextures\n";
        String partialIni=GimiPatternsTest.ini("","","run = CommandListEyes\n","")
            .replace("ps-t0 = ResourceCitlaliHeadDiffuse","ps-t0 = null")
            .replace("ib = ResourceCitlaliBodyIB","ib = ResourceCitlaliHeadIB")
            +"\n[CommandListEyes]\n"+normalBinding+"\n[ResourceEyesNormal]\nfilename = EyesNormal.dds\n";
        File partial=GimiPatternsTest.mod(base,"normal-only-mesh",partialIni),partialOut=new File(base,"normal-only-out");
        GimiPatternsTest.put(partial,"EyesNormal.dds",new byte[]{73});
        ModelConverter.convert(partial,null,partialOut,10000107,new ModelConverter.Options().fallback("Body"),
            image->ByteBuffer.allocate(16).order(ByteOrder.LITTLE_ENDIAN).putInt(1).putInt(2).putInt(image[0]&255).putInt(211).array(),new StringBuilder());
        Map<String,Object> normalMaterial=Fixtures.material(partialOut,"Material0");
        ok(!normalMaterial.containsKey("main")&&!normalMaterial.containsKey("original")&&pixel(partialOut,normalMaterial,"normalmap")==73,
            "normal map with inherited diffuse must be emitted: "+normalMaterial);
        Map<String,Object> colorMaterial=Fixtures.material(partialOut,"Material1");
        ok(colorMaterial.containsKey("main")&&pixel(partialOut,colorMaterial,"normalmap")==211,"mixed draw must flip the shared normal map only with its own diffuse");
        ByteBuffer indices=Fixtures.data(partialOut,0,"indices"),uv=Fixtures.data(partialOut,0,"uv");
        ok(uv.getFloat(8*indices.getInt(0)+4)==.25f&&uv.getFloat(8*indices.getInt(12)+4)==.75f,
            "draws sharing index and vertex streams must use the UV orientation of their own material");
        if(nativeChecker!=null){Process check=new ProcessBuilder(nativeChecker,partialOut.getAbsolutePath()).inheritIO().start();ok(check.waitFor()==0,"native loader accepts normal-only material");}
        // A texture-only mod (XXMI's GIMI SetTextures on the game's own draws, no IB or vertex buffer of its own): said
        // so, the main INI not listed as an auxiliary one, and the backend not asked to run draws there are none of.
        File tex=GimiPatternsTest.mod(base,"texture-only","[Constants]\nglobal $active\n[TextureOverrideBodyA]\nhash = d5ae71a3\nmatch_first_index = 0\nResource\\GIMI\\Diffuse = ref ResourceBodyDiffuse\nrun = CommandList\\GIMI\\SetTextures\n[TextureOverrideEyes]\nhash = 848c5980\nps-t1 = ResourceBodyDiffuse\n[ResourceBodyDiffuse]\nfilename = CitlaliHeadDiffuse.dds\n");
        StringBuilder tl=new StringBuilder();String why="";try{ModelConverter.convert(tex,null,new File(base,"texture-only-out"),10000107,new ModelConverter.Options().variants(true).core(core),DECODE,tl);}catch(IllegalArgumentException e){why=e.getMessage();}
        ok(why.contains("是纯贴图 MOD")&&!tl.toString().contains("未导入辅助 INI：Citlali.ini")&&tl.toString().contains("3dm 后端未用于本次转换：INI 没有模型绘制"),"a texture-only mod is named as one: "+why+"\n"+tl);
        // With a diagnostic folder (the App's GIBox/texture-diag): the INI's rules written for the game side, read-only;
        // a later conversion under that name that is not texture-only takes the stale diagnostic away.
        File diagDir=new File(base,"texture-diag");StringBuilder dl=new StringBuilder();String dwhy="";
        try{ModelConverter.convert(tex,null,new File(base,"texture-only-diag"),10000107,new ModelConverter.Options().variants(true).textureDiag(diagDir),DECODE,dl);}catch(IllegalArgumentException e){dwhy=e.getMessage();}
        File diag=new File(diagDir,"texture-only-diag.json");Map<String,Object> dj=diag.isFile()?Json.obj(Json.read(diag,4L<<20),"diag"):new LinkedHashMap<>();
        List<Object> drules=dj.containsKey("rules")?Json.arr(dj.get("rules"),"rules",0,100):new ArrayList<>();
        ok(dwhy.contains("是纯贴图 MOD")&&dwhy.contains("已写出只读诊断 texture-diag/texture-only-diag.json")&&"gibox-texture-diag".equals(dj.get("format"))&&drules.size()==2
            &&String.valueOf(drules.get(0)).contains("first=0")&&String.valueOf(drules.get(0)).contains("kind=segment")&&String.valueOf(drules.get(0)).contains("role=diffuse")&&String.valueOf(drules.get(0)).contains("external=[CommandList\\GIMI\\SetTextures]")
            &&String.valueOf(drules.get(1)).contains("kind=hash-unknown")&&String.valueOf(drules.get(1)).contains("slot=ps-t1")&&dl.toString().contains("texture-diag-ini TextureOverrideBodyA: hash=d5ae71a3 match_first_index=0 kind=segment")
            &&!new File(base,"texture-only-diag").exists(),"a texture-only mod gets its read-only diagnostic: "+dwhy+"\n"+dl+"\n"+dj);
        ModelConverter.convert(src,null,new File(base,"texture-only-diag"),10000107,new ModelConverter.Options().textureDiag(diagDir),DECODE,new StringBuilder());
        ok(!diag.exists(),"a mod that converts leaves no texture diagnostic of that name");
        // As the App imports it (0.7.52): a texture-only model folder (texture.json + decoded textures, no mesh), with the
        // rules, the variants and the decoded textures; the App reads it as a converted model; no stale diagnostic.
        File texVar=GimiPatternsTest.mod(base,"texture-mod","[Constants]\nglobal persist $colour = 0\n[KeySwap]\nkey = 0\ntype = cycle\n$colour = 0,1\n[TextureOverrideBodyA]\nhash = d5ae71a3\nmatch_first_index = 0\nif $colour == 0\nResource\\GIMI\\Diffuse = ref ResourceBodyDiffuse\nendif\nrun = CommandList\\GIMI\\SetTextures\n[TextureOverrideEyes]\nhash = 848c5980\nps-t1 = ResourceBodyDiffuse\n[ResourceBodyDiffuse]\nfilename = CitlaliHeadDiffuse.dds\n");
        File texOut=new File(base,"texture-mod-out");StringBuilder ml=new StringBuilder();TextureDiag.write(diagDir,"texture-mod-out",new LinkedHashMap<>());
        ModelConverter.convert(texVar,null,texOut,10000107,new ModelConverter.Options().variants(true).textureDiag(diagDir).textureMods(true),DECODE,ml);
        Map<String,Object> tj=Json.obj(Json.read(new File(texOut,"texture.json"),4L<<20),"texture.json");ModelManifest mm=ModelManifest.read(texOut);
        ok("gibox-texture-mod".equals(tj.get("format"))&&!new File(texOut,"model.json").exists()&&new File(texOut,"textures/0.rgba").length()==4&&ModelManifest.exists(texOut)&&mm.textureMod&&mm.id==10000107
            &&mm.vars.get("$colour").equals(Arrays.asList(0,1))&&mm.defaults.get("$colour")==0&&Variants.read(texOut).values.containsKey("$colour")&&!TextureDiag.file(diagDir,"texture-mod-out").exists()
            &&String.valueOf(tj.get("diag")).contains("TextureOverrideBodyA")&&ml.toString().contains("纯贴图 MOD：2 / 2 条规则有可写入的贴图")&&ml.toString().contains("完成："),"a texture-only mod imports as one: "+ml+"\n"+tj);
        String rawIni="[Constants]\nglobal $mode = 0\nglobal $tint = 1\n[TextureOverrideRaw]\nhash = 12345678\nrun = CommandListPaint\n[CommandListPaint]\n"
            +"ResourceAlias = ref ResourcePaint\nthis = ref ResourceAlias\n[ResourceAlias]\n[ResourcePaint]\nfilename = Pigment.dds\n"
            +"[KeyPalette]\nkey = P\ntype = cycle\n$mode = 0,1\n$tint = 1,0\n";
        File rawMod=GimiPatternsTest.mod(base,"raw-texture",rawIni),rawOut=new File(base,"raw-texture-out");
        GimiPatternsTest.put(rawMod,"Pigment.dds",new byte[]{'D','D','S',' ',11});
        ModelConverter.TextureDecoder packedDecoder=new ModelConverter.TextureDecoder(){
            public byte[] decode(byte[] image)throws Exception{return DECODE.decode(image);}
            public byte[] decodeModel(byte[] image,boolean linear,int color){
                ByteBuffer b=ByteBuffer.allocate(36).order(ByteOrder.LITTLE_ENDIAN);
                b.putInt(2).putInt(2).putInt(2).putInt(2);b.put(new byte[16]);b.putInt(0x02030405);return b.array();
            }
            public byte[] packDdsBlocks(byte[] image){
                return ByteBuffer.allocate(36).order(ByteOrder.LITTLE_ENDIAN).putInt(2).putInt(2).putInt(2).putInt(2).putInt(1).array();
            }
            public byte[] encodeGpu(byte[] image,boolean dds,boolean linear,int color,int role,boolean flip,boolean circle,float aspect,int fit){
                return ByteBuffer.allocate(52).order(ByteOrder.LITTLE_ENDIAN).putInt(2).putInt(2).putInt(2).putInt(2).putInt(10).array();
            }
        };
        ModelConverter.convert(rawMod,null,rawOut,Characters.SCENE,new ModelConverter.Options().textureMods(true),packedDecoder,new StringBuilder());
        Map<String,Object> nativePack=Json.obj(Json.read(new File(rawOut,"texture.json"),4L<<20),"direct texture");
        ModelManifest.Key palette=ModelManifest.read(rawOut).keys.get(0);
        ok(palette.file==0&&palette.selectable()&&palette.presets.get(1).values.equals(Json.of("$mode","1","$tint","0")),
            "texture packages expose the same multi-variable cycle metadata as models");
        ok("source.ini".equals(nativePack.get("gpuIni"))&&new String(Files.readAllBytes(new File(rawOut,"source.ini").toPath()),StandardCharsets.UTF_8).equals(rawIni)&&
            new File(rawOut,"textures/0.rgba").length()==16&&new File(rawOut,"textures/0.mips").length()==4&&
            new File(rawOut,"textures/0.blocks").length()==16&&new File(rawOut,"gpu/t-0-10.bin").length()==32,
            "keep the original resource program and prepared GPU upload encodings");
        String geometryIni="[TextureOverrideGeometry]\nhash = 12345678\nhandling = skip\n"
            +"vb0 = ref ResourceTriangle\nib = ref ResourceIndices\ndrawindexedinstanced = 3, 2, 1, -1, 3\n"
            +"[ResourceTriangle]\nfilename = Triangle.dat\ntype = Buffer\nstride = 12\nformat = DXGI_FORMAT_R32G32B32_FLOAT\n"
            +"[ResourceIndices]\ntype = Buffer\nfilename = Indices.ib\nformat = DXGI_FORMAT_R16_UINT\n";
        File geometrySrc=GimiPatternsTest.mod(base,"raw-geometry",geometryIni),geometryOut=new File(base,"raw-geometry-out");
        byte[] vertexBytes=new byte[8*12],indexBytes={0,0,1,0,7,0,2,0};
        vertexBytes[vertexBytes.length-1]=23;
        GimiPatternsTest.put(geometrySrc,"Triangle.dat",vertexBytes);
        GimiPatternsTest.put(geometrySrc,"Indices.ib",indexBytes);
        ModelConverter.convert(geometrySrc,null,geometryOut,Characters.SCENE,new ModelConverter.Options().textureMods(true),DECODE,new StringBuilder());
        Map<String,Object> geometryPack=Json.obj(Json.read(new File(geometryOut,"texture.json"),4L<<20),"direct geometry");
        List<Object> geometryBuffers=Json.arr(geometryPack.get("gpuBuffers"),"buffers",2,2);
        ok(Json.arr(geometryPack.get("textures"),"textures",0,0).isEmpty()
            &&Arrays.equals(vertexBytes,Files.readAllBytes(new File(geometryOut,(String)Json.obj(geometryBuffers.get(0),"vertex").get("file")).toPath()))
            &&Arrays.equals(indexBytes,Files.readAllBytes(new File(geometryOut,(String)Json.obj(geometryBuffers.get(1),"index").get("file")).toPath())),
            "independent VB and IB import keeps original bytes and needs no textures or skeleton");
        File oldGpuModel=new File(base,"oversize-gpu-model");
        Files.createDirectories(oldGpuModel.toPath());
        Map<String,Object> retained=Json.of("file","gpu/valid.bin","width",1024,"height",1024,"format",7);
        Map<String,Object> invalid=Json.of("file","gpu/too-large.bin","width",4096,"height",4096,"format",0);
        Map<String,Object> mainTexture=Json.of("width",1024,"height",1024,"data",Arrays.asList(0,8),"gpu",Arrays.asList(retained,invalid));
        Map<String,Object> oldModel=Json.of("gpuTextureVersion",1,"generation","original","logic",Json.of("main","original"),
            "materials",Collections.singletonList(Json.of("main",mainTexture)));
        File oldGpuManifest=new File(oldGpuModel,"model.json");
        Files.write(oldGpuManifest.toPath(),Json.write(oldModel).getBytes(StandardCharsets.UTF_8));
        ok(GpuTextures.upgradeModel(oldGpuModel)&&!GpuTextures.upgradeModel(oldGpuModel),"repair the manifest once without reconverting");
        Map<String,Object> repaired=Json.obj(Json.read(oldGpuManifest,4L<<20),"repaired model");
        Map<String,Object> repairedMaterial=Json.obj(Json.arr(repaired.get("materials"),"materials",1,1).get(0),"material");
        List<Object> gpu=Json.arr(Json.obj(repairedMaterial.get("main"),"main").get("gpu"),"gpu",1,1);
        ok("gpu/valid.bin".equals(Json.obj(gpu.get(0),"variant").get("file"))&&"original".equals(repaired.get("generation"))&&
            oldModel.get("logic").equals(repaired.get("logic")),"keep working GPU and INI data");
        String main="[Include]\ninclude = helper/Paint.ini\n[TextureOverrideEyes]\nhash = 12345678\n"
            +"match_vulkan = texture:87654321\nrun = CommandList\\PaintLib\\Apply\n";
        GimiPatternsTest.put(rawMod,"Citlali.ini",main);
        String helper="namespace = PaintLib\n[CommandListApply]\nthis = ref ResourcePaint\n[ResourcePaint]\nfilename = ../Pigment.dds\n";
        Files.createDirectories(new File(rawMod,"helper").toPath());
        GimiPatternsTest.put(rawMod,"helper/Paint.ini",helper);
        File oldManifest=new File(rawOut,TextureMod.FILE);
        nativePack.put("version",1);
        Files.write(oldManifest.toPath(),Json.write(nativePack).getBytes(StandardCharsets.UTF_8));
        File upgraded=new File(base,"native-upgraded");
        Importer.Mod oldPack=new Importer.Mod();oldPack.model=rawOut;oldPack.source=rawMod;
        ok(TextureMod.upgrade(oldPack,upgraded,packedDecoder,new StringBuilder())!=null,"upgrade the old texture package from its retained files");
        Map<String,Object> upgradedManifest=Json.obj(Json.read(new File(upgraded,TextureMod.FILE),4L<<20),"upgraded texture");
        ok(ModelManifest.readTextureMod(rawOut).version==1&&ModelManifest.readTextureMod(upgraded).version==TextureMod.VERSION&&
            upgradedManifest.containsKey("gpuIncludes")&&new String(Files.readAllBytes(new File(upgraded,"source-1.ini").toPath()),StandardCharsets.UTF_8).equals(helper)&&
            String.valueOf(upgradedManifest.get("textures")).contains("resource\\paintlib\\paint"),"stage the namespace and original resource without replacing the old package");
        // NPC and monster mods retain the scene classification, including meshes with only Vulkan draw rules.
        File sceneOut=new File(base,"texture-scene-out");StringBuilder sl=new StringBuilder();
        ModelConverter.convert(texVar,null,sceneOut,Characters.SCENE,new ModelConverter.Options().variants(true).textureMods(true),DECODE,sl);
        Map<String,Object> sj=Json.obj(Json.read(new File(sceneOut,"texture.json"),4L<<20),"texture.json");ModelManifest sm=ModelManifest.read(sceneOut);
        ok(sm.textureMod&&sm.id==Characters.SCENE&&String.valueOf(((Map<?,?>)sj.get("character")).get("id")).matches("1(\\.0)?")&&String.valueOf(((Map<?,?>)sj.get("diag")).get("character")).matches("1(\\.0)?"),"an NPC / monster texture mod: "+sj.get("character")+" "+((Map<?,?>)sj.get("diag")).get("character"));
        String sceneMesh="";try{ModelConverter.convert(src,null,new File(base,"scene-mesh-out"),Characters.SCENE,new ModelConverter.Options().textureMods(true),DECODE,new StringBuilder());}catch(IllegalArgumentException e){sceneMesh=e.getMessage();}
        ok(sceneMesh.contains("场景网格 MOD 需要先按 hash 匹配目标和内置骨骼")&&!new File(base,"scene-mesh-out").exists(),"a mesh mod for NPC / monster refused: "+sceneMesh);
        File gpuScene=new File(base,"scene-gpu-out");ModelConverter.Options gpuSceneOpt=new ModelConverter.Options();
        gpuSceneOpt.gpuScene=true;gpuSceneOpt.indexedVulkan=true;
        ModelConverter.convert(src,null,gpuScene,Characters.SCENE,gpuSceneOpt,DECODE,new StringBuilder());
        ok(ModelManifest.read(gpuScene).id==Characters.SCENE&&!Fixtures.part(gpuScene,0).containsKey("skeleton")&&
            Fixtures.part(gpuScene,0).containsKey("sourceDraws"),"scene mesh imports by its INI without database entries");
        String gpuMatch="vb0:a1a2a3a4,ps:b1b2b3b4,tex0.1:c1c2c3c4,cb0.3:d1d2d3d4,sb1.0:e1e2e3e4";
        File mixed=GimiPatternsTest.mod(base,"gpu-resources",GimiPatternsTest.ini("","","","").replace("match_first_index = 0\n",
            "match_first_index = 0\nmatch_index_count = 3\nmatch_vulkan = "+gpuMatch+"\n"));
        File mixedOut=new File(base,"gpu-resources-out");
        ModelConverter.convert(mixed,null,mixedOut,Characters.SCENE,gpuSceneOpt,DECODE,new StringBuilder());
        List<Object> matches=Json.arr(Fixtures.part(mixedOut,0).get("sourceDraws"),"source draws",2,2);
        ok(matches.stream().anyMatch(x->gpuMatch.equals(Json.obj(x,"draw").get("gpu"))&&!Json.obj(x,"draw").containsKey("ib")&&
           "44444444".equals(Json.obj(x,"draw").get("logicIb")))&&
           matches.stream().anyMatch(x->"44444444".equals(Json.obj(x,"draw").get("ib"))),"Vulkan rules and PC IB rules can target separate draws in one model");
        if(nativeChecker!=null){Process check=new ProcessBuilder(nativeChecker,mixedOut.getAbsolutePath()).inheritIO().start();ok(check.waitFor()==0,"native loader accepts mixed resource rules");}
        File sceneBones=new File(base,"scene-bones");Map<String,Object> sceneTarget=Fixtures.target("NpcBody",6,2,2);
        Fixtures.skeleton(sceneBones,Characters.SCENE,"NPC_Test",new String[]{"Scene0"},new String[]{"Root","Spine"},Collections.singletonMap("Scene0",sceneTarget));
        ModelConverter.Options sceneOpt=new ModelConverter.Options().textureMods(true).deviceRenderers(Collections.singletonMap("44444444","Scene0"));
        sceneOpt.sceneTargets=Arrays.asList(Json.of("target",sceneTarget,"owners",Arrays.asList("npc_test")));
        File meshOut=new File(base,"scene-mesh-valid");
        ModelConverter.convert(src,sceneBones,meshOut,Characters.SCENE,sceneOpt,DECODE,new StringBuilder());
        ok(ModelManifest.read(meshOut).id==Characters.SCENE&&Fixtures.part(meshOut,0).get("skeleton")!=null,"scene mesh keeps explicit target and embedded skeleton");
        if(nativeChecker!=null){Process check=new ProcessBuilder(nativeChecker,meshOut.getAbsolutePath()).inheritIO().start();ok(check.waitFor()==0,"native loader accepts scene mesh metadata");}
        File rigidSrc=GimiPatternsTest.mod(base,"rigid-weapon",text.replace("vb1 = ResourceCitlaliBlend\n", "").replace("draw = 6,0\n", ""));
        Map<String,Object> rigidTarget=Fixtures.target("Equip_Sword_Test",6,2,0);File rigidBones=new File(base,"rigid-bones");
        Fixtures.skeleton(rigidBones,Characters.SCENE,"Static",new String[]{"Scene0"},new String[]{"__rigid__"},Collections.singletonMap("Scene0",rigidTarget));
        ModelConverter.Options rigidOpt=new ModelConverter.Options().variants(true).deviceRenderers(Collections.singletonMap("44444444","Scene0"));
        rigidOpt.sceneTargets=Arrays.asList(Json.of("target",rigidTarget,"owners",Arrays.asList("@renderer:Equip_Sword_Test")));
        File rigidOut=new File(base,"rigid-out");ModelConverter.convert(rigidSrc,rigidBones,rigidOut,Characters.SCENE,rigidOpt,DECODE,new StringBuilder());
        ok(((Number)Json.obj(Fixtures.part(rigidOut,0).get("target"),"target").get("bones")).intValue()==0,"static weapon converts without a Blend binding");
        if(nativeChecker!=null){Process check=new ProcessBuilder(nativeChecker,rigidOut.getAbsolutePath()).inheritIO().start();ok(check.waitFor()==0,"native loader reads rigid weapon");}
        String packedIni="[TextureOverrideWeapon]\nhash = 11111111\nvb0 = ResourceWeapon\n[TextureOverrideWeaponIB]\nhash = 44444444\nhandling = skip\ndrawindexed = auto\n[TextureOverrideWeaponHead]\nhash = 44444444\nmatch_first_index = 0\nib = ResourceWeaponIB\n[ResourceWeapon]\ntype = Buffer\nstride = 28\nfilename = Weapon.buf\n[ResourceWeaponIB]\ntype = Buffer\nformat = DXGI_FORMAT_R16_UINT\nfilename = Weapon.ib\n";
        File packedSrc=GimiPatternsTest.mod(base,"packed-weapon",packedIni),packedOut=new File(base,"packed-out");
        ByteBuffer packed=ByteBuffer.allocate(84).order(ByteOrder.LITTLE_ENDIAN);
        for(int i=0;i<3;i++){packed.putShort((short)0x3c00).putShort((short)0).putShort((short)0).putShort((short)0x3c00);packed.put(new byte[]{0,127,0,0,(byte)255,(byte)128,0,(byte)255});packed.putShort((short)0x3800).putShort((short)0x3400).putShort((short)0).putShort((short)0x3c00);packed.put(new byte[]{127,0,0,127});}
        GimiPatternsTest.put(packedSrc,"Weapon.buf",packed.array());GimiPatternsTest.put(packedSrc,"Weapon.ib",ByteBuffer.allocate(6).order(ByteOrder.LITTLE_ENDIAN).putShort((short)0).putShort((short)1).putShort((short)2).array());
        ModelConverter.convert(packedSrc,rigidBones,packedOut,Characters.SCENE,rigidOpt,DECODE,new StringBuilder());
        Map<String,Object> packedPart=Fixtures.part(packedOut,0);
        ok(Fixtures.view(packedOut,Json.obj(packedPart.get("data"),"data").get("positions")).getFloat(0)==1f,"packed half position");
        Map<String,Object> packedData=Json.obj(packedPart.get("data"),"data");
        ok(Fixtures.view(packedOut,packedData.get("normals")).getFloat(4)==1f,"packed SNORM normal");
        ok(Fixtures.view(packedOut,packedData.get("uv")).getFloat(4)==.75f,"packed UV flipped once");
        ok(Fixtures.view(packedOut,packedData.get("colors")).get(0)==(byte)255,"packed color preserved");
        ok(Fixtures.view(packedOut,packedData.get("tangents")).getFloat(12)==1f,"packed tangent sign preserved");
        if(nativeChecker!=null){Process check=new ProcessBuilder(nativeChecker,packedOut.getAbsolutePath()).inheritIO().start();ok(check.waitFor()==0,"native loader reads packed static weapon");}
        packed.array()[6]=0;packed.array()[7]=0;GimiPatternsTest.put(packedSrc,"Weapon.buf",packed.array());
        try{ModelConverter.convert(packedSrc,rigidBones,new File(base,"bad-packed"),Characters.SCENE,rigidOpt,DECODE,new StringBuilder());ok(false,"unknown packed layout accepted");}catch(IllegalArgumentException expected){ok(expected.getMessage().contains("Packed28"),"invalid packed layout rejected: "+expected);}
        sceneOpt.deviceRenderers(Collections.singletonMap("11111111","Scene0"));
        try{ModelConverter.convert(src,sceneBones,new File(base,"scene-mesh-wrong-hash"),Characters.SCENE,sceneOpt,DECODE,new StringBuilder());ok(false,"scene draw borrowed another hash's skeleton");}
        catch(IllegalArgumentException expected){ok(expected.getMessage().contains("没有可用的内置骨骼"),"unmapped scene draw explains missing skeleton: "+expected);}
        String noUse="";try{ModelConverter.convert(GimiPatternsTest.mod(base,"texture-ramp","[TextureOverrideX]\nhash = 1\nps-t3 = ResourceRamp\n[ResourceRamp]\nfilename = Ramp.dds\n"),null,new File(base,"texture-ramp-out"),10000107,new ModelConverter.Options().textureMods(true),DECODE,new StringBuilder());}catch(IllegalArgumentException e){noUse=e.getMessage();}
        ok(noUse.contains("没有能写入的贴图")&&!new File(base,"texture-ramp-out").exists(),"nothing writable: refused, no folder: "+noUse);
        StringBuilder failed=new StringBuilder();ModelConverter.convert(src,null,new File(base,"backend-failed"),10000107,new ModelConverter.Options().core(r->"{\"ok\":false,\"reason\":\"no core\"}"),DECODE,failed);
        ok(failed.toString().contains("3dm 后端未用于本次转换：逻辑核心无法运行此 INI：no core；按转换器自己的求值"),"a core that cannot run leaves the converter's own evaluation: "+failed);
    }
    // A program that follows the clock (NahidaPoS's Qswap: Q shows the locked outfit for a while, ] / [ select):
    // no order to rehearse, so every outfit its draws can show is converted and the logic data is "driven"; without
    // the rehearsal it is refused as before. Its cycle key with back = is listed with "back".
    // A scheme shipped switched off (disabled/Q.ini, paths relative to the mod folder as on PC once moved up) is
    // offered beside the one XXMI loads (not a DISABLED... file, not a copy), converted from the folder it would be switched on in, and its logic data
    // leaves the other scheme out.
    private static void drivenOutfits(File base)throws Exception{
        if(nativeChecker==null)return;
        ModelConverter.Rehearsal native_=request->{File req=File.createTempFile("rehearse-",".json",base);Files.write(req.toPath(),request.getBytes("UTF-8"));
            Process p=new ProcessBuilder(nativeChecker,"--rehearse",req.getAbsolutePath()).redirectErrorStream(true).start();java.io.ByteArrayOutputStream bytes=new java.io.ByteArrayOutputStream();byte[] chunk=new byte[65536];for(int n;(n=p.getInputStream().read(chunk))>0;)bytes.write(chunk,0,n);String reply=new String(bytes.toByteArray(),"UTF-8").trim();ok(p.waitFor()==0,"rehearsal tool: "+reply);return reply;};
        String keys="[KeySel]\nkey = ]\nback = [\ntype = cycle\n$sel = 0,1\n[KeyQ]\nkey = q\ntype = cycle\n$press = 1\n";
        String program="[Present]\nif $press == 1\n$start = time\n$press = 0\nendif\nif time - $start < 3\n$look = 1\nelse\n$look = $sel\nendif\n";
        String text=GimiPatternsTest.ini("global $look = 0\nglobal persist $sel = 0\nglobal $press = 0\nglobal $start = -100\n","if $look == 1\nvb0 = ResourceNextPosition\nendif\n","","")+"[ResourceNextPosition]\nstride = 40\nfilename = Next.buf\n"+keys+program;
        File src=GimiPatternsTest.mod(base,"driven",text);byte[] next=Files.readAllBytes(new File(src,"CitlaliPosition.buf").toPath());ByteBuffer.wrap(next).order(ByteOrder.LITTLE_ENDIAN).putFloat(0,99);GimiPatternsTest.put(src,"Next.buf",next);
        boolean refused=false;try{ModelConverter.convert(src,null,new File(base,"driven-none"),10000107,new ModelConverter.Options().variants(true),DECODE,new StringBuilder());}catch(IllegalArgumentException e){refused=e.getMessage().contains("暂不支持此 Present 动画程序");}
        ok(refused,"without the rehearsal a program that follows the clock is refused as before");
        StringBuilder log=new StringBuilder();File out=new File(base,"driven-out");ModelConverter.convert(src,null,out,10000107,new ModelConverter.Options().variants(true).rehearsal(native_),DECODE,log);
        Map<String,Object> manifest=Json.obj(Json.read(new File(out,"model.json"),4L<<20),"model"),logic=Json.obj(manifest.get("logic"),"logic");ModelManifest read=ModelManifest.read(out);
        ok(read.vars.get("$look").equals(Arrays.asList(0,1))&&Boolean.TRUE.equals(logic.get("driven"))&&read.driven&&Json.arr(logic.get("variants"),"variants",2,2).size()==2,"every outfit the draws can show, driven: "+read.vars+" "+logic.get("driven"));
        boolean back=false;for(ModelManifest.Key k:read.keys)back|=k.section.equals("KeySel")&&k.back;ok(back,"the cycle key with back = is listed with back");
        ok(log.toString().contains("Present 程序跟随游戏")&&log.toString().contains("读取了 time"),"the conversion log says why and what the core does: "+log);
        Process check=new ProcessBuilder(nativeChecker,out.getAbsolutePath()).inheritIO().start();ok(check.waitFor()==0,"the native driver picks every converted outfit of a driven model");
        // The live engine knows whether all columns are safe even when a package has stale metadata.
        ModelManifest.Key cycle=read.keys.get(0);
        ok(cycle.directChoices(-1)==2&&cycle.directChoices(0)==0&&cycle.directChoices(3)==3&&cycle.directChoices(4097)==4097&&cycle.directChoices(Integer.MAX_VALUE)==0,
            "live direct selection overrides stale choices, with a bounded count");
        ok(ModelManifest.Key.selectedChoice(null,2)==null&&ModelManifest.Key.selectedChoice(-1,2)==null
                &&ModelManifest.Key.selectedChoice(-2,2)==null&&ModelManifest.Key.selectedChoice(0,0)==null,
            "opening before the first status or with no preset selected must leave every chip unselected");
        ok(ModelManifest.Key.selectedChoice(0,2)==0&&ModelManifest.Key.selectedChoice(2,3)==2
                &&ModelManifest.Key.selectedChoice(2,2)==null&&ModelManifest.Key.selectedChoice(1,2)==1,
            "a shrinking choice list clears the stale preset until the next valid snapshot");
        // Old metadata cannot distinguish a single guard from run=. Only the saved INI can.
        String guarded=text.replace("$sel = 0,1","condition = $press == 1\n$sel = 0,1");
        List<Object> oldKeys=ModelConverter.logicKeys(Arrays.asList(guarded));
        Json.obj(oldKeys.get(0),"key").remove("guarded");
        logic.put("keys",oldKeys);
        GimiPatternsTest.put(out,"model.json",Json.write(manifest));
        GimiPatternsTest.put(out,"logic/0.ini",guarded);
        ok(!ModelManifest.read(out).keys.get(0).selectable()&&ModelManifest.readForControls(out).keys.get(0).selectable(),
            "recover old guarded numeric choices without writing the package");
        GimiPatternsTest.put(out,"logic/0.ini",guarded.replace("condition = $press == 1","run = CommandListA"));
        ok(!ModelManifest.readForControls(out).keys.get(0).selectable(),"old command list stays step-only");
        // Switched-off scheme.
        File off=new File(src,"disabled");off.mkdirs();GimiPatternsTest.put(off,"Q.ini",text.replace("global $start = -100\n","global $start = -100\nglobal $only_q = 1\n"));
        GimiPatternsTest.put(off,"Q copy.ini",text);   // an exact copy of the enabled one: not a scheme
        GimiPatternsTest.put(src,"DISABLED old.ini",text.replace("global $look = 0\n","global $look = 0\nglobal $old = 1\n"));   // a switched-off file: a backup, not a scheme
        File q=new File(off,"Q.ini");List<String> schemes=ModLibrary.schemes(src);
        ok(schemes.equals(Arrays.asList("Citlali.ini","disabled/Q.ini"))&&Importer.scheme(src).equals("Citlali.ini"),"the switched-off scheme is offered, the loaded one stays in effect: "+schemes);
        ok(ModConfig.switchedOn(src,q).getCanonicalFile().equals(src.getCanonicalFile())&&ModConfig.switchedOn(src,new File(src,"DISABLED old.ini")).getCanonicalFile().equals(src.getCanonicalFile()),"a switched-off scheme is read from where it is switched on");
        File outQ=new File(base,"driven-q");ModelConverter.convert(src,null,outQ,10000107,new ModelConverter.Options().variants(true).rehearsal(native_).ini(q),DECODE,new StringBuilder());
        List<Object> files=Json.arr(Json.obj(Json.obj(Json.read(new File(outQ,"model.json"),4L<<20),"model").get("logic"),"logic").get("files"),"files",1,1);
        ok(Json.obj(files.get(0),"file").get("namespace").equals("Mods\\driven\\Q.ini")&&new String(Files.readAllBytes(new File(outQ,"logic/0.ini").toPath()),"UTF-8").contains("$only_q"),"the logic data is the chosen scheme only: "+files);
    }
    private static void animation(File base)throws Exception{
        String program="[Present]\nif $counter % $speed == 0\nif $frame < $last\n$frame = $frame + 1\nelse\n$frame = $first\nendif\nendif\npost $counter = $counter + 1\n";
        String text=GimiPatternsTest.ini("global $speed = 0.5\nglobal $counter = 0\nglobal $frame = 0\nglobal $first = 0\nglobal $last = 2\n",
            "if $frame == 1\nvb0 = ResourceNextPosition\nendif\n","","")+"[ResourceNextPosition]\nstride = 40\nfilename = Next.buf\n"+program;
        File src=GimiPatternsTest.mod(base,"animation",text),out=new File(base,"animation-out");byte[] next=Files.readAllBytes(new File(src,"CitlaliPosition.buf").toPath());ByteBuffer.wrap(next).order(ByteOrder.LITTLE_ENDIAN).putFloat(0,99);GimiPatternsTest.put(src,"Next.buf",next);
        GimiPatternsTest.put(src,"DISABLED old.ini",text);   // XXMI skips it, so the logic data must too
        StringBuilder log=new StringBuilder();ModelConverter.convert(src,null,out,10000107,new ModelConverter.Options().variants(true),DECODE,log);
        Map<String,Object> manifest=Json.obj(Json.read(new File(out,"model.json"),4L<<20),"model");List<Object> frames=Json.arr(Json.obj(manifest.get("animation"),"animation").get("frames"),"frames",3,3);
        // The logic core's data: the INI as XXMI names it, the draws replayed (skinning pass, then each part with its
        // first index), where each field is read, and per frame what each draw used.
        Map<String,Object> logic=Json.obj(manifest.get("logic"),"logic");Map<String,Object> file=Json.obj(Json.arr(logic.get("files"),"files",1,1).get(0),"file");
        ok("Mods\\animation\\Citlali.ini".equals(file.get("namespace"))&&"logic/0.ini".equals(file.get("file"))&&new String(Files.readAllBytes(new File(out,"logic/0.ini").toPath()),"UTF-8").equals(text),"the mod's INI is shipped as XXMI loads it: "+file);
        List<Object> passes=Json.arr(logic.get("passes"),"passes",3,3);ok("skin".equals(Json.obj(passes.get(0),"pass").get("name"))&&Json.obj(Json.obj(passes.get(0),"pass").get("bindings"),"b").equals(Json.of("vb0","11111111","vb1","22222222")),"the skinning pass: "+passes.get(0));
        Map<String,Object> body=Json.obj(passes.get(2),"pass");ok("CitlaliBody".equals(body.get("name"))&&((Number)Json.obj(body.get("call"),"call").get("first_index")).doubleValue()==3&&Json.obj(body.get("bindings"),"b").equals(Json.of("ib","44444444","vb1","33333333")),"a part draw: "+body);
        Map<String,Object> reads=Json.obj(Json.obj(logic.get("fields"),"fields").get("CitlaliHead"),"head");ok(reads.get("position").equals(Arrays.asList("skin","vb0"))&&reads.get("texcoord").equals(Arrays.asList("CitlaliHead","vb1")),"fields are read where GIMI binds them: "+reads);
        List<Object> records=Json.arr(logic.get("frames"),"frames",3,3);String head1=(String)Json.obj(Json.obj(records.get(1),"frame").get("draws"),"draws").get("CitlaliHead");
        String head="file:citlalihead.ib,type=buffer,format=dxgi_format_r32_uint",tex="file:citlalitexcoord.buf,type=buffer,stride=20",blend="file:citlaliblend.buf,type=buffer,stride=32";
        ok(head1.equals("kind=drawindexed;count=auto;start=0;base=0;ib="+head+";position=file:next.buf,stride=40;blend="+blend+";texcoord="+tex+";ps-t0=file:citlaliheaddiffuse.dds;ps-t1=-;ps-t2=-;|"),"frame 1 records its own position buffer: "+head1);
        ok(Json.obj(logic.get("resources"),"resources").get("resource\\mods\\animation\\citlali.ini\\citlaliheadib").equals(head)&&Integer.valueOf(2).equals(((Number)logic.get("signature")).intValue()),"resources by the core's key and identity: "+logic.get("resources"));
        ok(log.toString().contains("逻辑核心数据：1 个 INI、8 个资源、3 次绘制、3 帧"),"the conversion log names the logic data: "+log);
        if(nativeChecker!=null){Process check=new ProcessBuilder(nativeChecker,out.getAbsolutePath()).inheritIO().start();ok(check.waitFor()==0,"the native loader reads the logic data and its driver follows FrameLoop");}
        Files.delete(new File(src,"DISABLED old.ini").toPath());
        ok(ModelManifest.read(out).version==4&&ModelManifest.read(out).vars.isEmpty()&&log.toString().contains("完整转换"),"animation must not become a variant union");
        ok(log.toString().contains("动画骨骼要求：Part0 / Body，无骨骼名映射，按索引绑定至少 ")&&log.toString().contains("转换成功不代表已通过游戏骨骼匹配"),"conversion must disclose the indexed skeleton requirement before device playback");
        Map<String,Object> part=Json.obj(Json.arr(Json.obj(frames.get(1),"frame").get("parts"),"parts",1,64).get(0),"part");
        ok(Fixtures.number(part,"vertices")==6&&Fixtures.view(out,Json.obj(part.get("data"),"data").get("positions")).getFloat(0)==99,"frame-local geometry is preserved");
        ok(Boolean.TRUE.equals(Json.obj(manifest.get("animation"),"animation").get("stableWeights")),"the dynamic mode must have an explicit immutable-weight guarantee");
        // Rotating triangles changes first-use vertex order. A weight permutation must move all attributes and indices together.
        String permuted=text.replace("if $frame == 1\nvb0 = ResourceNextPosition\nendif\n", "if $frame == 1\nvb0 = ResourceNextPosition\nendif\n")
            .replace("ib = ResourceCitlaliHeadIB\n","if $frame == 1\nib = ResourceNextHead\nelse\nib = ResourceCitlaliHeadIB\nendif\n")
            .replace("ib = ResourceCitlaliBodyIB\n","if $frame == 1\nib = ResourceNextBody\nelse\nib = ResourceCitlaliBodyIB\nendif\n")
            +"[ResourceNextHead]\nformat = R32_UINT\nfilename = NextHead.ib\n[ResourceNextBody]\nformat = R32_UINT\nfilename = NextBody.ib\n";
        ByteBuffer skin=ByteBuffer.wrap(Files.readAllBytes(new File(src,"CitlaliBlend.buf").toPath())).order(ByteOrder.LITTLE_ENDIAN);for(int i=0;i<6;i++)skin.putInt(i*32+16,i%2);
        GimiPatternsTest.put(src,"CitlaliBlend.buf",skin.array());GimiPatternsTest.put(src,"NextHead.ib",ByteBuffer.allocate(12).order(ByteOrder.LITTLE_ENDIAN).putInt(1).putInt(2).putInt(0).array());
        GimiPatternsTest.put(src,"NextBody.ib",ByteBuffer.allocate(12).order(ByteOrder.LITTLE_ENDIAN).putInt(4).putInt(5).putInt(3).array());GimiPatternsTest.put(src,"Citlali.ini",permuted);
        File aligned=new File(base,"aligned-animation");ModelConverter.convert(src,null,aligned,10000107,new ModelConverter.Options().variants(true),DECODE,new StringBuilder());
        Map<String,Object> alignedManifest=Json.obj(Json.read(new File(aligned,"model.json"),4L<<20),"model");List<Object> alignedFrames=Json.arr(Json.obj(alignedManifest.get("animation"),"animation").get("frames"),"frames",3,3);
        byte[] initialWeights=Fixtures.data(aligned,0,"weights").array();Map<String,Object> alignedPart=Json.obj(Json.arr(Json.obj(alignedFrames.get(1),"frame").get("parts"),"parts",1,1).get(0),"part"),data=Json.obj(alignedPart.get("data"),"data");
        ByteBuffer weights=Fixtures.view(aligned,data.get("weights")),positions=Fixtures.view(aligned,data.get("positions")),indices=Fixtures.view(aligned,data.get("indices"));
        ok(Arrays.equals(initialWeights,weights.array())&&positions.getFloat(indices.getInt(0)*12)==1&&positions.getFloat(indices.getInt(4)*12)==2&&positions.getFloat(indices.getInt(8)*12)==99,"weight order must be fixed without changing the drawn triangles");
        String generation=ModelManifest.read(out).generation;GimiPatternsTest.put(src,"Citlali.ini",text.replace("post $counter = $counter + 1","post $counter = $counter + 1\n$frame = 0"));boolean rejected=false;
        try{ModelConverter.convert(src,null,out,10000107,new ModelConverter.Options().variants(true).replace(true),DECODE,new StringBuilder());}catch(IllegalArgumentException e){rejected=e.getMessage().contains("Present 动画程序");}
        ok(rejected&&generation.equals(ModelManifest.read(out).generation),"unsupported programs fail before replacing a working conversion");
        GimiPatternsTest.put(src,"Citlali.ini",text);File models=new File(base,"animation-models");models.mkdir();
        Importer.Result result=Importer.convert(src,10000107,models,new File(base,"no-skeleton"),DECODE,new StringBuilder());ok(result.summary.contains("模型动画：3 帧"),"the import dialog must explain full animation conversion");
        ModelConverter.Options direct=new ModelConverter.Options().variants(true);
        direct.resourceOnly=true;direct.indexedVulkan=true;
        File pc=new File(base,"pc-view");ok(pc.mkdir(),"create PC reference fixture");
        Map<String,Object> component=Json.of("ib","44444444","position_vb","11111111","blend_vb","22222222",
            "verifiedDirectMatrixView",Json.of("elements",2,"stride",64));
        Map<String,Object> database=Json.of("characters",Collections.singletonList(Json.of("name","Synthetic","avatar",0,
            "components",Collections.singletonList(component))));
        GimiPatternsTest.put(pc,"pc-hashes.json",Json.write(database));
        ModTargets.Index references=ModTargets.index(pc);
        direct.pcSkin=references.skin;direct.pcMatrixViews=references.pcMatrixViews;
        direct.review=new ModelConverter.BoneReview();
        direct.deviceBones=Collections.singletonMap("44444444",2);
        File authored=new File(base,"direct-animation");
        for(int i=0;i<6;i++){
            skin.putFloat(i*32,.5f).putFloat(i*32+4,1f).putInt(i*32+16,i%2).putInt(i*32+20,i%2==0?119:-1);
            skin.putInt(i*32+24,99999);
        }
        GimiPatternsTest.put(src,"CitlaliBlend.buf",skin.array());
        ModelConverter.convert(src,null,authored,0,direct,DECODE,new StringBuilder());
        ok(!direct.review.needsConfirmation(),"verified PC reads must not trigger lossy repair");
        Map<String,Object> directManifest=Fixtures.manifest(authored);
        for(Object frame:Json.arr(Json.obj(directManifest.get("animation"),"animation").get("frames"),"frames",3,3)){
            Map<String,Object> row=Json.obj(Json.arr(Json.obj(frame,"frame").get("parts"),"parts",1,1).get(0),"part");
            ok(Fixtures.number(row,"pcMatrixView")==2,"stock Blend lacks zero-read evidence");
            ok(Arrays.equals(skin.array(),Fixtures.view(authored,Json.obj(row.get("data"),"data").get("weights")).array()),
                "animation changed an authored index or normalized a non-unit blend");
        }
        if(nativeChecker!=null){
            Process check=new ProcessBuilder(nativeChecker,authored.getAbsolutePath()).inheritIO().start();
            ok(check.waitFor()==0,"native reader rejected raw animated Blend");
        }
        GimiPatternsTest.put(src,"Extra.ini","[ShaderOverrideOther]\nhash = 123456789abcdef0\nvs-t0 = ResourceMatrices\n");
        try{
            ModelConverter.convert(src,null,new File(base,"unknown-palette"),0,direct,DECODE,new StringBuilder());
            throw new AssertionError("assumed stock PC matrix access with a custom binding");
        }catch(IllegalArgumentException expected){ok(expected.getMessage().contains("额外绑定"),expected.toString());}
        Files.delete(new File(src,"Extra.ini").toPath());
        // Invalid animation weights fail both directly and through a source carrying the retired setting.
        File library=new File(base,"animation-library/10000107");library.mkdirs();Fixtures.skeleton(library,10000107,"Scene/Avatar_Girl_Catalyst_Citlali",new String[]{"Body"},new String[]{"BoneA","BoneB"},Collections.singletonMap("Body",Fixtures.target("Body",6,2,2)));
        for(int i=0;i<6;i++){skin.putFloat(i*32,1).putFloat(i*32+4,1).putInt(i*32+16,119).putInt(i*32+20,i%2);}GimiPatternsTest.put(src,"CitlaliBlend.buf",skin.array());
        byte[] originalBlend=skin.array().clone();
        rejected=false;try{ModelConverter.convert(src,library,out,10000107,new ModelConverter.Options().replace(true),DECODE,new StringBuilder());}
        catch(IllegalArgumentException e){rejected=e.getMessage().contains("骨骼索引越界")&&e.getMessage().contains("6 个顶点里 6 个引用骨骼库外的骨骼（编号 119..119，库内 0..1）");}
        ok(rejected&&generation.equals(ModelManifest.read(out).generation),"strict animated import retains the previous model");
        String installedGeneration=ModelManifest.read(result.model).generation;
        ModLibrary.setOverride(src,"animationbones","retain-valid");
        rejected=false;
        try{Importer.convert(src,10000107,models,library.getParentFile(),DECODE,new StringBuilder());}
        catch(IllegalArgumentException e){rejected=e.getMessage().contains("骨骼索引越界");}
        ok(rejected&&installedGeneration.equals(ModelManifest.read(result.model).generation),
            "retired setting cannot bypass validation or replace the previous model");
        ok(Arrays.equals(originalBlend,Files.readAllBytes(new File(src,"CitlaliBlend.buf").toPath())),"source blend data remains untouched");
        // Only a completed, explicitly accepted repair can replace an installed conversion.
        ModelConverter.Options checked=new ModelConverter.Options().replace(true).variants(true);
        try(ModelConverter.BoneReview review=new ModelConverter.BoneReview()){
            checked.review=review;
            ModelConverter.convert(src,library,out,10000107,checked,DECODE,new StringBuilder());
            ok(review.needsConfirmation()&&review.ignoredLinks()==18,"review all three animation frames once");
            ok(generation.equals(ModelManifest.read(out).generation),"published before confirmation");
        }
        ok(generation.equals(ModelManifest.read(out).generation),"cancel replaced the old installation");
        ok(base.listFiles(f->f.getName().startsWith(".bone-review-")).length==0,"cancel leaked its staging area");
        File shared=new File(base,"review-shared");ok(shared.mkdir(),"create Android reference fixture");
        GimiPatternsTest.put(shared,"device-hashes.json",Json.write(Json.of("meshes",Arrays.asList(
            Json.of("ib","44444444","bones",2),Json.of("ib","66666666","bones",2),Json.of("ib","66666666","bones",3)))));
        ok(ModTargets.index(shared).deviceBones.get("66666666")==0,"conflicting palettes cannot supply an upper bound");
        File reviewed=new File(base,"review-models");
        try(ModelConverter.BoneReview review=new ModelConverter.BoneReview()){
            Importer.Result candidate=Importer.convertAuto(src,reviewed,new File(shared,"skeletons"),DECODE,new StringBuilder(),false,review);
            ok(review.needsConfirmation()&&!candidate.model.exists(),"direct Vulkan import bypassed confirmation");
            review.accept();
            ok(!review.needsConfirmation()&&candidate.model.isDirectory(),"confirmed package not published");
            ByteBuffer repaired=Fixtures.data(candidate.model,0,"weights");
            for(int i=0;i<6;i++){
                int at=i*32;
                ok(repaired.getFloat(at)==0&&repaired.getInt(at+16)==0&&repaired.getFloat(at+4)==1&&repaired.getInt(at+20)==i%2,
                    "only affected vertices should be renormalized");
            }
        }
        ok(Arrays.equals(originalBlend,Files.readAllBytes(new File(src,"CitlaliBlend.buf").toPath())),"confirmed repair edited the source");
        try(ModelConverter.BoneReview review=new ModelConverter.BoneReview()){
            float[] valid={.5f,1f,0,0};int[] ids={0,1,900,900};
            review.repair(valid,ids,2,"test",0);
            ok(valid[0]==.5f&&valid[1]==1f&&review.ignoredLinks()==0,"valid non-unit blend or inactive slot changed");
            rejected=false;
            try{review.repair(new float[]{1,0,0,0},new int[]{99,0,0,0},2,"test",1);}
            catch(IllegalArgumentException e){rejected=e.getMessage().contains("没有可保留");}
            ok(rejected,"cannot invent an attachment for an entirely invalid vertex");
        }
    }
    // A texture-only face override (GIMI FaceHeadDiffuse) becomes a material and a texture swap onto the game's Face renderer.
    // One that changes with a value only the face section reads is left out and said so; two face files at once are refused.
    private static void face(File base)throws Exception{
        String face="[TextureOverrideCitlaliFaceHeadDiffuse]\nhash = 55555555\nps-t0 = ResourceCitlaliFaceHeadDiffuse\n[ResourceCitlaliFaceHeadDiffuse]\nfilename = CitlaliFaceHeadDiffuse.dds\n";
        String text=GimiPatternsTest.ini("global $look = 0\n","","","")+face;File src=GimiPatternsTest.mod(base,"face",text);GimiPatternsTest.put(src,"CitlaliFaceHeadDiffuse.dds",new byte[128]);
        File out=new File(base,"face-out");StringBuilder log=new StringBuilder();ModelConverter.convert(src,null,out,10000107,new ModelConverter.Options().variants(true),DECODE,log);
        Map<String,Object> manifest=Json.obj(Json.read(new File(out,"model.json"),4L<<20),"model");Map<String,Object> swap=Json.obj(Json.arr(manifest.get("textures"),"textures",1,1).get(0),"texture");
        ok("Face".equals(swap.get("renderer"))&&"FaceTexture".equals(swap.get("material"))&&log.toString().contains("脸部贴图：CitlaliFaceHeadDiffuse.dds -> 游戏的 Face 渲染器"),"the face texture becomes a texture swap: "+log);
        boolean material=false;for(Object raw:Json.arr(manifest.get("materials"),"materials",1,64)){Map<String,Object> m=Json.obj(raw,"material");material|="FaceTexture".equals(m.get("name"))&&m.get("main")!=null;}
        ok(material,"the swap's material carries the face texture");
        // XXMI's exporters write the face override as "this = Resource..." (Varka's VarkaFaceADiffuse): the same swap.
        String viaThis=GimiPatternsTest.ini("global $look = 0\n","","","")+"[TextureOverrideCitlaliFaceADiffuse]\nhash = 98ec9704\nthis = ResourceCitlaliFaceADiffuse\n[ResourceCitlaliFaceADiffuse]\nfilename = CitlaliFaceADiffuse.dds\n";
        GimiPatternsTest.put(src,"CitlaliFaceADiffuse.dds",new byte[128]);GimiPatternsTest.put(src,"Citlali.ini",viaThis);log=new StringBuilder();
        ModelConverter.convert(src,null,out,10000107,new ModelConverter.Options().variants(true).replace(true),DECODE,log);manifest=Json.obj(Json.read(new File(out,"model.json"),4L<<20),"model");
        ok(manifest.get("textures")!=null&&log.toString().contains("脸部贴图：CitlaliFaceADiffuse.dds -> 游戏的 Face 渲染器"),"a face override written as this = becomes the swap too: "+log);
        new File(src,"CitlaliFaceADiffuse.dds").delete();GimiPatternsTest.put(src,"Citlali.ini",text);
        String varying=GimiPatternsTest.ini("global $look = 0\n","","","")+"[TextureOverrideCitlaliFaceHeadDiffuse]\nhash = 55555555\nif $look == 0\nps-t0 = ResourceCitlaliFaceHeadDiffuse\nelse\nps-t0 = ResourceCitlaliFaceAlt\nendif\n"
            +"[ResourceCitlaliFaceHeadDiffuse]\nfilename = CitlaliFaceHeadDiffuse.dds\n[ResourceCitlaliFaceAlt]\nfilename = CitlaliFaceAlt.dds\n[KeyLook]\nkey = l\ntype = cycle\n$look = 0,1\n";
        GimiPatternsTest.put(src,"CitlaliFaceAlt.dds",new byte[128]);GimiPatternsTest.put(src,"Citlali.ini",varying);log=new StringBuilder();
        ModelConverter.convert(src,null,out,10000107,new ModelConverter.Options().variants(true).replace(true),DECODE,log);manifest=Json.obj(Json.read(new File(out,"model.json"),4L<<20),"model");
        ok(manifest.get("textures")==null&&log.toString().contains("脸部贴图随款式或动画帧变化，暂不导入"),"a face that changes with a value only it reads is left out: "+log);
        GimiPatternsTest.put(src,"Citlali.ini",text+"[TextureOverrideCitlaliFaceDiffuseTwo]\nhash = 66666666\nps-t0 = ResourceCitlaliFaceAlt\n[ResourceCitlaliFaceAlt]\nfilename = CitlaliFaceAlt.dds\n");boolean rejected=false;
        try{ModelConverter.convert(src,null,new File(base,"face-two"),10000107,new ModelConverter.Options().variants(true),DECODE,new StringBuilder());}catch(IllegalArgumentException e){rejected=e.getMessage().contains("脸部贴图有多个来源");}
        ok(rejected,"two face files in one assignment are refused");
        // A frame animation whose every frame binds the same face texture swaps it too (the Traveler mod's layout).
        String program="[Present]\nif $counter % $speed == 0\nif $frame < $last\n$frame = $frame + 1\nelse\n$frame = $first\nendif\nendif\npost $counter = $counter + 1\n";
        String animated=GimiPatternsTest.ini("global $speed = 0.5\nglobal $counter = 0\nglobal $frame = 0\nglobal $first = 0\nglobal $last = 2\n","if $frame == 1\nvb0 = ResourceNextPosition\nendif\n","","")
            +"[ResourceNextPosition]\nstride = 40\nfilename = Next.buf\n"+program+face;
        GimiPatternsTest.put(src,"Next.buf",Files.readAllBytes(new File(src,"CitlaliPosition.buf").toPath()));GimiPatternsTest.put(src,"Citlali.ini",animated);log=new StringBuilder();
        File frames=new File(base,"face-frames");ModelConverter.convert(src,null,frames,10000107,new ModelConverter.Options().variants(true),DECODE,log);manifest=Json.obj(Json.read(new File(frames,"model.json"),4L<<20),"model");
        ok(ModelManifest.read(frames).version==4&&Json.arr(manifest.get("textures"),"textures",1,1).size()==1&&log.toString().contains("脸部贴图：CitlaliFaceHeadDiffuse.dds"),"an animation keeps its face texture: "+log);
    }
    /** The logic data of an INI-only mod (no geometry is built): tests/fixtures/logic-signature. A part with two
     *  drawindexed whose ranges come from a variable, another INI with a [Resource] of the same name, a DISABLED INI. */
    @SuppressWarnings("unchecked")
    private static void logicSignature(File base)throws Exception{File src=new File("tests/fixtures/logic-signature").getCanonicalFile(),out=new File(base,"logic-signature");out.mkdirs();
        ModelConverter.Ini ini=new ModelConverter.Ini(src,new File(src,"Hero.ini"));ModelConverter.Animation an=ModelConverter.Animation.parse(ini);ok(an!=null,"the fixture is a Present loop");
        java.lang.reflect.Method logic=ModelConverter.class.getDeclaredMethod("logic",ModelConverter.Ini.class,File.class,ModelConverter.Animation.class,Map.class,File.class,StringBuilder.class);logic.setAccessible(true);
        StringBuilder log=new StringBuilder();Map<String,Object> data=(Map<String,Object>)logic.invoke(null,ini,src,an,new HashMap<String,String>(),out,log);ok(data!=null,"logic data: "+log);
        List<Object> files=Json.arr(data.get("files"),"files",2,2);ok(Json.obj(files.get(0),"f").get("namespace").equals("Mods\\logic-signature\\extra.ini")&&Json.obj(files.get(1),"f").get("namespace").equals("Mods\\logic-signature\\Hero.ini"),"both INIs, DISABLED skipped: "+files);
        Map<String,Object> res=Json.obj(data.get("resources"),"resources");String head="file:head.ib,type=buffer,format=dxgi_format_r32_uint",body="file:body.ib,type=buffer,format=dxgi_format_r32_uint";
        ok(head.equals(res.get("resource\\mods\\logic-signature\\hero.ini\\heroheadib"))&&"file:other.ib,type=buffer,format=dxgi_format_r32_uint".equals(res.get("resource\\mods\\logic-signature\\extra.ini\\heroheadib"))&&"file:textures/diffuse.dds".equals(res.get("resource\\mods\\logic-signature\\hero.ini\\herodiffuse"))&&res.size()==7,"one key per INI, same name kept apart: "+res);
        List<Object> frames=Json.arr(data.get("frames"),"frames",2,2);String common=";position=file:position.buf,type=buffer,stride=40;blend=file:blend.buf,type=buffer,stride=32;texcoord=file:texcoord.buf,type=buffer,stride=20;ps-t0=file:textures/diffuse.dds;ps-t1=-;ps-t2=-;|";
        String body0=(String)Json.obj(Json.obj(frames.get(0),"frame").get("draws"),"d").get("HeroBody"),body1=(String)Json.obj(Json.obj(frames.get(1),"frame").get("draws"),"d").get("HeroBody"),head0=(String)Json.obj(Json.obj(frames.get(0),"frame").get("draws"),"d").get("HeroHead");
        ok(body0.equals("kind=drawindexed;count=3;start=0;base=0;ib="+body+common+"kind=drawindexed;count=3;start=3;base=0;ib="+body+common),"two draws, ranges from $half, in command order: "+body0);
        ok(body1.equals("kind=drawindexed;count=6;start=0;base=0;ib="+body+common)&&head0.equals("kind=drawindexed;count=auto;start=0;base=0;ib="+head+common),"frame 1 and the auto draw: "+body1+" / "+head0);}
    // INI slips 3DMigoto lets through: an endif with no if is dropped, an if with no endif does nothing (the lines after
    // it always run), and drawindexed = auto under a hash with no mod IB draws the game's own geometry: not converted.
    static void tolerance(File base)throws Exception{
        File blocks=GimiPatternsTest.mod(base,"split-constants",
            "[Constants]\nglobal $x=2\n[Present]\n$x=4\n[Constants]\nglobal persist $lock=0\n"+
            "[Present]\n$x=3\n[Constants]\nglobal persist $lock=1\n[TextureOverrideConditional]\nhash=adaddead\nif $lock == 0\nhandling=skip\nendif\n");
        ModelConverter.Ini split=new ModelConverter.Ini(blocks);
        ok(split.vars.get("$lock")==0&&split.vars.get("$x")==2&&split.sections.get("present").lines.size()==2,
            "later constant blocks and first declarations must survive");
        String stream="[ResourceSaved]\ntype=Buffer\nstride=40\n[TextureOverrideSkin]\nhash=12567890\nResourceSaved=copy so0\n"+
            "[TextureOverridePart]\nhash=23456789\nib=ResourceBase\ndrawindexed=6,0,0\nvb0=ResourceSaved\nif $x == 1\ndrawindexed=3,0,0\nendif\n"+
            "[TextureOverrideNext]\nhash=34567890\ndrawindexed=9,0,0\n";
        File tail=GimiPatternsTest.mod(base,"stream-tail",stream);
        String packed=ModConfig.source(ModConfig.mainIni(tail));
        ok(packed.contains("6,0,0")&&!packed.contains("3,0,0")&&packed.contains("9,0,0"),"stream fallback leaked into neighboring draws");
        File unsafe=GimiPatternsTest.mod(base,"stream-effects",stream.replace("vb0=ResourceSaved","vb0=ResourceSaved\nrun=CustomShaderSideEffect"));
        ok(ModConfig.source(ModConfig.mainIni(unsafe)).contains("run=CustomShaderSideEffect"),
            "unverified stream fallback removed an independent effect");
        String linked="[ResourceOut]\ntype=Buffer\nstride=40\n"+
            "[ResourcePos]\ntype=Buffer\nstride=40\nfilename=CitlaliPosition.buf\n"+
            "[ResourceWeights]\ntype=Buffer\nstride=32\nfilename=CitlaliBlend.buf\n"+
            "[ResourceUV]\ntype=Buffer\nstride=20\nfilename=CitlaliTexcoord.buf\n"+
            "[TextureOverrideInput]\nhash=11111111\nvb0=ResourcePos\n"+
            "[TextureOverrideCompute]\nhash=22222222\nhandling=skip\nvb1=ResourceWeights\ndraw=6,0\nResourceOut=copy so0\n"+
            "[TextureOverrideAttribute]\nhash=33333333\nvb1=ResourceUV\n"+
            "[TextureOverrideSource]\nhash=44444444\nib=ResourceIndex\nif $form == 2\ndrawindexed=3,0,0\nendif\n"+
            "[TextureOverrideOther]\nhash=55555555\nvb0=ResourceOther\n$form=2\n"+
            "[TextureOverrideConsumer]\nhash=66666666\nib=ResourceOtherIndex\nps-t0=ResourceColor\nrun=CommandList\\global\\ORFix\\NNFix\n"+
            "drawindexed=6,0,0\nvb0=ResourceOut ; snapshot\nvb1=ResourceUV\nib=ResourceIndex\ndrawindexed=3,3,0\n";
        java.util.Map<String,String[]> mappings=new java.util.HashMap<>();
        mappings.put("44444444",new String[]{"11111111","22222222","33333333"});
        mappings.put("66666666",new String[]{"55555555","",""});
        File linkedIni=ModConfig.mainIni(GimiPatternsTest.mod(base,"linked-stream",linked));
        String replay=ModConfig.source(linkedIni,null,mappings);
        ok(replay.contains("if $form==2\nps-t0=resourcecolor")&&replay.indexOf("drawindexed=3,3,0")>0&&
           replay.indexOf("drawindexed=3,3,0")<replay.indexOf("[TextureOverrideOther]")&&!replay.contains("copy so0"),"lost linked SO material/geometry");
        GimiPatternsTest.put(linkedIni.getParentFile(),"CitlaliBlend.buf",new byte[32]);
        ok(!ModConfig.source(linkedIni,null,mappings).contains("3,3,0"),"truncated SO inputs accepted");
        File constants=GimiPatternsTest.mod(base,"no-default","[Constants]\nglobal $x=1\n[TextureOverrideImage]\nif $missing == 0\nhandling=skip\nendif\n");
        try{new ModelConverter.Ini(constants);throw new AssertionError("invented initial value");}
        catch(IllegalArgumentException expected){ok(expected.getMessage().contains("$missing"),"unknown variable lost its diagnostic");}


        String g="global $creditinfo = 0\nglobal $x = 0\n";
        String[][] cases={{"stray-endif",GimiPatternsTest.ini(g,"","endif\n",""),"if / endif 不成对"},
            {"missing-endif",GimiPatternsTest.ini(g,"","if $x == 1\nps-t1 = ResourceCitlaliBodyDiffuse\n",""),"缺 endif 的 if 不起作用"},
            {"orphan-auto",GimiPatternsTest.ini(g,"","","")+"\n[TextureOverrideCitlaliExtra]\nhash = 55555555\ndrawindexed = auto\n","hash 55555555 上的 drawindexed = auto 没有 MOD 自己的索引缓冲"}};
        for(String[] c:cases){File src=GimiPatternsTest.mod(base,"tol-"+c[0],c[1]);StringBuilder log=new StringBuilder();
            ModelConverter.convert(src,null,new File(base,"tol-"+c[0]+"-out"),10000107,new ModelConverter.Options().variants(true).mapping("CitlaliHead=body;CitlaliBody=body"),DECODE,log);
            ok(log.toString().contains(c[2]),c[0]+" converts and says so: "+log);}
        // An if with no endif: its lines run whatever $x is, as in 3DMigoto (the light map is bound).
        ModelConverter.Ini ini=new ModelConverter.Ini(new File(base,"tol-missing-endif"));
        ok(ini.active(ini.sections.get("textureoverridecitlalihead"),new HashMap<>(ini.vars)).contains("ps-t1 = ResourceCitlaliBodyDiffuse"),"the lines after an unterminated if always run");}
    // Textures given as texture replacements ("this ="): the head's by its section name (TextureOverride<part>Diffuse),
    // the body's by the PC database (texture hash -> IB 44444444, first index 3, diffuse). Without them: no texture.
    static void thisTextures(File base)throws Exception{
        String text=GimiPatternsTest.ini("global $creditinfo = 0\n","","","").replace("ps-t0 = ResourceCitlaliHeadDiffuse\n","").replace("ps-t0 = ResourceCitlaliBodyDiffuse\n","")
            +"\n[TextureOverrideCitlaliHeadDiffuse]\nhash = 77777777\nthis = ResourceCitlaliHeadDiffuse\n[TextureOverrideBodyTexA]\nhash = 99999999\nthis = ResourceCitlaliBodyDiffuse\n";
        File src=GimiPatternsTest.mod(base,"this-tex",text);GimiPatternsTest.put(src,"CitlaliHeadDiffuse.dds",new byte[]{11});GimiPatternsTest.put(src,"CitlaliBodyDiffuse.dds",new byte[]{22});
        Map<String,List<String[]>> pc=new HashMap<>();pc.put("99999999",Collections.singletonList(new String[]{"44444444","3","diffuse"}));
        File out=new File(base,"this-tex-out");StringBuilder log=new StringBuilder();
        ModelConverter.convert(src,null,out,10000107,new ModelConverter.Options().variants(true).mapping("CitlaliHead=body;CitlaliBody=body").pcTextures(pc),DECODE,log);
        List<Integer> mains=new ArrayList<>();for(Object raw:Fixtures.draws(out,0,new HashMap<>())){Map<String,Object> m=Fixtures.material(out,(String)Json.obj(raw,"draw").get("material"));mains.add(m.containsKey("main")?pixel(out,m,"main"):-1);}
        ok(mains.equals(Arrays.asList(11,22))&&log.toString().contains("贴图替换 [TextureOverrideCitlaliHeadDiffuse]（this =）→ CitlaliHead 的颜色贴图（依据段名）")
            &&log.toString().contains("贴图替换 [TextureOverrideBodyTexA]（this =）→ CitlaliBody 的颜色贴图（依据PC 数据库）"),"this = textures reach their parts: "+mains+" "+log);}
    private static String nativeChecker;   // tools/test_host.py passes build/host/core_test
    // The [Key] sections for the App's panel: every type with a key= or back= (the first type= counts, an unknown one is
    // activate, as 3DMigoto takes it); a section without a key, a commented-out type and a name 3DMigoto would not take are
    // left out. Presets as KeyOverrideCycle splits them: by position, blank or non-numeric cells left out; "special" with a
    // condition or a run at that position (the App then only steps).
    static void logicKeys(){
        String a="[KeyA]\r\nkey = 1\r\ntype = cycle\r\ntype = hold\r\n$x = 0,1\r\n[KeyB]\nback = 2\ntype = Toggle\n$x = 1\n[KeyHold]\nkey = 3\ntype = hold\n$x = 1\n"
            +"[KeyPlain]\nkey = 4\nkey = no_modifiers 4\n$x = 2\n[KeyNone]\ntype = cycle\n$x = 0,1\n[KeyNote]\nkey = 5\n;type = cycle\n[Key]\nkey = 6\ntype = cycle\n[TextureOverrideKey]\nkey = 7\ntype = cycle\n";
        List<Object> keys=ModelConverter.logicKeys(Arrays.asList(a,"[keyC]\nkey = 8\ntype = toggle\n"));
        List<Object> none=new ArrayList<>();Map<String,Object> empty=new LinkedHashMap<>();
        ok(keys.equals(Arrays.asList(
            Json.of("file",0,"section","KeyA","type","cycle","bind",Arrays.asList("1"),"presets",Arrays.asList(Json.of("values",Json.of("$x","0"),"special",false),Json.of("values",Json.of("$x","1"),"special",false))),
            Json.of("file",0,"section","KeyB","type","toggle","bind",none,"presets",Arrays.asList(Json.of("values",Json.of("$x","1"),"special",false))),
            Json.of("file",0,"section","KeyHold","type","hold","bind",Arrays.asList("3"),"presets",Arrays.asList(Json.of("values",Json.of("$x","1"),"special",false))),
            Json.of("file",0,"section","KeyPlain","type","activate","bind",Arrays.asList("4","no_modifiers 4"),"presets",Arrays.asList(Json.of("values",Json.of("$x","2"),"special",false))),
            Json.of("file",0,"section","KeyNote","type","activate","bind",Arrays.asList("5"),"presets",Arrays.asList(Json.of("values",empty,"special",false))),
            Json.of("file",1,"section","keyC","type","toggle","bind",Arrays.asList("8"),"presets",Arrays.asList(Json.of("values",empty,"special",false))))),"logic keys: "+keys);
        List<Object> back=ModelConverter.logicKeys(Arrays.asList("[KeySwap]\nkey = ]\nback = [\ntype = cycle\n$x = 0,1\n"));
        ok(back.size()==1&&Json.obj(back.get(0),"key").get("back").equals(true),"a cycle with back = is listed with back: "+back);
        String guarded="[KeyPalette]\nkey = J\ntype = cycle\ncondition = $active == 1\n$a = 0,1,2\n$b = 3,4,5\n";
        ok(Boolean.TRUE.equals(Json.obj(ModelConverter.logicKeys(Arrays.asList(guarded)).get(0),"key").get("guarded")),"single independent cycle guard");
        String controller="[KeyMode]\nkey = F6\ntype = cycle\ncondition = $active\n$gate = 0,1\n$hint = 0\n";
        String dependent=guarded.replace("$active == 1","$active && $gate == 0");
        List<Object> controls=ModelConverter.logicKeys(Arrays.asList(dependent+controller));
        ok(Boolean.TRUE.equals(Json.obj(controls.get(1),"mode").get("controlsGuards"))
            &&Boolean.TRUE.equals(Json.obj(controls.get(1),"mode").get("guarded"))
            &&Boolean.TRUE.equals(Json.obj(controls.get(0),"dependent").get("guarded")),"condition controller and direct choices");
        ok(!Json.obj(ModelConverter.logicKeys(Arrays.asList(controller,dependent)).get(0),"mode").containsKey("controlsGuards"),
            "unrelated private keys are independent");
        for(String unsafe:Arrays.asList(guarded+"run = CommandListA\n",guarded.replace("$active","$a"),guarded.replace("== 1","== 1, $ready")))
            ok(!Json.obj(ModelConverter.logicKeys(Arrays.asList(unsafe)).get(0),"key").containsKey("guarded"),"complex cycles must step");
        List<Object> special=ModelConverter.logicKeys(Arrays.asList("[KeyLook]\nkey = 1\ntype = cycle\n$a = 0,1,,2\n$b = 1,x,1\ncondition = ,,$on == 1\nrun = ,CommandListB\n[KeyExpr]\nkey = 2\n$a = $b + 1\n"));
        ok(special.equals(Arrays.asList(
            Json.of("file",0,"section","KeyLook","type","cycle","bind",Arrays.asList("1"),"presets",Arrays.asList(
                Json.of("values",Json.of("$a","0","$b","1"),"special",false),Json.of("values",Json.of("$a","1"),"special",true),
                Json.of("values",Json.of("$b","1"),"special",true),Json.of("values",Json.of("$a","2","$b","1"),"special",true))),
            Json.of("file",0,"section","KeyExpr","type","activate","bind",Arrays.asList("2"),"presets",Arrays.asList(Json.of("values",empty,"special",true))))),"cycle presets by position, special ones: "+special);
    }
    private static void avatarColorSpace(File base)throws Exception{
        File mod=new File(base,"avatar-color"),out=new File(base,"avatar-color-out");ok(mod.mkdir(),"avatar fixture directory");
        File ini=new File(mod,"Avatar.ini");
        String config="[ShaderOverrideAvatar]\nhash = 683a3517523f9dee\nps-t0 = ResourceAvatar\n[ResourceAvatar]\nfilename = Avatar.png\n";
        ByteBuffer png=ByteBuffer.allocate(8+13+12).putLong(0x89504e470d0a1a0aL);
        for(int i=0;i<3;i++){
            png.position(8);
            if(i!=0)png.putInt(1).putInt(0x73524742).put((byte)0).putInt(0); // sRGB
            png.putInt(0).putInt(0x49444154).putInt(0); // the test decoder supplies pixels
            Files.write(new File(mod,"Avatar.png").toPath(),Arrays.copyOf(png.array(),png.position()));
            GimiPatternsTest.put(mod,ini.getName(),config+(i==2?"override_color_space = Linear\n":""));
            LoadingImages.Profile.install(mod,ini,out,DECODE,new StringBuilder());
            Map<String,Object> doc=Json.obj(Json.read(new File(out,"profile.json"),1L<<20),"profile");
            ok(Json.obj(doc.get("avatar"),"avatar").get("linear").equals(i!=1),"avatar color space follows metadata and explicit override");
        }
    }
    private static void instancedGeometry(File base)throws Exception{
        String source=GimiPatternsTest.ini("","","","").replace("drawindexed = auto\n","");
        source=source.replace("ib = ResourceCitlaliHeadIB\n","draw = from_caller\nib = ResourceCitlaliHeadIB\ndrawindexedinstanced = 3, 2, 0, 3, 7\n");
        source=source.replace("ib = ResourceCitlaliBodyIB\n","ib = ResourceCitlaliBodyIB\ndrawindexedinstanced = 3, 1, 0, -3, 9\n");
        File mod=GimiPatternsTest.mod(base,"instanced-source",source);
        for(boolean useCore:new boolean[]{false,true}){
            if(useCore&&nativeChecker==null)continue;
            ModelConverter.Options options=new ModelConverter.Options().fallback("Body");
            if(useCore)options.core(req->runNative("--draws",req,base));
            File out=new File(base,"instanced-"+useCore);
            StringBuilder log=new StringBuilder();
            ModelConverter.convert(mod,null,out,10000107,options,DECODE,log);
            if(useCore)ok(log.toString().contains("3dm 后端：由逻辑核心"),"retain the replay without converting it to packed index geometry: "+log);
            ByteBuffer position=Fixtures.data(out,0,"positions");
            for(int i=0;i<6;i++)ok(position.getFloat(i*12)==(i+3)%6,"each index is rebased before compacting vertices: "+i);
            Map<String,Object> manifest=Fixtures.manifest(out);
            String logic=String.valueOf(manifest.get("logic"));
            ok(logic.contains("count=3;start=0;base=3;")&&logic.contains("count=3;start=0;base=-3;"),"packed draw signatures include the index base");
        }
    }
    private static void independentTransparency(File base)throws Exception{
        if(nativeChecker==null)return;
        File shared=new File(base,"transparent-shared"),library=new File(shared,BundledLibraries.DIR);
        ok(library.mkdirs(),"create bundled TexFx fixture");
        String projection="namespace = TexFx\n[Constants]\nglobal $alpha\nglobal $_1\nglobal $_2\nglobal $_3\nglobal $back_render\n"
            +"global $back_render_supercide\nglobal $outline_mode_supercide\n[CommandListSetIV]\nw69 = $alpha\n"
            +"[CommandListSetFlags]\n[CommandListSetInstanceValues]\n[CommandListClearIV]\n[CommandListClearInstanceValues]\n"
            +"[CommandListFO.E]\n[CommandListFO.Enable]\n[CommandListForceOutline.Enable]\n[CommandListFO.D]\n[CommandListFO.Disable]\n"
            +"[CommandListForceOutline.Disable]\n[ShaderRegexDiffuseTransparency]\n[ShaderRegexOutlineTransparency]\n"
            +"[CommandListT.1]\nrun = CommandListTransparecny_new\n[CommandListDrawIndexedAutoOrArgs]\nif $_1\n"
            +"drawindexedinstanced = $_1, INSTANCE_COUNT, $_2, $_3, FIRST_INSTANCE\nelse\ndrawindexedinstanced = auto\nendif\n";
        GimiPatternsTest.put(library,"source-0.ini",projection);
        GimiPatternsTest.put(library,TextureMod.FILE,Json.write(Json.of("gpuIncludes",Collections.singletonList(
            Json.of("file","source-0.ini","path","Libraries\\TexFx\\Fixture.ini")))));
        String source=GimiPatternsTest.ini("global persist $layer = 0\n","","drawindexed = 3,0,0\n","")
            .replace("drawindexed = auto\n","")
            .replace("ps-t0 = ResourceCitlaliBodyDiffuse\n","ib = ResourceExtraIB\nps-t69 = ResourceOpacity\nif $layer == 0\n"
                +"ps-t0 = ResourceLayerDiffuse\n$\\TexFx\\_1 = 3\n$\\TexFx\\_2 = 3\n$\\TexFx\\_3 = -1\nelse\n"
                +"ps-t0 = ResourceOtherDiffuse\nib = ResourceCitlaliBodyIB\n$\\TexFx\\_1 = 0\nendif\nrun = CommandList\\TexFx\\T.1\n"
                +"ib = ResourceCitlaliBodyIB\nps-t0 = ResourceCitlaliBodyDiffuse\nps-t69 = null\n")
            +"\n[KeyLayer]\nkey = 6\ntype = cycle\n$layer = 0,1\n[ResourceExtraIB]\ntype = Buffer\nformat = DXGI_FORMAT_R16_UINT\nfilename = Extra.ib\n"
            +"[ResourceOpacity]\nfilename = Opacity.dds\n[ResourceLayerDiffuse]\nfilename = LayerDiffuse.dds\n"
            +"[ResourceOtherDiffuse]\nfilename = OtherDiffuse.dds\n";
        File src=GimiPatternsTest.mod(base,"transparent-mod",source),out=new File(base,"transparent-model");
        ByteBuffer indices=ByteBuffer.allocate(12).order(ByteOrder.LITTLE_ENDIAN);
        for(int index:new int[]{0,2,4,5,3,1})indices.putShort((short)index);
        GimiPatternsTest.put(src,"Extra.ib",indices.array());
        GimiPatternsTest.put(src,"Opacity.dds",new byte[]{63});
        GimiPatternsTest.put(src,"LayerDiffuse.dds",new byte[]{11});
        GimiPatternsTest.put(src,"OtherDiffuse.dds",new byte[]{22});
        ModelConverter.Options options=new ModelConverter.Options().mapping("CitlaliHead=Body;CitlaliBody=Body").variants(true);
        options.indexedVulkan=true;options.shaderLibraryRoot=shared;options.transparencyCore=r->runNative("--draws",r,base);
        StringBuilder log=new StringBuilder();ModelConverter.convert(src,null,out,10000107,options,DECODE,log);
        Map<String,Object> part=Fixtures.part(out,0),layers=Json.obj(part.get("transparency"),log.toString());
        ok(Fixtures.number(part,"indices")==6&&Fixtures.draws(out,0,Fixtures.set("$layer",1)).size()==2,"base model should contain only regular draws");
        List<Object> rows=Json.arr(layers.get("draws"),"transparent draws",2,2);
        Map<String,Object> explicit=Json.obj(rows.get(0),"explicit"),automatic=Json.obj(rows.get(1),"auto");
        ok(((String)explicit.get("key")).contains("count=3;start=3;base=-1;")&&((String)automatic.get("key")).contains("count=auto;start=0;base=0;"),"layer arguments must come from public INI execution");
        ok(Boolean.TRUE.equals(explicit.get("extra"))&&Boolean.FALSE.equals(automatic.get("extra"))&&Fixtures.number(layers,"indices")==3,
           "reuse the regular index range when only the material differs");
        ok(pixel(out,Fixtures.material(out,(String)explicit.get("material")),"main")==11&&
           pixel(out,Fixtures.material(out,(String)automatic.get("material")),"main")==22,"texture changed before T, then restored");
        Map<String,Object> extra=Json.obj(layers.get("data"),"geometry");
        ByteBuffer packedIndices=Fixtures.view(out,extra.get("indices")),positions=Fixtures.view(out,extra.get("positions"));
        for(int i=0;i<3;i++)ok(positions.getFloat(packedIndices.getInt(i*4)*12)==4-i*2,"signed base and layer index buffer "+i);
        ok(new ProcessBuilder(nativeChecker,out.getAbsolutePath()).inheritIO().start().waitFor()==0,"native loader rebases layer geometry after the regular streams");

        String mixed=source.replace("ps-t69 = null\ndrawindexed = 3,0,0\n","ps-t69 = null\n")
            .replace("match_first_index = 3\n","match_first_index = 3\nmatch_index_count = 9\n");
        ok(!mixed.equals(source),"construct a part that draws only through T");
        for(boolean layerOnly:new boolean[]{false,true}){
            String text=layerOnly?mixed.replace("drawindexed = 3,0,0\n",""):mixed;
            GimiPatternsTest.put(src,"Citlali.ini",text);
            File model=new File(base,layerOnly?"only-transparent-layer":"mixed-transparent-layer");
            StringBuilder conversion=new StringBuilder();
            ModelConverter.convert(src,null,model,10000107,options,DECODE,conversion);
            Map<String,Object> modelPart=Fixtures.part(model,0),manifest=Fixtures.manifest(model);
            List<Object> sourceRules=Json.arr(modelPart.get("sourceDraws"),"legacy/transparent routes",layerOnly?1:2,layerOnly?1:2);
            Map<String,Object> sourceRule=Json.obj(sourceRules.get(sourceRules.size()-1),"transparent caller");
            ok(Fixtures.number(sourceRule,"first")==3&&Fixtures.number(sourceRule,"count")==9&&
               Boolean.TRUE.equals(sourceRule.get("texFxOnly")),"T has its own exact game draw range");
            Map<String,Object> transparent=Json.obj(modelPart.get("transparency"),conversion.toString());
            for(Object raw:Json.arr(transparent.get("draws"),"two transparent variants",2,2)){
                Map<String,Object> row=Json.obj(raw,"layer");
                ok(row.get("sourceSlot").equals(sourceRule.get("slot"))&&Boolean.valueOf(!layerOnly).equals(row.get("extra")),
                   "layer uses its own matched slot and valid geometry storage");
            }
            Map<String,Object> bodyDraw=Json.obj(Json.arr(modelPart.get("draws"),"base draws",1,1).get(0),"base draw");
            ok(Fixtures.number(bodyDraw,"count")== (layerOnly?0:3),
               "independent layers never turn into ordinary draws");
            ok(Boolean.TRUE.equals(modelPart.get("vulkanOnly"))==layerOnly&&ModelManifest.read(model).version==5,
               "Vulkan-only groups are excluded from legacy model rendering");
            ok(String.valueOf(manifest.get("logic")).contains("CitlaliBody=hidden")&&
               String.valueOf(manifest.get("logic")).contains("index_count=9"),
               "original INI execution can reach the additional pass with its exact match_index_count");
            ok(new ProcessBuilder(nativeChecker,model.getAbsolutePath()).inheritIO().start().waitFor()==0,"native standalone layer model");
        }
        String present="[Present]\nif $counter % $speed == 0\nif $frame < $last\n$frame = $frame + 1\nelse\n$frame = $first\nendif\nendif\npost $counter = $counter + 1\n";
        String animated=source.replace("global persist $layer = 0\n",
                "global $speed = 0.5\nglobal $counter = 0\nglobal $frame = 0\nglobal $first = 0\nglobal $last = 2\n")
            .replace("[KeyLayer]\nkey = 6\ntype = cycle\n$layer = 0,1\n","")
            .replace("if $layer == 0","if $frame == 0")
            .replace("ps-t0 = ResourceOtherDiffuse\n", "ps-t0 = ResourceOtherDiffuse\nps-t69 = ResourceAlternateOpacity\n")
            +"\n[ResourceAlternateOpacity]\nfilename = AlternateOpacity.dds\n"+present;
        GimiPatternsTest.put(src,"Citlali.ini",animated);
        GimiPatternsTest.put(src,"AlternateOpacity.dds",new byte[]{127});
        File loop=new File(base,"animated-texfx");
        ModelConverter.convert(src,null,loop,10000107,options,DECODE,new StringBuilder());
        Map<String,Object> animationModel=Fixtures.manifest(loop);
        ok(ModelManifest.read(loop).version==6,"TexFx animations store explicit frame states");
        List<Object> animationFrames=Json.arr(Json.obj(animationModel.get("animation"),"animation").get("frames"),"frames",3,3);
        for(int fi=0;fi<animationFrames.size();fi++){
            Map<String,Object> frame=Json.obj(animationFrames.get(fi),"frame");
            ok(Fixtures.number(Json.obj(frame.get("state"),"frame state"),"$frame")==fi,"frame state comes from the converter");
            String mask=(String)Json.arr(frame.get("texFxTextures"),"frame mask",1,1).get(0);
            ok(mask.endsWith(fi==0?"\\opacity":"\\alternateopacity"),"effects were captured from the selected frame");
            Map<String,Object> p=Json.obj(Json.arr(frame.get("parts"),"parts",1,1).get(0),"part");
            Map<String,Object> t=Json.obj(p.get("transparency"),"frame layer");
            Map<String,Object> layer=Json.obj(Json.arr(t.get("draws"),"layer draw",1,1).get(0),"layer draw");
            String key=(String)layer.get("key");
            ok(key.contains(fi==0?"count=3;start=3;base=-1;":"count=auto;start=0;base=0;")&&
               Boolean.valueOf(fi==0).equals(layer.get("extra")),"the frame's layer range uses its own geometry");
        }
        ok(new ProcessBuilder(nativeChecker,loop.getAbsolutePath()).inheritIO().start().waitFor()==0,"native animated TexFx model");

        String component=GimiPatternsTest.ini(
            "global $speed = 0.5\nglobal $counter = 0\nglobal $frame = 0\nglobal $first = 0\nglobal $last = 2\n",
            "","","").replace("drawindexed = auto\n","")
            .replace("ps-t0 = ResourceCitlaliHeadDiffuse\n","ps-t0 = ResourceCitlaliHeadDiffuse\ndrawindexed = 3,0,0\n")
            .replace("ps-t0 = ResourceCitlaliBodyDiffuse\n","ps-t0 = ResourceCitlaliBodyDiffuse\n"
                +"if $frame == 1\nps-t69 = ResourceAlternateOpacity\nelse\nps-t69 = ResourceOpacity\nendif\n"
                +"$\\TexFx\\_1 = 3\n$\\TexFx\\_2 = 0\n$\\TexFx\\_3 = 0\nrun = CommandList\\TexFx\\Component.1\n")
            +"\n[ResourceOpacity]\nfilename = Opacity.dds\n[ResourceAlternateOpacity]\nfilename = AlternateOpacity.dds\n"+present;
        GimiPatternsTest.put(src,"Citlali.ini",component);
        File componentLoop=new File(base,"animated-component");
        log.setLength(0);
        ModelConverter.convert(src,null,componentLoop,10000107,options,DECODE,log);
        Map<String,Object> result=Fixtures.manifest(componentLoop);
        ok(ModelManifest.read(componentLoop).version==6&&result.containsKey("shaderTextures")&&result.containsKey("logic"),
           "Component uses a real draw replay with the default converter: "+log);
        ok(new ProcessBuilder(nativeChecker,componentLoop.getAbsolutePath()).inheritIO().start().waitFor()==0,"native animated Component model");
    }
    private static void modelTextBuffers(File base)throws Exception {
        File source=new File(base,"text-source"),output=new File(base,"text-output");
        ok(source.mkdir()&&output.mkdir(),"create text fixture");
        byte[] text="Shared text\r\nSecond line".getBytes(StandardCharsets.UTF_8);
        File ini=new File(source,"Example.ini");
        GimiPatternsTest.put(source,"guide.md",text);
        Map<String,Object> logic=new LinkedHashMap<>();
        TextureIni.writeModelStages(source,null,null,Collections.singletonList(ini),
            Collections.singletonList("[ResourceGuide]\ntype = Buffer\nformat = R8_UINT\nfilename = guide.md\n"),
            Collections.singletonList("mymod"),output,logic,new StringBuilder());
        Map<String,Object> buffer=Json.obj(Json.arr(logic.get("gpuBuffers"),"gpuBuffers",1,1).get(0),"buffer");
        ok(buffer.get("resource").equals("resource\\mymod\\guide"),"text buffer's original namespace");
        ok(Arrays.equals(text,Files.readAllBytes(new File(output,(String)buffer.get("file")).toPath())),"text buffer bytes");
        byte[] words={3,0,0,0,1,0,0,0,0,0,0,0,0,0,0,0};
        GimiPatternsTest.put(source,"args.bin",words);
        Map<String,Object> indirect=TextureIni.indirectArguments(source,Collections.singletonList(ini),
            Collections.singletonList("[ResourceArgs]\ntype = Buffer\nfilename = args.bin\n[Present]\ndrawinstancedindirect = ResourceArgs, 0\n"),
            Collections.singletonList("mymod"));
        ok("03000000010000000000000000000000".equals(indirect.get("resource\\mymod\\args")),"packed indirect argument byte order");
    }
    private static void dependencyBuffers(File base)throws Exception{
        File root=new File(base,"references"),out=new File(base,"ref-output");
        ok(root.mkdir()&&out.mkdir(),"create dependencies");
        GimiPatternsTest.put(root,"seed.bin",new byte[70560]);
        GimiPatternsTest.put(root,"unused.bin",new byte[24]);
        String entry="[Present]\nif $active\nrun = CommandList\\shared\\Choose\nendif\n";
        StringBuilder refs=new StringBuilder("[CommandListChoose]\nrun = CustomShaderEdit\n[CustomShaderEdit]\n");
        StringBuilder resources=new StringBuilder();
        for(int k=0;k<132;k++){
            refs.append("if $n == ").append(k).append("\ncs-t0 = copy ResourceA").append(k).append("\nendif\n");
            resources.append("[ResourceA").append(k).append("]\ntype = ")
                    .append(k%2==0?"RWBuffer":"RWStructuredBuffer").append("\nstride = 40\nfilename = seed.bin\n");
        }
        resources.append("[ResourceDead]\ntype = RWBuffer\nfilename = unused.bin\n");
        Map<String,Object> doc=new LinkedHashMap<>();
        TextureIni.writeModelStages(root,null,null,Arrays.asList(new File(root,"entry.ini"),new File(root,"common.ini")),
            Arrays.asList(entry,refs.toString()+resources),Arrays.asList("caller","shared"),out,doc,new StringBuilder());
        List<Object> rows=Json.arr(doc.get("gpuBuffers"),"aliased file buffers",132,132);
        for(Object row:rows)ok("buffers/0.bin".equals(Json.obj(row,"row").get("file")),"physical sharing");
        ok(new File(out,"buffers").list().length==1,"unique file count");
        // A sibling model owns its converted VB, but a CommandList invoked on
        // that same hash and a standalone INI still need their file bindings.
        File mesh=new File(root,"mesh.ini"),other=new File(root,"extra.ini"),out2=new File(base,"ref-streams");
        ok(out2.mkdir(),"create streams");
        String main="[TextureOverrideMesh]\nhash = aabbccdd\nvb0 = ResourcePacked\nrun = CommandListMore\n"
            +"[CommandListMore]\ncs-t0 = ResourceLive\n[ResourcePacked]\nfilename = unused.bin\n"
            +"[ResourceLive]\nfilename = seed.bin\ntype = Buffer\n";
        String extra="[TextureOverrideMore]\nhash = 11223344\nvb0 = ResourceFile\n[ResourceFile]\nfilename = unused.bin\n";
        Map<String,Object> streams=new LinkedHashMap<>();
        TextureIni.writeModelStages(root,null,null,Arrays.asList(mesh,other),Arrays.asList(main,extra),Arrays.asList("mesh","independent"),
            out2,streams,new StringBuilder(),Collections.singleton(mesh.getCanonicalFile()));
        List<Object> files=Json.arr(streams.get("gpuBuffers"),"live buffers",2,2);
        Set<Object> names=new HashSet<>();
        for(Object row:files)names.add(Json.obj(row,"live").get("resource"));
        ok(names.contains("resource\\mesh\\live")&&names.contains("resource\\independent\\file"),"independent stream ownership");
        String nested=main.replace("vb0 = ResourcePacked","run = CommandListNested")
            +"[CommandListNested]\nrun = CommandListFrame\n[CommandListFrame]\nib = ResourcePacked\n";
        for(boolean shared:new boolean[]{false,true}){
            File target=new File(base,"nested-"+shared);ok(target.mkdir(),"create nested dependency test");
            String source=nested+(shared?"[Present]\nrun = CommandListNested\n":"");
            Map<String,Object> model=Json.of("passes",Collections.singletonList(Json.of("bindings",Json.of("ib","aabbccdd"))));
            TextureIni.writeModelStages(root,null,null,Collections.singletonList(mesh),Collections.singletonList(source),
                Collections.singletonList("mesh"),target,model,new StringBuilder());
            List<Object> buffers=Json.arr(model.get("gpuBuffers"),"nested buffers",1,2);
            ok(buffers.size()==(shared?2:1),"only independent callers require the separate index stream");
            ok(buffers.stream().anyMatch(row->"resource\\mesh\\live".equals(((Map<?,?>)row).get("resource"))),
                "nested command lost its compute input");
        }
        List<String> issues=new ArrayList<>();
        String bad="[Texturerr = command\nureOverrideBad]\nhash = 12345678\n[Present]\n[Present]\n[Constants]\n[Constants]\n[ResourceNext]\n[ResourceNext]\n";
        TextureIni.diagnose(new File(root,"broken.ini"),bad,issues);
        ok(issues.size()==4&&issues.get(0).contains("broken.ini:1")&&issues.get(2).contains(":3")
            &&issues.get(3).contains(":9"),"line diagnostics and recovery "+issues);
    }
    static void computeOrder(){
        ModelConverter.Group g=new ModelConverter.Group(null,"compute");
        g.vertices.count=5;g.vertices.chunks.add(new byte[ModelConverter.PackedVertices.STRIDE*ModelConverter.PackedVertices.CHUNK]);
        g.compact.put("a",new int[]{2,4,1});g.compact.put("b",new int[]{5,3});
        for(int i=0;i<5;i++){
            Arrays.fill(g.vertices.chunk(i),g.vertices.offset(i),g.vertices.offset(i)+ModelConverter.PackedVertices.STRIDE,(byte)i);
            g.indices.add(i);
        }
        ModelConverter.sourceOrder(g);
        int[] order={2,0,4,1,3};
        for(int i=0;i<5;i++){
            ok(g.indices.data[i]==order[i],"remapped IB");
            for(int j=0;j<ModelConverter.PackedVertices.STRIDE;j++)
                ok(g.vertices.chunk(order[i])[g.vertices.offset(order[i])+j]==i,"all attributes follow Compute IDs");
        }
    }
    public static void main(String[] args)throws Exception{
        computeOrder();
        nativeChecker=args.length>0?args[0]:null;File base=Files.createTempDirectory("gibox-compatibility-").toFile();
        try{geometryRouting(base);legacyAuxiliarySlots(base);slotRouting(base);localFilters(base);mixedVertexLayouts(base);logicKeys();legacy(base);largeOutfits(base);materialSnapshots(base);modelTextBuffers(base);dependencyBuffers(base);hohe(base);animation(base);rehearsedAnimation(base);drivenOutfits(base);runtimeGeometry(base);geometryReferences(base);liveProviderSlots(base);nestedRuntimeDraws(base);conditionalMaterialDraws(base);staticBackend(base);logicSignature(base);face(base);tolerance(base);thisTextures(base);avatarColorSpace(base);instancedGeometry(base);independentTransparency(base);System.out.println("Compatibility: PASS (texture replacements (this =) by PC hash and section name, unpaired if / endif, duplicate sections and auto draws on game geometry as 3DMigoto takes them, 3dm backend for static, outfit and animated models, logic core data for animations and outfits, rehearsed Present programs, driven outfits, switched-off schemes, App keys (every type, presets by position, special presets, back), face texture swap, layout precedence, variants, R16, main INI, duplicates, PC filename casing, TexFx ranges and independent layers, ambiguity, INI schemes, avatar color space, packed text buffers)");}
        finally{ModelConverter.remove(base);}
    }
}
