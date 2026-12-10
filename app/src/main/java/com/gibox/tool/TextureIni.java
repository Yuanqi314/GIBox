package com.gibox.tool;

import java.io.DataInputStream;
import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.*;

/** Packages the original texture INI and DLL-independent lists supplied by the mod. */
final class TextureIni {
    private static final int MAX_FILES = 32, MAX_BYTES = 2 << 20;
    private final File root;
    private final LinkedHashMap<File,String> sources = new LinkedHashMap<>();
    final Map<String,File> files = new HashMap<>();
    private final Map<String,File> buffers = new LinkedHashMap<>();
    private final Map<String,Map<String,File>> shaders = new LinkedHashMap<>();
    private final List<String> shaderErrors = new ArrayList<>();
    File libraryIncludes,bundledIncludes,managedIncludes;
    boolean hasOverrides,hasPresent;
    private boolean managed,sharedIni;
    private int bytes;

    private TextureIni(File root) throws Exception { this.root=root.getCanonicalFile(); }

    private static String lower(String value) { return value.toLowerCase(Locale.ROOT); }
    static boolean shaderSection(String value) {
        return value.startsWith("customshader")||value.startsWith("builtincustomshader");
    }
    private static String qualified(String section,String namespace) {
        if(namespace.isEmpty())return section;
        int n=section.startsWith("builtincustomshader")?"builtincustomshader".length():"customshader".length();
        return section.substring(0,n)+"\\"+lower(namespace)+"\\"+section.substring(n);
    }

    static boolean geometryAsset(String filename) {
        return lower(filename).matches(".*\\.(ib|vb[0-9]*|buf|bin)");
    }

    private static Set<String> fileBufferSections(String[] lines) {
        Set<String> sections=new HashSet<>();
        Set<String> declared=new HashSet<>();
        String section="";
        for(String raw:lines){
            String line=raw.trim();
            if(line.startsWith("[")){
                int end=line.indexOf(']');
                section=end<0?"":lower(line.substring(1,end).trim());
                if(!section.startsWith("resource")||!sections.add(section))section="";
                continue;
            }
            int eq=line.indexOf('=');
            if(section.isEmpty()||eq<0||!line.substring(0,eq).trim().equalsIgnoreCase("type"))continue;
            String value=line.substring(eq+1);
            int comment=value.indexOf(';');
            if(comment>=0)value=value.substring(0,comment);
            if(value.trim().equalsIgnoreCase("buffer")||value.trim().equalsIgnoreCase("structuredbuffer"))declared.add(section);
            section="";
        }
        return declared;
    }

    static TextureIni read(File root,File entry,Map<String,Object> doc,StringBuilder log) throws Exception {
        return read(root,entry,doc,log,false);
    }

    static TextureIni read(File root,File entry,Map<String,Object> doc,StringBuilder log,boolean component) throws Exception {
        return read(root,entry,doc,log,component,false);
    }

    static TextureIni read(File root,File entry,Map<String,Object> doc,StringBuilder log,boolean component,
                           boolean managed) throws Exception {
        return read(root,entry,doc,log,component,managed,false);
    }

    static TextureIni read(File root,File entry,Map<String,Object> doc,StringBuilder log,boolean component,
                           boolean managed,boolean allActive) throws Exception {
        return read(root,entry,doc,log,component,managed,allActive,false);
    }

    static TextureIni read(File root,File entry,Map<String,Object> doc,StringBuilder log,boolean component,
                           boolean managed,boolean allActive,boolean sharedIni) throws Exception {
        TextureIni ini=new TextureIni(root);
        ini.managed=managed;
        ini.sharedIni=sharedIni;
        if(!component)ini.add(entry.getCanonicalFile(),log);
        List<File> helpers=allActive?ModConfig.activeInis(root):ModConfig.allInis(root);
        helpers.sort(Comparator.comparing(File::getAbsolutePath));
        for(File helper:helpers){
            File file=helper.getCanonicalFile();
            if(ini.sources.containsKey(file)||!Importer.inside(file,root))continue;
            String source=ModConfig.source(file);
            String low=lower(source);
            if(!component&&!allActive&&(namespace(source,"").isEmpty()||(!low.contains("[commandlist")&&!low.contains("[customshader")&&!low.contains("[builtincustomshader"))||
                low.contains("[textureoverride")||low.contains("[shaderoverride")))continue;
            ini.add(file,log);
        }
        @SuppressWarnings("unchecked")
        List<Object> resources=(List<Object>)doc.get("resources");
        Map<String,Integer> rows=new HashMap<>();
        for(int i=0;i<resources.size();i++)rows.put((String)((Map<?,?>)resources.get(i)).get("name"),i);
        for(Map.Entry<File,String> source:ini.sources.entrySet()){
            File file=source.getKey();
            boolean primary=!component&&file.equals(entry.getCanonicalFile());
            String ns=sharedIni?ModelConverter.logicNamespace(root,file,source.getValue()):
                namespace(source.getValue(),primary?"":component?ini.componentPath(file):ini.path(file));
            String section="";
            Set<String> seen=new HashSet<>();
            String[] lines=source.getValue().split("\\R");
            Set<String> fileBuffers=fileBufferSections(lines);
            for(String raw:lines){
                String line=ModelConverter.clean(raw);
                if(line.startsWith("[")){
                    int end=line.indexOf(']');
                    section=end<0?"":lower(line.substring(1,end).trim());
                    ini.hasOverrides|=section.startsWith("textureoverride")||section.startsWith("shaderoverride");
                    ini.hasPresent|=section.equals("present");
                    continue;
                }
                int eq=line.indexOf('=');
                if(eq>=0&&shaderSection(section)){
                    ini.shaderLine(file,ns,section,line,eq);
                    continue;
                }
                if(!section.startsWith("resource")||eq<0||!line.substring(0,eq).trim().equalsIgnoreCase("filename")||!seen.add(section))continue;
                String path=line.substring(eq+1).replace("\"","").trim();
                boolean geometry=geometryAsset(path)||fileBuffers.contains(section);
                if(!geometry&&!lower(path).endsWith(".dds")&&!lower(path).endsWith(".png"))continue;
                String resource=ns.isEmpty()?section:"resource\\"+lower(ns)+"\\"+section.substring(8);
                try{
                    File asset=ini.resolve(file,path);
                    if(!asset.isFile())continue;
                    if(geometry){
                        ini.buffers.putIfAbsent(resource,asset);
                        continue;
                    }
                    if(ini.files.putIfAbsent(resource,asset)!=null)continue;
                    Map<String,Object> row=Json.of("name",resource,"file",primary?path:ModConfig.relative(ini.root,asset),"exists",true);
                    TextureDiag.header(asset,row);
                    Integer old=rows.get(resource);
                    if(old==null)resources.add(row);
                    else resources.set(old,row);
                }catch(IllegalArgumentException e){log.append("texture-ini-resource ").append(resource).append("：").append(e.getMessage()).append('\n');}
            }
        }
        return ini;
    }

    private File resolve(File ini,String path)throws Exception{
        String portable=path.replace('\\','/');
        if(!lower(portable).startsWith("mods/"))return TextureDiag.resolve(root,ini.getParentFile(),path);
        String relative=portable.substring(5);
        if(relative.isEmpty()||Arrays.asList(relative.split("/")).contains(".."))
            throw new IllegalArgumentException("Mods 资源路径越界："+path);
        File direct=TextureDiag.resolve(root,root,portable);
        if(direct.isFile())return direct;
        direct=TextureDiag.resolve(root,root,relative);
        if(direct.isFile()||!managed)return direct;
        File match=direct;
        File[] packages=root.listFiles(File::isDirectory);
        if(packages!=null)for(File folder:packages){
            for(String candidate:new String[]{relative,portable}){
                File asset=TextureDiag.resolve(root,folder,candidate);
                if(!asset.isFile())continue;
                if(match.isFile()&&!match.equals(asset))throw new IllegalArgumentException("Mods 资源路径有多个提供者："+path);
                match=asset;
            }
        }
        return match;
    }

    private static String namespace(String source,String fallback) {
        for(String raw:source.split("\\R")){
            String line=raw.trim();
            if(line.startsWith("["))break;
            int eq=line.indexOf('=');
            if(eq>=0&&line.substring(0,eq).trim().equalsIgnoreCase("namespace"))return line.substring(eq+1).trim();
        }
        return fallback;
    }

    private String path(File file) { return ModConfig.relative(root,file).replace('/','\\'); }
    private String componentPath(File file) {
        String relative=path(file);
        if(!managed)return "Libraries\\"+relative;
        // The package name in the App is a label. The original archive path supplies the default XXMI namespace.
        relative=relative.substring(relative.indexOf('\\')+1);
        String low=lower(relative);
        return low.startsWith("mods\\")||low.startsWith("libraries\\")?relative:"Mods\\"+relative;
    }

    private void add(File file,StringBuilder log) throws Exception {
        if(sources.containsKey(file))return;
        String source=ModConfig.source(file);
        int size=source.getBytes(StandardCharsets.UTF_8).length;
        Json.check(size>0&&size<=1<<20&&sources.size()<MAX_FILES&&bytes+size<=MAX_BYTES,"纯贴图 INI 文件超过大小或数量上限");
        sources.put(file,source);
        bytes+=size;
        boolean include=false;
        for(String raw:source.split("\\R")){
            String line=raw.trim();
            if(line.startsWith("[")){include=lower(line).startsWith("[include");continue;}
            int eq=line.indexOf('=');
            if(!include||eq<0||!line.substring(0,eq).trim().equalsIgnoreCase("include"))continue;
            String value=line.substring(eq+1).replace("\"","").trim();
            File child;
            try {
                child=resolve(file,value);
                if(!child.isFile())child=TextureDiag.resolve(root,value);
            }catch(IllegalArgumentException e){
                log.append("texture-ini-include ").append(value).append("：").append(e.getMessage()).append('\n');
                continue;
            }
            if(child.isFile()&&lower(child.getName()).endsWith(".ini"))add(child,log);
            else log.append("texture-ini-include ").append(value).append("：找不到 INI\n");
        }
    }

    boolean hasGeometry() { return hasOverrides&&!buffers.isEmpty(); }
    boolean bufferResource(String name) { return buffers.containsKey(name); }
    boolean hasExternalCalls() {
        if(!hasOverrides&&!hasPresent)return false;
        return sources.values().stream().anyMatch(source->lower(source).matches(
            "(?ms).*^\\s*(?:(?:pre|post)\\s+)?run\\s*=\\s*(?:commandlist|customshader)\\\\[^\\r\\n]+.*"));
    }
    boolean hasShaders() {
        if(!hasOverrides&&!hasPresent)return false;
        for(String source:sources.values()){
            if(lower(source).matches("(?s).*\\[\\s*(builtin)?customshader.*")||
               lower(source).matches("(?m)(?s).*^\\s*(?:pre\\s+|post\\s+)?run\\s*=\\s*builtincustomshader.*"))return true;
        }
        return false;
    }

    void write(File dir,Map<String,Object> manifest,StringBuilder log) throws Exception {
        List<Object> includes=new ArrayList<>();
        int i=0;
        for(Map.Entry<File,String> source:sources.entrySet()){
            String file=i==0?"source.ini":"source-"+i+".ini";
            Files.write(new File(dir,file).toPath(),source.getValue().getBytes(StandardCharsets.UTF_8));
            String namespace=sharedIni?ModelConverter.logicNamespace(root,source.getKey(),source.getValue()):"";
            if(i>0){
                Map<String,Object> entry=Json.of("file",file,"path",path(source.getKey()));
                if(sharedIni)entry.put("namespace",namespace);
                includes.add(entry);
            }else if(sharedIni)manifest.put("gpuNamespace",namespace);
            i++;
        }
        manifest.put("gpuIni","source.ini");
        if(sharedIni){
            List<Object> order=new ArrayList<>();
            List<File> written=new ArrayList<>(sources.keySet());
            for(File source:ModConfig.activeInis(root)){
                int index=written.indexOf(source.getCanonicalFile());
                if(index>=0)order.add(index);
            }
            manifest.put("gpuOrder",order);
        }
        if(!includes.isEmpty())manifest.put("gpuIncludes",includes);
        if(hasShaders())writeShaders(dir,manifest,log);
        writeBuffers(dir,manifest,log);
    }

    void writeComponent(File dir,Map<String,Object> manifest,StringBuilder log) throws Exception {
        List<Object> entries=new ArrayList<>();
        for(Map.Entry<File,String> source:sources.entrySet()){
            String file="source-"+entries.size()+".ini";
            Files.write(new File(dir,file).toPath(),source.getValue().getBytes(StandardCharsets.UTF_8));
            Map<String,Object> entry=Json.of("file",file,"path",path(source.getKey()));
            if(managed)entry.put("defaultNamespace",componentPath(source.getKey()));
            entries.add(entry);
        }
        manifest.put("gpuComponent",managed?3:1);
        manifest.put("gpuIncludes",entries);
        writeShaders(dir,manifest,log);
        writeBuffers(dir,manifest,log);
    }

    private void writeBuffers(File dir,Map<String,Object> manifest,StringBuilder log) throws Exception {
        if(!buffers.isEmpty()){
            List<Object> assets=new ArrayList<>();
            long bytes=0;
            Files.createDirectory(new File(dir,"buffers").toPath());
            for(Map.Entry<String,File> entry:buffers.entrySet()){
                File source=entry.getValue();
                long size=source.length();
                if(size<=0||size>(16L<<20)||bytes+size>(32L<<20)||assets.size()>=128){
                    log.append("INI 缓冲区超出导入预算或为空：").append(entry.getKey()).append('\n');
                    continue;
                }
                String file="buffers/"+assets.size()+".bin";
                File target=new File(dir,file);
                Files.copy(source.toPath(),target.toPath());
                Json.check(target.length()==size,"INI 缓冲区复制时发生变化："+source.getName());
                assets.add(Json.of("resource",entry.getKey(),"file",file,"bytes",size));
                bytes+=size;
            }
            if(!assets.isEmpty()){
                manifest.put("gpuBuffers",assets);
                log.append("Vulkan 原始 INI：保留 ").append(assets.size()).append(" 个独立缓冲区，共 ").append(bytes).append(" 字节\n");
            }
        }
    }

    private void shaderLine(File ini,String namespace,String section,String line,int eq)throws Exception{
        String stage=lower(line.substring(0,eq).trim());
        if(!stage.equals("vs")&&!stage.equals("ps")&&!stage.equals("cs"))return;
        String name=qualified(section,namespace);
        String path=line.substring(eq+1).replace("\"","").trim();
        if(path.equalsIgnoreCase("null"))return;
        Map<String,File> stages=shaders.computeIfAbsent(name,k->new LinkedHashMap<>());
        try{
            File source=resolve(ini,path);
            if(!source.isFile())throw new IllegalArgumentException("找不到 Shader 文件 "+path);
            stages.putIfAbsent(stage,source);
        }catch(IllegalArgumentException error){
            shaderErrors.add(name+" "+stage+"："+error.getMessage());
        }
    }

    static void writeModelStages(File root,File shared,File managed,List<File> inis,List<String> sources,List<String> namespaces,
                                 File out,Map<String,Object> manifest,StringBuilder log)throws Exception{
        TextureIni program=new TextureIni(root);
        program.managedIncludes=managed;
        if(shared!=null){
            program.libraryIncludes=new File(shared,"Libraries");
            program.bundledIncludes=new File(shared,BundledLibraries.DIR+"/sources/Libraries");
        }
        program.readModelResources(inis,sources,namespaces,log);
        if(!program.shaders.isEmpty()||!program.shaderErrors.isEmpty())program.writeShaders(out,manifest,log);
        program.writeBuffers(out,manifest,log);
    }

    private void readModelResources(List<File> inis,List<String> sources,List<String> namespaces,StringBuilder log)throws Exception{
        for(int i=0;i<inis.size();i++){
            String ns=namespaces.get(i);
            String section="";
            String[] lines=sources.get(i).split("\\R");
            Set<String> declaredBuffers=fileBufferSections(lines);
            for(String raw:lines){
                String line=ModelConverter.clean(raw);
                if(line.startsWith("[")){
                    int end=line.indexOf(']');
                    section=end<0?"":lower(line.substring(1,end).trim());
                    continue;
                }
                int eq=line.indexOf('=');
                if(log!=null&&eq>=0&&shaderSection(section))shaderLine(inis.get(i),ns,section,line,eq);
                if(eq<0||!declaredBuffers.contains(section)||!line.substring(0,eq).trim().equalsIgnoreCase("filename"))continue;
                String path=line.substring(eq+1).replace("\"","").trim();
                if(lower(path).matches(".*\\.(ib|vb[0-9]*)"))continue;
                try{
                    File source=resolve(inis.get(i),path);
                    if(source.isFile()&&source.length()>0&&source.length()<=(64L<<10)){
                        String key=ns.isEmpty()?section:"resource\\"+lower(ns)+"\\"+section.substring(8);
                        buffers.putIfAbsent(key,source);
                    }
                }catch(IllegalArgumentException error){
                    if(log!=null)log.append("模型 INI Buffer：").append(error.getMessage()).append('\n');
                }
            }
        }
    }

    static Map<String,Object> indirectArguments(File root,List<File> inis,List<String> sources,List<String> namespaces)throws Exception{
        Map<String,Object> packed=new LinkedHashMap<>();
        if(root==null||sources.stream().noneMatch(s->{String x=lower(s);return x.contains("drawindexedinstancedindirect")||x.contains("drawinstancedindirect")||x.contains("dispatchindirect");}))return packed;
        TextureIni program=new TextureIni(root);
        program.readModelResources(inis,sources,namespaces,null);
        final char[] hex="0123456789abcdef".toCharArray();
        long remaining=1L<<20;
        for(Map.Entry<String,File> entry:program.buffers.entrySet()){
            File file=entry.getValue();
            long size=file.length();
            if(size<4||size>65536||size>remaining||packed.size()>=128)continue;
            byte[] bytes=Files.readAllBytes(file.toPath());
            if(bytes.length!=size)continue;
            char[] value=new char[bytes.length*2];
            for(int k=0;k<bytes.length;k++){
                value[k*2]=hex[(bytes[k]&255)>>>4];value[k*2+1]=hex[bytes[k]&15];
            }
            packed.put(entry.getKey(),new String(value));remaining-=size;
        }
        return packed;
    }

    private void writeShaders(File dir,Map<String,Object> manifest,StringBuilder log) throws Exception {
        List<Object> stages=new ArrayList<>();
        long bytes=0;
        for(Map.Entry<String,Map<String,File>> section:shaders.entrySet()){
            for(Map.Entry<String,File> stage:section.getValue().entrySet()){
                String label=section.getKey()+" "+stage.getKey();
                try{
                    Json.check(bytes<(16L<<20)&&stages.size()<128,"Shader 资源超过转换包预算");
                    byte[] code=NativeBridge.graphicsShader(root.getAbsolutePath(),stage.getValue().getAbsolutePath(),
                        directory(bundledIncludes),directory(managedIncludes),directory(libraryIncludes),
                        stage.getKey().equals("vs")?0:stage.getKey().equals("ps")?1:2);
                    Json.check(code!=null&&code.length>=20&&code.length%4==0&&bytes+code.length<=(16L<<20),"SPIR-V 大小无效");
                    String file="shaders/"+stages.size()+".spv";
                    Files.createDirectories(new File(dir,"shaders").toPath());
                    Files.write(new File(dir,file).toPath(),code);
                    java.util.zip.CRC32 crc=new java.util.zip.CRC32();
                    crc.update(code);
                    Map<String,Object> output=Json.of("section",section.getKey(),"stage",stage.getKey(),"file",file,"bytes",code.length,"crc32",crc.getValue());
                    if(stage.getKey().equals("vs")){
                        try(DataInputStream source=new DataInputStream(Files.newInputStream(stage.getValue().toPath()))){
                            if(source.readInt()!=0x03022307)output.put("positiveViewport",true);
                        }
                    }
                    stages.add(output);
                    bytes+=code.length;
                    log.append("vulkan-shader-compiled ").append(label).append(" ").append(code.length).append(" 字节\n");
                }catch(Exception|LinkageError e){
                    String message=String.valueOf(e.getMessage());
                    shaderErrors.add(label+"："+message.substring(0,Math.min(1500,message.length())));
                }
            }
        }
        manifest.put("gpuShaderVersion",1);
        manifest.put("gpuShaders",stages);
        if(!shaderErrors.isEmpty())manifest.put("gpuShaderErrors",shaderErrors);
        for(String error:shaderErrors)log.append("vulkan-shader-unsupported ").append(error).append('\n');
    }
    private static String directory(File path) { return path!=null&&path.isDirectory()?path.getAbsolutePath():null; }
}
