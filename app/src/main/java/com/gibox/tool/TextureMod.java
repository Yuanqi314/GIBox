package com.gibox.tool;

import java.io.File;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.*;
import java.util.concurrent.atomic.AtomicLong;

/**
 * A texture-only mod as a GIBox model folder (0.7.52): models/<name>/texture.json and textures/<n>.rgba, no mesh and
 * no skeleton. The game side (runtime.cpp, texture_diag.hpp) finds the slots with the rules in texture.json "diag" (the
 * same document TextureDiag writes) and puts the textures there with the strategy chosen in the App (control.json
 * "textureMods"): only diagnose, write the game's material, or a copy of it. A rule it cannot place waits for a mapping;
 * the import itself does not fail for that.
 *
 * Vulkan can also use the DDS block data or the RGBA mip chain prepared by the importer.
 * The base RGBA file stays readable by the Unity path and older apps.
 */
final class TextureMod {
    private TextureMod() {}
    static final String FILE = "texture.json";
    static final int VERSION = 3;
    static final int MAX_SIDE = 1024;
    private static void check(boolean ok, String message) { if (!ok) throw new IllegalArgumentException(message); }
    private static final AtomicLong generation = new AtomicLong();

    static boolean is(File dir) { return new File(dir, FILE).isFile() && !new File(dir, "model.json").isFile(); }
    static boolean hasGeometry(File dir) { return new File(dir, "buffers/0.bin").isFile(); }

    static File upgrade(Importer.Mod mod,File output,ModelConverter.TextureDecoder decoder,StringBuilder log) throws Exception {
        ModelManifest old=ModelManifest.readTextureMod(mod.model);
        if(old.version==VERSION)return null;
        check(mod.source!=null,"缺少原始 MOD 文件");
        String signature=ModLibrary.signature(mod.source);
        File built;
        if(GliderMod.ini(mod.source)!=null)built=GliderMod.install(mod.source,output,decoder,log).model;
        else{
            File entry=ModLibrary.mainIni(mod.source),src=ModConfig.switchedOn(mod.source,entry);
            ModelConverter.Ini ini=new ModelConverter.Ini(src,entry);
            check(ModelConverter.textureOnly(ini)||ModelConverter.independentGeometry(ini)||ModelConverter.standaloneShader(ini),
                "原始配置已变更，需手动重新转换");
            ModelConverter.Options options=new ModelConverter.Options().source(mod.source.getAbsolutePath(),signature);
            options.allTextureInis=true;
            options.sharedIni=ModConfig.activeInis(mod.source).size()>1;
            built=install(src,ini,old.character(),output,options,decoder,log);
        }
        check(ModelManifest.readTextureMod(built).character()==old.character()
            && sourceTextures(built).containsAll(sourceTextures(mod.model)),"升级结果缺少旧包的贴图或目标已变更，需手动重新转换");
        check(signature.equals(ModLibrary.signature(mod.source)),"升级期间原始 MOD 已变更，需手动重新转换");
        return built;
    }

    private static Set<String> sourceTextures(File dir) throws Exception {
        Map<String,Object> doc=Json.obj(Json.read(new File(dir,FILE),16L<<20),FILE);
        Set<String> paths=new HashSet<>();
        for(Object item:Json.arr(doc.get("textures"),"textures",0,256)){
            Object source=Json.obj(item,"texture").get("source");
            if(source instanceof Map){
                Object path=((Map<?,?>)source).get("file");
                if(path instanceof String)paths.add(((String)path).replace('\\','/').toLowerCase(Locale.ROOT));
            }
        }
        return paths;
    }

    // Only collect declarations during conversion. Never execute another
    // package, borrow its resources or use its display category as a binding.
    static void diffuseEvidence(ModelConverter.Ini peer,Set<String> wanted,Map<String,Set<String>> ranges,Set<String> faces){
        Map<Float,Integer> roles=ModelConverter.filterChannels(peer);
        Map<Float,String> tags=new HashMap<>();
        for(Map.Entry<String,ModelConverter.Section> entry:peer.sections.entrySet()){
            if(!entry.getKey().startsWith("textureoverride"))continue;
            String hash="",index="";boolean self=false;
            for(String line:entry.getValue().lines){
                String[] a=ModelConverter.kv(line);if(a==null)continue;
                if(a[0].equals("hash"))hash=a[1].toLowerCase(Locale.ROOT);
                if(a[0].equals("filter_index"))index=a[1];
                if(a[0].equals("this"))self=true;
            }
            if(self&&wanted.contains(hash)&&entry.getKey().matches(".*face(head)?diffuse"))faces.add(hash);
            if(!index.isEmpty())try{
                float tag=Float.parseFloat(index);
                if(roles.getOrDefault(tag,0)==1)tags.merge(tag,hash,(a,b)->a.equals(b)?a:"");
            }catch(NumberFormatException ignored){}
        }
        if(Collections.disjoint(wanted,tags.values()))return;
        for(Map.Entry<String,ModelConverter.Section> entry:peer.sections.entrySet()){
            if(!entry.getKey().startsWith("textureoverride"))continue;
            List<String> lines=entry.getValue().lines;
            Map<String,String> sampled=new HashMap<>();
            Map<String,Integer> masks=new HashMap<>();
            String ib="",first="";
            for(int i=0;i<lines.size();i++){
                String line=lines.get(i).toLowerCase(Locale.ROOT);
                String[] a=ModelConverter.kv(line);
                if(a==null)continue;
                if(a[0].equals("hash"))ib=a[1];
                if(a[0].equals("match_first_index"))first=a[1];
                if(a[0].startsWith("local $")&&a[1].matches("ps-t[012]"))sampled.put(a[0].substring(6).trim(),a[1]);
                if(i+1>=lines.size()||!(line.startsWith("if ")||line.startsWith("elif ")||line.startsWith("else if ")))continue;
                java.util.regex.Matcher test=ModelConverter.FILTER_TEST.matcher(line.substring(line.indexOf("if ")+3).trim());
                if(!test.matches())continue;
                String hash=tags.get(Float.parseFloat(test.group(2))),slot=sampled.getOrDefault(test.group(1),test.group(1));
                String[] bind=ModelConverter.kv(lines.get(i+1));
                if(hash==null||!wanted.contains(hash)||!slot.matches("ps-t[012]")||bind==null||!slot.equals(bind[0])||
                   !peer.sections.containsKey(bind[1].toLowerCase(Locale.ROOT)))continue;
                masks.merge(hash,1<<(slot.charAt(4)-'0'),(x,y)->x|y);
            }
            if(!ib.matches("[0-9a-f]{8}")||!first.matches("[0-9]{1,9}"))continue;
            for(Map.Entry<String,Integer> mask:masks.entrySet())if(mask.getValue()==7)
                ranges.computeIfAbsent(ib+"#"+first,k->new HashSet<>()).add(mask.getKey());
        }
    }
    private static void materialRanges(File root,File file,ModelConverter.Options o,Map<String,Object> doc,StringBuilder log){
        if(!o.resourceOnly||o.shaderLibraryRoot==null)return;
        Set<String> wanted=new HashSet<>();
        for(ModTargets.Rule r:ModTargets.rules(file))if(r.thisTexture&&r.first<0&&r.alternate.isEmpty()&&!r.hash.isEmpty())wanted.add(r.hash);
        if(wanted.isEmpty())return;
        Map<String,Set<String>> ranges=new TreeMap<>();
        for(String hash:wanted)for(String[] use:o.pcTextures.getOrDefault(hash,Collections.emptyList()))
            if(use[2].equals("diffuse")&&use[0].matches("[0-9a-f]{8}")&&use[1].matches("[0-9]{1,9}"))
                ranges.computeIfAbsent(use[0]+"#"+use[1],k->new HashSet<>()).add(hash);
        Set<String> faces=new HashSet<>();
        File library=root.getParentFile();
        if(library!=null&&library.getParentFile()!=null&&library.equals(Control.mods(library.getParentFile()))){
            File[] folders=library.listFiles();
            if(folders!=null)for(File folder:folders){
                if(!folder.isDirectory()||folder.equals(root)||folder.getName().startsWith(".")||
                   Files.isSymbolicLink(folder.toPath())||!ModTargets.classified(folder))continue;
                if(!ModTargets.read(folder).kinds.contains("模型"))continue;
                try{
                    for(File peer:ModConfig.activeInis(folder)){
                        if(!Importer.inside(peer,folder)||!ModConfig.geometry(peer))continue;
                        String text=ModConfig.source(peer).toLowerCase(Locale.ROOT);
                        if(!text.contains("filter_index")||wanted.stream().noneMatch(text::contains))continue;
                        ModelConverter.Ini parsed=new ModelConverter.Ini(peer.getParentFile(),peer);
                        parsed.pcTextures=o.pcTextures;
                        Set<String> linked=new HashSet<>();
                        Map<String,Set<String>> found=new TreeMap<>();
                        diffuseEvidence(parsed,wanted,found,linked);
                        if(!found.isEmpty())faces.addAll(linked);
                        found.forEach((key,values)->ranges.computeIfAbsent(key,k->new HashSet<>()).addAll(values));
                    }
                }catch(Exception ignored){/* Missing or malformed evidence cannot block a texture import. */}
            }
        }
        if(ranges.isEmpty())return;
        List<Object> rows=new ArrayList<>();
        Set<String> matched=new HashSet<>();
        for(Map.Entry<String,Set<String>> row:ranges.entrySet()){
            if(row.getValue().size()!=1)continue;
            String[] key=row.getKey().split("#");
            String hash=row.getValue().iterator().next();
            rows.add(Json.of("ib",key[0],"first",Integer.parseInt(key[1]),"hash",hash));matched.add(hash);
        }
        if(rows.isEmpty())return;
        doc.put("diffuseRanges",rows);
        if(faces.size()==1&&Collections.disjoint(faces,matched))doc.put("linkedFace",faces.iterator().next());
        log.append("主贴图候选 ").append(matched.size()).append("，绘制时校验网格范围和材质槽\n");
    }

    static File install(File src, ModelConverter.Ini ini, int id, File dest, ModelConverter.Options o, ModelConverter.TextureDecoder decoder, StringBuilder log) throws Exception {
        check(id == 0 || Characters.isScene(id) || (id >= 10000000 && id <= 10001999), "纯贴图 MOD 的角色 ID 越界");
        log.append(ModelConverter.independentGeometry(ini)||ModelConverter.standaloneShader(ini)?
            "Vulkan 原始 INI：":"纯贴图 MOD：").append(ini.file.getName()).append('\n');
        ini.pcTextures=o.pcTextures;
        ModelConverter.indexMaterialLayouts(ini,o);
        Map<String, Object> doc = TextureDiag.analyze(src, ini, id, dest.getName(), log);
        if(!o.packedHashes.isEmpty())doc.put("packedHashes",new ArrayList<>(o.packedHashes));
        if(!o.packedInputs.isEmpty())doc.put("packedInputs",new ArrayList<>(o.packedInputs));
        File base=ini.file.getAbsoluteFile().getParentFile();
        File root=o.sourcePath==null?src:new File(o.sourcePath);
        if(!Importer.inside(ini.file,root))root=src;
        materialRanges(root,ini.file,o,doc,log);
        TextureIni original=TextureIni.read(root,ini.file,doc,log,false,false,o.allTextureInis,o.sharedIni);
        original.managedIncludes=o.managedShaderLibraryRoot;
        File shared=dest.getAbsoluteFile().getParentFile().getParentFile();
        if(shared!=null){
            original.libraryIncludes=new File(shared,"Libraries");
            original.bundledIncludes=new File(shared,BundledLibraries.DIR+"/sources/Libraries");
        }
        return installDocument(base,id,dest,o,decoder,log,doc,original);
    }
    static File installDocument(File base,int id,File dest,ModelConverter.Options o,ModelConverter.TextureDecoder decoder,StringBuilder log,Map<String,Object> doc)throws Exception {
        return installDocument(base,id,dest,o,decoder,log,doc,null);
    }
    private static File installDocument(File base,int id,File dest,ModelConverter.Options o,ModelConverter.TextureDecoder decoder,StringBuilder log,Map<String,Object> doc,TextureIni ini)throws Exception {
        return installDocument(base,id,dest,o,decoder,log,doc,ini,false);
    }

    // Only the app prepares component resources. The Vulkan catalog reads the atomic output.
    static synchronized void prepareComponents(File shared,ModelConverter.TextureDecoder decoder,StringBuilder log) {
        File root=new File(shared,"Libraries"),output=new File(shared,".vulkan-libraries");
        try {
            if(!root.isDirectory()){return;}
            String signature=ModLibrary.signature(root);
            File manifest=new File(output,FILE);
            if(manifest.isFile()){
                Map<String,Object> old=Json.obj(Json.read(manifest,2L<<20),FILE);
                if(old.get("gpuComponent") instanceof Number&&((Number)old.get("gpuComponent")).intValue()==1&&
                    signature.equals(old.get("librarySignature")))return;
            }
            buildComponents(root,output,null,null,false,decoder,log);
        }catch(Exception ex){log.append("Vulkan 公共组件无法更新：").append(ex.getMessage()).append('\n');}
    }

    static void buildComponents(File root,File output,File bundled,File external,boolean managed,
                                ModelConverter.TextureDecoder decoder,StringBuilder log)throws Exception {
        String signature=ModLibrary.signature(root);
        Map<String,Object> doc=Json.of("format","gibox-texture-diag","version",TextureDiag.VERSION,"name",output.getName(),
            "ini","Libraries.ini","character",10000000,"characterName","","prefix","","rules",new ArrayList<>(),
            "resources",new ArrayList<>(),"variables",new ArrayList<>(),"otherInis",new ArrayList<>(),"notes",new ArrayList<>());
        TextureIni ini=TextureIni.read(root,null,doc,log,true,managed);
        ini.bundledIncludes=bundled;
        ini.libraryIncludes=external;
        ModelConverter.Options options=new ModelConverter.Options().replace(true).source(root.getAbsolutePath(),signature);
        installDocument(root,10000000,output,options,decoder,log,doc,ini,true);
        log.append("Vulkan 公共组件：已准备 ").append(ModConfig.allInis(root).size()).append(" 个 INI\n");
    }

    private static File installDocument(File base,int id,File dest,ModelConverter.Options o,ModelConverter.TextureDecoder decoder,
                                        StringBuilder log,Map<String,Object> doc,TextureIni ini,boolean component)throws Exception {
        dest = dest.getCanonicalFile(); File parent = dest.getParentFile(); check(parent.isDirectory() || parent.mkdirs(), "无法创建输出根目录");
        check(o.replace || !dest.exists(), "输出目录已存在：" + dest);
        File tmp = Files.createTempDirectory(parent.toPath(), ".model-convert-").toFile();
        try {
            File dir = new File(tmp, "textures"); check(dir.mkdirs(), "无法创建贴图目录");
            Map<String,Map<String,Object>> encoded=new HashMap<>();
            List<Object> textures = new ArrayList<>(); Set<String> decoded = new HashSet<>(); long bytes = 0; int n = 0;
            Map<String,Boolean> linearRoles=new HashMap<>();
            Set<String> effectMasks=new HashSet<>();
            Map<String,Integer> uses=new HashMap<>();
            for(Object raw:(List<?>)doc.get("rules"))for(Object binding:(List<?>)((Map<?,?>)raw).get("textures")){
                Map<?,?> b=(Map<?,?>)binding;
                if(b.get("resource") instanceof String){
                    String role=String.valueOf(b.get("role")),resource=(String)b.get("resource");
                    if("ps-t69".equals(b.get("slot")))effectMasks.add(resource);
                    boolean linear=role.equals("lightmap")||role.equals("normal")||role.equals("mask")||role.equals("natlantattoo");
                    linearRoles.merge(resource,linear,(a,c)->a&&c);
                    int use=GpuTextures.use(role);
                    uses.merge(resource,use,(a,c)->a.equals(c)?a:GpuTextures.EXACT);
                }
            }
            int position=0,total=((List<?>)doc.get("resources")).size();
            for (Object raw : (List<?>) doc.get("resources")) {
                position++;
                if(textures.size()==256){log.append("转换包已达到 256 张贴图，其余贴图未导入\n");break;}
                @SuppressWarnings("unchecked") Map<String, Object> r = (Map<String, Object>) raw; String name = (String) r.get("name");
                if((ini!=null&&ini.bufferResource(name))||
                   (r.get("file") instanceof String&&TextureIni.geometryAsset((String)r.get("file"))))continue;
                if(ini!=null&&ini.assignedAtRuntime(name)&&"the resource names no file".equals(r.get("error"))){
                    log.append("INI 动态资源 ").append(name).append(" 由运行时赋值\n");continue;
                }
                if (!Boolean.TRUE.equals(r.get("exists"))) { log.append("贴图 ").append(name).append(" 没有文件").append(r.get("error") == null ? "" : "：" + r.get("error")).append("，跳过引用它的规则\n"); continue; }
                try {
                    File f = ini!=null&&ini.files.containsKey(name)?ini.files.get(name):TextureDiag.resolve(base, (String) r.get("file"));
                    String ext = f.getName().toLowerCase(Locale.ROOT);
                    check(ConversionTextures.supported(ext), "只支持 DDS / PNG / JPEG：" + f.getName()); check(f.length() <= 256L << 20, "贴图过大：" + f.getName());
                    boolean linear=effectMasks.contains(name)||Boolean.TRUE.equals(linearRoles.get(name));
                    int explicitColor=effectMasks.contains(name)?1:0;
                    int use=effectMasks.contains(name)?GpuTextures.EXACT:uses.getOrDefault(name,GpuTextures.EXACT);
                    String digest=TextureIni.digest(f);
                    String identity=digest+":"+linear+":"+explicitColor+":"+use;
                    Map<String,Object> previous=encoded.get(identity);
                    if(previous!=null){
                        Map<String,Object> alias=new LinkedHashMap<>(previous);
                        alias.put("resource",name);
                        Map<String,Object> metadata=new LinkedHashMap<>(Json.obj(previous.get("source"),"source"));
                        metadata.put("file",r.get("file"));alias.put("source",metadata);
                        textures.add(alias);decoded.add(name);continue;
                    }
                    if(decoder.cacheRoot()!=null){
                        ConversionTextures.Entry entry=new ConversionTextures.Plan(f,ConversionTextures.TEXTURE,linear,explicitColor,use,false,false,0,digest)
                            .prepare(decoder,ConversionProgress.current.get(),25+60*(position-1)/total);
                        String stem="textures/"+(n++);
                        Map<String,Object> row=entry.standalone(tmp,stem,name,r);
                        bytes+=(long)entry.m[7]+entry.m[13];
                        encoded.put(identity,row);textures.add(row);decoded.add(name);
                        log.append("贴图 ").append(name).append(entry.hit?" 缓存命中 ":" 已转换 ").append(entry.m[2]).append('x').append(entry.m[3]).append('\n');
                        continue;
                    }
                    byte[] source=Files.readAllBytes(f.toPath());
                    boolean dds=ConversionTextures.dds(source);
                    byte[] out=dds?decoder.decodeModel(source,linear,explicitColor):decoder.decode(source);
                    check(out.length >= 8, "贴图解码返回值无效");
                    ByteBuffer h = ByteBuffer.wrap(out).order(ByteOrder.LITTLE_ENDIAN); int w = h.getInt(0), y = h.getInt(4);
                    check(w>0&&y>0&&w<=8192&&y<=8192,"贴图解码尺寸无效");
                    int levels=1,color=0,offset=8;
                    if(out.length!=8+4L*w*y){
                        check(dds&&out.length>=16&&w<=MAX_SIDE&&y<=MAX_SIDE,"DDS mipmap 头无效");
                        levels=h.getInt(8);color=h.getInt(12);offset=16;
                        check(levels>0&&levels<=32-Integer.numberOfLeadingZeros(Math.max(w,y))&&color>=0&&color<=2&&
                              out.length==16+levelBytes(w,y,levels,0),"DDS mipmap 数据不完整");
                    }
                    int sw=w,sh=y,baseLength=4*w*y;
                    byte[] pixels=Arrays.copyOfRange(out,offset,offset+baseLength);
                    while (w > MAX_SIDE || y > MAX_SIDE) { int nw = Math.max(1, w / 2), nh = Math.max(1, y / 2); byte[] s = new byte[nw * nh * 4];
                        for (int j = 0; j < nh; j++) for (int i = 0; i < nw; i++) for (int c = 0; c < 4; c++) { int sum = 0, count = 0;
                            for (int dy = 0; dy < 2 && j * 2 + dy < y; dy++) for (int dx = 0; dx < 2 && i * 2 + dx < w; dx++) { sum += pixels[((j * 2 + dy) * w + i * 2 + dx) * 4 + c] & 255; count++; }
                            s[(j * nw + i) * 4 + c] = (byte) (sum / count); }
                        pixels = s; w = nw; y = nh; }
                    String stem="textures/"+(n++),file=stem+".rgba";
                    Map<String,Object> row=Json.of("resource",name,"file",file,"width",w,"height",y,"bytes",(long)pixels.length,
                        "source",Json.of("file",r.get("file"),"width",sw,"height",sh,"format",r.get("format")==null?"":r.get("format")));
                    Files.write(new File(tmp,file).toPath(),pixels);
                    bytes+=pixels.length;
                    if(color!=0)row.put("colorSpace",color);
                    if(levels>1){
                        String tail=stem+".mips";
                        Files.write(new File(tmp,tail).toPath(),Arrays.copyOfRange(out,offset+baseLength,out.length));
                        row.put("mips",levels);row.put("mipFile",tail);bytes+=out.length-offset-baseLength;
                    }
                    byte[] blocks=dds?decoder.packDdsBlocks(source):null;
                    if(blocks!=null){
                        check(blocks.length>=20,"压缩 DDS 头无效");
                        ByteBuffer b=ByteBuffer.wrap(blocks).order(ByteOrder.LITTLE_ENDIAN);
                        int bw=b.getInt(),bh=b.getInt(),bm=b.getInt(),bc=b.getInt(),format=b.getInt();
                        check(bw>0&&bh>0&&bw<=8192&&bh<=8192&&bm>0&&bm<=32-Integer.numberOfLeadingZeros(Math.max(bw,bh))&&
                              bc>=0&&bc<=2&&format>=1&&format<=8&&blocks.length==20+levelBytes(bw,bh,bm,format),"压缩 DDS 数据不完整");
                        String compressed=stem+".blocks";
                        Files.write(new File(tmp,compressed).toPath(),Arrays.copyOfRange(blocks,20,blocks.length));
                        row.put("blocks",Json.of("file",compressed,"width",bw,"height",bh,"mips",bm,"colorSpace",bc,"format",format));
                        bytes+=blocks.length-20;
                    }

                    GpuTextures.write(tmp,"t-"+(n-1),row,decoder,source,dds?null:out,linear,explicitColor,use,false,false,0,false);
                    encoded.put(identity,row);textures.add(row);decoded.add(name);
                    log.append("贴图 ").append(name).append("：").append(sw).append("x").append(sh).append(sw != w ? " 缩到 " + w + "x" + y : "").append("（RGBA，").append(pixels.length >> 10).append(" KiB）\n");
                } catch (Exception e) { log.append("贴图 ").append(name).append(" 无法读取：").append(e.getMessage()).append("，跳过引用它的规则\n"); }
            }
            // Raw shader slots and hash-bound views remain usable without a material role.
            int usable = 0, rules = 0;
            for (Object raw : (List<?>) doc.get("rules")) { Map<?, ?> r = (Map<?, ?>) raw; if ("control".equals(r.get("kind"))) continue; rules++; boolean any = false;
                for (Object t : (List<?>) r.get("textures")) { Map<?, ?> b = (Map<?, ?>) t; any = any || (TextureDiag.textureKey((String)b.get("slot")) || r.containsKey("matchVulkan")) && decoded.contains(b.get("resource")); }
                if (any) usable++; }
            check(component||usable>0||(ini!=null&&(ini.hasOverrides&&!textures.isEmpty()||ini.hasGeometry()||ini.hasShaders()||ini.hasExternalCalls())),
                "纯贴图 MOD 里没有能写入的贴图：" + rules + " 条规则没有可用的贴图绑定，或其贴图无法读取");
            List<Object> vars = new ArrayList<>(); Map<String, Object> defaults = new LinkedHashMap<>();
            for (Object raw : (List<?>) doc.get("variables")) { Map<?, ?> v = (Map<?, ?>) raw; List<?> values = (List<?>) v.get("values"); if (values == null || values.isEmpty() || values.size() > 64 || vars.size() >= 16) continue;
                String name = (String) v.get("name"); Object initial = v.get("initial"); vars.add(Json.of("name", name, "values", new ArrayList<Object>(values)));
                defaults.put(name, initial != null && values.contains(initial) ? initial : values.get(0)); }
            Map<String, Object> manifest = new LinkedHashMap<>();
            manifest.put("format", "gibox-texture-mod"); manifest.put("version", VERSION); manifest.put("name", dest.getName());
            manifest.put("generation", "t" + System.currentTimeMillis() + "-" + generation.incrementAndGet()); manifest.put("character", Json.of("id", id));
            if (o.sourcePath != null) manifest.put("source", Json.of("path", o.sourcePath, "signature", o.sourceSignature == null ? "" : o.sourceSignature));
            if(component){ini.writeComponent(tmp,manifest,log);manifest.put("librarySignature",o.sourceSignature);}
            else if(ini!=null)ini.write(tmp,manifest,log);
            check(!textures.isEmpty()||manifest.containsKey("gpuBuffers")||manifest.containsKey("gpuShaderVersion")||
                (ini!=null&&ini.hasExternalCalls()),"没有可打包的 INI GPU 资源");
            manifest.put("variants", Json.of("vars", vars, "default", defaults)); manifest.put("textures", textures); manifest.put("diag", doc);
            log.append(ini!=null&&ini.hasShaders()?"原始 INI（仅统计静态贴图，着色器及动态复制另行执行）：":"纯贴图 MOD：").append(usable).append(" / ").append(rules).append(" 条规则有可写入的贴图，").append(textures.size()).append(" 张贴图共 ").append(bytes >> 20).append(" MiB");
            if(ini!=null)log.append("；Vulkan 优先按原始 INI 的 hash 匹配 GPU 资源");
            log.append('\n');
            Files.write(new File(tmp, "conversion.log").toPath(), log.toString().getBytes(StandardCharsets.UTF_8));
            Files.write(new File(tmp, FILE).toPath(), Json.write(manifest).getBytes(StandardCharsets.UTF_8));   // last: the game reloads on it
            if(component)check(o.sourceSignature.equals(ModLibrary.signature(base)),"公共组件源文件在转换期间发生变化");
            ConversionProgress.at("正在保存贴图和规则",91);
            ModelConverter.commit(tmp, dest, o.replace); log.append("完成：").append(dest).append('\n'); return dest;
        } finally { if (tmp.exists()) ModelConverter.remove(tmp); }
    }
    private static long levelBytes(int w,int h,int levels,int format){
        long bytes=0;
        for(int i=0;i<levels;i++,w=Math.max(1,w/2),h=Math.max(1,h/2)){
            bytes+=format==0?4L*w*h:(long)((w+3)/4)*((h+3)/4)*(format==1||format==4?8:16);
        }
        return bytes;
    }
}
