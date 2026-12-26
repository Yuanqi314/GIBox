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
    private final Set<String> runtimeTargets = new HashSet<>();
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

    // Only diagnose. ParseIniSectionLine takes the rest of a line when ']' is
    // missing. Joining lines would also change command ownership and hashes.
    private static final java.util.regex.Pattern SECTION=java.util.regex.Pattern.compile(
        "(?:textureoverride|shaderoverride|commandlist|customshader|shaderregex|builtincommandlist|builtincustomshader|pool|resource|key|include|preset).*|constants|present|clearrendertargetview|cleardepthstencilview|clearunorderedaccessview(?:uint|float)|hunting|logging|system|input|device|rendering|loader|profile|stereo|convergencemap");
    static void diagnose(File file,String text,Collection<String> warnings){
        Map<String,Integer> headers=new HashMap<>();
        int line=0;String owner="";boolean suspect=false;
        for(String raw:text.split("\\R")){
            ++line;
            String l=ModelConverter.clean(raw);
            if(l.isEmpty())continue;
            String issue=null;
            if(l.startsWith("[")){
                int end=l.indexOf(']');
                owner=l.substring(1,end<0?l.length():end).trim();
                String key=lower(owner);
                Integer previous=headers.putIfAbsent(key,line);
                suspect=!SECTION.matcher(key).matches();
                if(end<0){suspect=true;issue="INI 段缺少右方括号，按 XXMI 读取至行末，请检查段名是否被其他命令截断";}
                else if(suspect)issue="未知的 INI 段类型，请检查前缀";
                else if(previous!=null&&!key.equals("constants")&&!key.equals("present"))issue="重复段，首次定义在第 "+previous+" 行，请核对作用域和执行顺序";
            }else if(l.endsWith("]")&&!l.contains("=")&&!l.contains("[")&&!l.contains(" ")){
                issue="疑似截断段头或缺少左方括号，请核对完整段名";
                suspect=true;
            }else if(suspect&&l.contains("=")){
                issue="命令归入 ["+owner+"]，请检查此前的段头";
                suspect=false;
            }
            if(issue!=null)warnings.add(file.getPath()+":"+line+" "+issue+"："+l);
        }
    }

    // Retain all INIs for variable/Key/Present evaluation. Traverse asset references
    // independently, without evaluating a condition or expanding a Cycle.
    private static final class Dependencies {
        private static final String[] PREFIXES={"builtincustomshader","customshader","commandlist","resource","preset","pool"};
        private static final java.util.regex.Pattern REF=java.util.regex.Pattern.compile(
            "(?<![a-z0-9_$])(?:builtincustomshader|customshader|commandlist|resource|preset|pool)[^,=()<>!;\\[\\]]*");
        private final Map<String,Set<String>> edges=new HashMap<>();
        private final Set<String> roots=new HashSet<>(),dynamic=new HashSet<>();
        private final Set<String> packed=new HashSet<>(),inputs=new HashSet<>();
        private final Set<String> modelCalls=new HashSet<>();
        private final Map<String,Set<String>> commandStreams=new HashMap<>();
        void packedInputs(Object passes){
            if(!(passes instanceof List))return;
            for(Object pass:(List<?>)passes)if(pass instanceof Map){
                Object bindings=((Map<?,?>)pass).get("bindings");
                if(bindings instanceof Map)for(Object hash:((Map<?,?>)bindings).values())
                    if(hash instanceof String)inputs.add(lower((String)hash));
            }
        }
        private static String symbol(String name,String ns){
            for(String prefix:PREFIXES)if(name.startsWith(prefix)){
                String suffix=name.substring(prefix.length());
                if(suffix.startsWith("\\")||ns.isEmpty())return name;
                return prefix+"\\"+ns+"\\"+suffix;
            }
            return name;
        }
        private void refs(String line,String ns,Set<String> uses){
            java.util.regex.Matcher m=REF.matcher(line);
            while(m.find()){
                String name=m.group().trim();
                if(name.contains("$")||name.contains("*"))dynamic.add(ns);
                // A section name may include spaces. Keep both the full name
                // and any shorter token preceding flags or expression operands.
                while(!name.isEmpty()){
                    uses.add(symbol(name,ns));
                    int space=name.lastIndexOf(' ');
                    if(space<0)break;
                    name=name.substring(0,space).trim();
                }
            }
        }
        void add(String src,String namespace,boolean mesh){
            String ns=lower(namespace);
            Set<String> uses=null,streams=null;
            String section="",hash="",id="";
            boolean command=false;
            for(String raw:(src+"\n[]").split("\\R")){
                String line=lower(ModelConverter.clean(raw));
                if(line.isEmpty())continue;
                if(line.startsWith("[")){
                    if(uses!=null&&(!section.startsWith("textureoverride")||!packed.contains(hash))) {
                        if(section.startsWith("textureoverride")&&(mesh||inputs.contains(hash))){
                            // Follow nested lists in the same packed draw context. Their other bindings
                            // (including copies, compute inputs and shader resources) are still needed.
                            modelCalls.addAll(uses);
                        }else if(command){
                            if(section.startsWith("commandlist")&&!streams.isEmpty())
                                commandStreams.computeIfAbsent(id,k->new HashSet<>()).addAll(streams);
                            else uses.addAll(streams);
                            edges.computeIfAbsent(id,k->new HashSet<>()).addAll(uses);
                        }else{
                            roots.addAll(uses);roots.addAll(streams);
                        }
                    }
                    int end=line.indexOf(']');
                    section=line.substring(1,end<0?line.length():end).trim();
                    command=section.startsWith("commandlist")||shaderSection(section)||section.startsWith("resource");
                    id=symbol(section,ns);hash="";uses=new HashSet<>();streams=new HashSet<>();
                    continue;
                }
                if(uses==null)continue;
                int eq=line.indexOf('=');
                String key=eq<0?"":line.substring(0,eq).trim();
                if(key.equals("hash"))hash=line.substring(eq+1).trim();
                if(key.equals("filename")||key.equals("data"))continue;
                // Suppress only a plain binding, never copy/copy_desc or a computed expression.
                boolean stream=(key.equals("ib")||key.matches("vb[012]"))&&
                    line.substring(eq+1).trim().matches("(?:ref\\s+)?resource[^$*=]*");
                refs(line,ns,stream?streams:uses);
            }
        }
        Set<String> reachable(){
            for(String ns:dynamic)for(String key:edges.keySet())if(key.startsWith("resource\\"+ns+"\\")||ns.isEmpty())roots.add(key);
            ArrayDeque<String> packedPending=new ArrayDeque<>(modelCalls);
            while(!packedPending.isEmpty()){
                String ref=packedPending.removeFirst();
                if(!ref.startsWith("commandlist")){roots.add(ref);continue;}
                for(String target:edges.getOrDefault(ref,Collections.emptySet()))
                    if(modelCalls.add(target))packedPending.add(target);
            }
            // An ordinary entry point (e.g. Present) can also call the same list.
            // Its traversal must retain the original VB/IB in addition to the packed model.
            ArrayDeque<String> pending=new ArrayDeque<>(roots);
            while(!pending.isEmpty()){
                String ref=pending.removeFirst();
                for(String target:edges.getOrDefault(ref,Collections.emptySet()))if(roots.add(target))pending.add(target);
                for(String target:commandStreams.getOrDefault(ref,Collections.emptySet()))if(roots.add(target))pending.add(target);
            }
            roots.addAll(modelCalls);
            return roots;
        }
    }

    static String digest(File file)throws Exception{
        java.security.MessageDigest hash=java.security.MessageDigest.getInstance("SHA-256");
        byte[] chunk=new byte[65536];
        try(java.io.InputStream input=Files.newInputStream(file.toPath())){
            for(int n;(n=input.read(chunk))!=-1;)hash.update(chunk,0,n);
        }
        StringBuilder hex=new StringBuilder(64);
        for(byte b:hash.digest())hex.append(Integer.toHexString(256+(b&255)).substring(1));
        return hex.toString();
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
            if(lower(value.trim()).matches("(rw)?(structured|byteaddress|raw)?buffer"))declared.add(section);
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
        Set<String> needed=null;
        if(sharedIni&&doc.get("packedHashes") instanceof List){
            Dependencies graph=new Dependencies();
            for(Object hash:(List<?>)doc.get("packedHashes"))graph.packed.add(lower(hash.toString()));
            Object inputs=doc.remove("packedInputs");
            if(inputs instanceof List)for(Object hash:(List<?>)inputs)graph.inputs.add(lower(hash.toString()));
            for(Map.Entry<File,String> src:ini.sources.entrySet())
                graph.add(src.getValue(),ModelConverter.logicNamespace(root,src.getKey(),src.getValue()),false);
            needed=graph.reachable();
        }
        Map<String,Integer> rows=new HashMap<>();
        for(int i=0;i<resources.size();i++)rows.put((String)((Map<?,?>)resources.get(i)).get("name"),i);
        for(Map.Entry<File,String> source:ini.sources.entrySet()){
            File file=source.getKey();
            boolean primary=!component&&file.equals(entry.getCanonicalFile());
            Set<String> warnings=new LinkedHashSet<>();
            diagnose(file,source.getValue(),warnings);
            for(String warning:warnings)log.append(warning).append('\n');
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
                if(eq>0&&primary){
                    String target=lower(line.substring(0,eq).trim()).replaceFirst("^(pre|post)\\s+","");
                    if(target.startsWith("resource"))ini.runtimeTargets.add(target);
                }
                if(eq>=0&&shaderSection(section)){
                    if(needed==null||needed.contains(qualified(section,ns)))ini.shaderLine(file,ns,section,line,eq);
                    continue;
                }
                if(!section.startsWith("resource")||eq<0||!line.substring(0,eq).trim().equalsIgnoreCase("filename")||!seen.add(section))continue;
                String path=line.substring(eq+1).replace("\"","").trim();
                boolean geometry=geometryAsset(path)||fileBuffers.contains(section);
                if(!geometry&&!ConversionTextures.supported(path))continue;
                String resource=ns.isEmpty()?section:"resource\\"+lower(ns)+"\\"+section.substring(8);
                if(needed!=null&&!needed.contains(resource))continue;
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
    boolean assignedAtRuntime(String name) { return runtimeTargets.contains(lower(name)); }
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
            // Explicit includes outside the recursive list follow that list.
            for(int j=0;j<written.size();j++)if(!order.contains(j))order.add(j);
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
            Map<String,Integer> stored=new HashMap<>();
            Files.createDirectory(new File(dir,"buffers").toPath());
            for(Map.Entry<String,File> entry:buffers.entrySet()){
                File source=entry.getValue();
                long size=source.length();
                if(size<=0||size>(16L<<20)){
                    log.append("INI 缓冲区超出导入预算或为空：").append(entry.getKey()).append('\n');
                    continue;
                }
                String digest=digest(source);
                Integer prior=stored.get(digest);
                if(prior!=null){
                    assets.add(Json.of("resource",entry.getKey(),"file","buffers/"+prior+".bin","bytes",size,"storageIndex",prior));
                    continue;
                }
                Json.check(bytes+size<=(32L<<20),"独立 Buffer 唯一数据超过 32 MiB："+entry.getKey());
                stored.put(digest,assets.size());
                String file="buffers/"+assets.size()+".bin";
                File target=new File(dir,file);
                Files.copy(source.toPath(),target.toPath());
                Json.check(target.length()==size,"INI 缓冲区复制时发生变化："+source.getName());
                assets.add(Json.of("resource",entry.getKey(),"file",file,"bytes",size));
                bytes+=size;
            }
            if(!assets.isEmpty()){
                manifest.put("gpuBuffers",assets);
                log.append("Vulkan 原始 INI：保留 ").append(assets.size()).append(" 个独立缓冲区，实际文件 ").append(stored.size()).append(" 个，共 ").append(bytes).append(" 字节\n");
            }
        }
    }

    private void shaderLine(File ini,String namespace,String section,String line,int eq)throws Exception{
        String stage=lower(line.substring(0,eq).trim());
        if(!stage.equals("vs")&&!stage.equals("ps")&&!stage.equals("cs")&&!stage.equals("gs"))return;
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
        writeModelStages(root,shared,managed,inis,sources,namespaces,out,manifest,log,Collections.emptySet());
    }

    static void writeModelStages(File root,File shared,File managed,List<File> inis,List<String> sources,List<String> namespaces,
                                 File out,Map<String,Object> manifest,StringBuilder log,Set<File> bundleMeshes)throws Exception{
        TextureIni program=new TextureIni(root);
        program.managedIncludes=managed;
        if(shared!=null){
            program.libraryIncludes=new File(shared,"Libraries");
            program.bundledIncludes=new File(shared,BundledLibraries.DIR+"/sources/Libraries");
        }
        program.readModelResources(inis,sources,namespaces,log,manifest.get("passes"),bundleMeshes);
        if(!program.shaders.isEmpty()||!program.shaderErrors.isEmpty())program.writeShaders(out,manifest,log);
        program.writeBuffers(out,manifest,log);
    }

    private void readModelResources(List<File> inis,List<String> sources,List<String> namespaces,StringBuilder log,Object passes,Set<File> bundleMeshes)throws Exception{
        Set<String> needed=null;
        if(inis.size()>1||passes instanceof List){
            Dependencies graph=new Dependencies();
            graph.packedInputs(passes);
            for(int i=0;i<inis.size();i++)graph.add(sources.get(i),namespaces.get(i),bundleMeshes.contains(inis.get(i).getCanonicalFile()));
            needed=graph.reachable();
        }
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
                if(log!=null&&eq>=0&&shaderSection(section)&&(needed==null||needed.contains(qualified(section,ns))))
                    shaderLine(inis.get(i),ns,section,line,eq);
                if(eq<0||!section.startsWith("resource")||!line.substring(0,eq).trim().equalsIgnoreCase("filename"))continue;
                String path=line.substring(eq+1).replace("\"","").trim();
                if(!declaredBuffers.contains(section)&&!geometryAsset(path))continue;
                try{
                    File source=resolve(inis.get(i),path);
                    if(source.isFile()&&source.length()>0&&source.length()<=(16L<<20)){
                        String key=ns.isEmpty()?section:"resource\\"+lower(ns)+"\\"+section.substring(8);
                        if(needed==null||needed.contains(key))buffers.putIfAbsent(key,source);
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
        program.readModelResources(inis,sources,namespaces,null,null,Collections.emptySet());
        final char[] hex="0123456789abcdef".toCharArray();
        long remaining=1L<<20;
        for(Map.Entry<String,File> entry:program.buffers.entrySet()){
            File file=entry.getValue();
            long size=file.length();
            if(size<4||size>65536||size>remaining)continue;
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
                        stage.getKey().equals("vs")?0:stage.getKey().equals("ps")?1:stage.getKey().equals("cs")?2:3);
                    Json.check(code!=null&&code.length>=20&&code.length%4==0&&bytes+code.length<=(16L<<20),"SPIR-V 大小无效");
                    String file="shaders/"+stages.size()+".spv";
                    Files.createDirectories(new File(dir,"shaders").toPath());
                    Files.write(new File(dir,file).toPath(),code);
                    java.util.zip.CRC32 crc=new java.util.zip.CRC32();
                    crc.update(code);
                    Map<String,Object> output=Json.of("section",section.getKey(),"stage",stage.getKey(),"file",file,"bytes",code.length,"crc32",crc.getValue());
                    if(stage.getKey().equals("vs")||stage.getKey().equals("gs")){
                        try(DataInputStream source=new DataInputStream(Files.newInputStream(stage.getValue().toPath()))){
                            if(source.readInt()!=0x03022307)output.put("positiveViewport",true);
                        }
                    }
                    stages.add(output);
                    bytes+=code.length;
                }catch(Exception|LinkageError e){
                    String message=String.valueOf(e.getMessage());
                    shaderErrors.add(label+"："+message.substring(0,Math.min(1500,message.length())));
                }
            }
        }
        if(!stages.isEmpty())log.append("vulkan-shader-compiled ").append(stages.size()).append(" 个阶段，").append(bytes).append(" 字节\n");
        manifest.put("gpuShaderVersion",1);
        manifest.put("gpuShaders",stages);
        if(!shaderErrors.isEmpty())manifest.put("gpuShaderErrors",shaderErrors);
        for(String error:shaderErrors)log.append("vulkan-shader-unsupported ").append(error).append('\n');
    }
    private static String directory(File path) { return path!=null&&path.isDirectory()?path.getAbsolutePath():null; }
}
