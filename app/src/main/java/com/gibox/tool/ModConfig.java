package com.gibox.tool;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.*;
import java.util.regex.Pattern;

/** Select geometry by its statements, not by an INI's name or the number of INIs in a directory. */
final class ModConfig {
    private ModConfig() {}
    private static final Pattern OVERRIDE = Pattern.compile("(?im)^\\s*\\[(?:textureoverride|shaderoverride)");
    private static final Pattern DRAW = Pattern.compile("(?i)^(?:drawindexed(?:instanced)?\\s*=|run\\s*=\\s*commandlist\\\\texfx\\\\(?:component|c)(?:\\.[01])?\\s*$).*");
    // Same order as ParseIniFilesRecursive: files first, then subtrees.
    private static final Comparator<File> PC_ORDER=Comparator.comparing(File::getName,String.CASE_INSENSITIVE_ORDER)
        .thenComparing(File::getName);
    private static boolean enabled(File file){
        String name=file.getName().toLowerCase(Locale.ROOT);
        return !name.startsWith("disabled")&&!name.startsWith(".")&&!name.equals("desktop.ini")
            &&!Files.isSymbolicLink(file.toPath());
    }
    static List<File> inis(File dir) {
        File[] files=dir.listFiles(f->enabled(f)&&f.isFile()&&f.getName().toLowerCase(Locale.ROOT).endsWith(".ini"));
        List<File> out=new ArrayList<>();
        if(files!=null)Collections.addAll(out,files);
        out.sort(PC_ORDER);return out;
    }
    private static final Pattern DIVIDER=Pattern.compile("(?m)^[ \\t]*-{3,}[ \\t]*$");
    private static final Pattern FILE_SECTION=Pattern.compile(
        "(?im)^\\h*\\[([a-z0-9_]+)]\\h*\\R(?:\\h*\\R)*\\h*filename\\h*=\\h*\"?([a-z0-9_]+)\\.(?:dds|png|jpe?g)\"?\\h*$");
    // Normalize only the conversion copy. A typo in a section prefix can
    // be recovered only when both a direct reference and the filename
    // independently identify one otherwise undeclared image resource.
    static String conversionSource(String source){
        if(source.contains("---"))source=DIVIDER.matcher(source).replaceAll(";");
        java.util.regex.Matcher file=FILE_SECTION.matcher(source);
        Map<String,Integer> candidates=new HashMap<>();
        String prefix="resource";
        while(file.find()){
            String name=file.group(1).toLowerCase(Locale.ROOT),stem=file.group(2).toLowerCase(Locale.ROOT);
            if(name.length()!=prefix.length()-1+stem.length()||!name.endsWith(stem))continue;
            for(int k=0;k<prefix.length();k++){
                if(!name.equals(prefix.substring(0,k)+prefix.substring(k+1)+stem))continue;
                candidates.merge(prefix+stem,file.start(1),(a,b)->-1);break;
            }
        }
        if(candidates.isEmpty())return source;
        Set<String> references=new HashSet<>(),defined=new HashSet<>();
        for(String raw:source.split("\\R")){
            String line=ModelConverter.clean(raw).toLowerCase(Locale.ROOT);
            if(line.startsWith("[")&&line.endsWith("]"))defined.add(line.substring(1,line.length()-1).trim());
            int eq=line.indexOf('=');
            if(eq>0&&line.substring(0,eq).trim().matches("this|ps-t[0-9]+"))
                references.add(line.substring(eq+1).trim().replaceFirst("^ref\\s+",""));
        }
        StringBuilder copy=new StringBuilder(source);
        TreeMap<Integer,String> edits=new TreeMap<>(Collections.reverseOrder());
        candidates.forEach((key,at)->{
            if(at>=0&&references.contains(key)&&!defined.contains(key))edits.put(at,key);
        });
        edits.forEach((at,key)->copy.replace(at,at+key.length()-1,key));
        return copy.toString();
    }
    private static final Pattern STREAM_COPY=Pattern.compile("(?im)^\\h*resource\\w+\\h*=\\h*copy\\h+so[0-9]+\\h*(?:;.*)?$");
    private static boolean materialCall(String target,Map<String,List<String>> calls){
        if(ModelConverter.isMaterialCall(target))return true;
        List<String> lines=calls.get(target);
        if(lines==null)return false;
        for(String line:lines){
            if(line.isEmpty()||line.startsWith("if ")||line.startsWith("elif ")||line.startsWith("else ")||
               line.equals("else")||line.equals("endif"))continue;
            String[] a=ModelConverter.kv(line);
            if(a==null)return false;
            if(a[0].equals("run")){
                if(!ModelConverter.isMaterialCall(a[1]))return false;
            }else if(!a[0].matches("ps-t[0-9]+|resource\\\\gimi\\\\(diffuse|normalmap|lightmap)"))return false;
        }
        return true;
    }
    // A file-backed Blend draw followed by copy so0 produces a skinned VB,
    // not another rest buffer. Lower a read-only indexed tail onto its owner
    // only when the IB, Blend and Texcoord all identify that same pass.
    private static final class StreamPass {
        int start,end;
        String name,hash="",ib="",vb0="",vb1="",draw="";
        List<String> lines=new ArrayList<>();
        StreamPass(int index,String title){start=index;name=title;}
        void add(String line){
            if(line.isEmpty())return;
            lines.add(line);
            String[] kv=ModelConverter.kv(line);
            if(kv==null)return;
            switch(kv[0]){
                case "hash":hash=kv[1];break;
                case "ib":ib=ib.isEmpty()?kv[1]:"?";break;
                case "vb0":vb0=kv[1];break;
                case "vb1":vb1=kv[1];break;
                case "draw":draw=kv[1];break;
            }
        }
    }
    private static String streamTail(File root,String[] lines,int tail,int end,int copy,Map<String,String[]> skin,Map<Integer,String> additions){
        if(skin.isEmpty())return null;
        List<StreamPass> passes=new ArrayList<>();
        Map<String,Map<String,String>> resources=new HashMap<>();
        Map<String,String> resource=null;
        StreamPass current=null,writer=null,reader=null;
        for(int i=0;i<lines.length;i++){
            String l=ModelConverter.clean(lines[i]).toLowerCase(Locale.ROOT);
            if(l.startsWith("[")){
                if(current!=null)current.end=i;
                resource=null;
                if(!l.endsWith("]"))return null;
                if(l.startsWith("[resource")){
                    resource=new HashMap<>();
                    if(resources.put(l.substring(1,l.length()-1),resource)!=null)return null;
                }
                current=l.startsWith("[textureoverride")?new StreamPass(i,l.substring(16,l.length()-1)):null;
                if(current!=null)passes.add(current);
            }else if(current!=null){
                if(i==copy)writer=current;
                if(i==tail)reader=current;
                if(i<tail||i>=end)current.add(l);
            }else if(resource!=null){
                String[] pair=ModelConverter.kv(ModelConverter.clean(lines[i]));
                if(pair!=null)resource.putIfAbsent(pair[0],pair[1]);
            }
        }
        if(current!=null)current.end=lines.length;
        if(writer==null||reader==null||writer==reader||!writer.draw.matches("[1-9][0-9]*\\s*,\\s*0")||
           !writer.vb1.startsWith("resource")||!writer.lines.get(writer.lines.size()-1).matches("resource\\w+\\s*=\\s*copy\\s+so0")||
           writer.lines.size()!=5||!writer.lines.get(3).matches("draw\\s*=.*")||
           writer.lines.stream().noneMatch(l->l.matches("handling\\s*=\\s*skip")))return null;
        String saved=ModelConverter.kv(ModelConverter.clean(lines[tail]).toLowerCase(Locale.ROOT))[1],uv="",ib="";
        StringBuilder calls=new StringBuilder();
        for(int i=tail;i<end;i++){
            String l=ModelConverter.clean(lines[i]).toLowerCase(Locale.ROOT);
            if(l.isEmpty())continue;
            String[] pair=ModelConverter.kv(l);
            if(pair!=null&&pair[0].matches("vb[0-9]+|ib")){
                if(calls.length()!=0)return null;
                if(pair[0].equals("ib")&&ib.isEmpty())ib=pair[1];
                else if(pair[0].equals("vb1")&&uv.isEmpty())uv=pair[1];
                else if(!pair[0].matches("vb[023]")||!saved.equals(pair[1]))return null;
            }else calls.append(lines[i]).append('\n');
        }
        if(uv.isEmpty()||ib.isEmpty())return null;
        StreamPass owner=null,trigger=null;
        String[] nativeInputs=skin.get(reader.hash);
        for(StreamPass pass:passes){
            if(pass!=reader&&ib.equals(pass.ib)){
                if(owner!=null)return null;
                owner=pass;
            }
            if(!pass.vb0.startsWith("resource")||!pass.ib.isEmpty())continue;
            if(nativeInputs!=null?nativeInputs.length==0||!pass.hash.equals(nativeInputs[0]):
               !pass.name.endsWith("position")||!reader.name.startsWith(pass.name.substring(0,pass.name.length()-8)))continue;
            if(trigger!=null)return null;
            trigger=pass;
        }
        if(owner==null||trigger==null||owner.start<tail&&owner.end>tail)return null;
        String[] inputs=skin.get(owner.hash);
        if(inputs==null||inputs.length<3||inputs[0]==null||!writer.hash.equals(inputs[1])||inputs[2]==null||inputs[2].isEmpty())return null;
        String position=null;int tex=0;
        for(StreamPass pass:passes){
            if(inputs[0].equals(pass.hash)&&!pass.vb0.isEmpty()){
                if(position!=null)return null;
                position=pass.vb0;
            }
            if(inputs[2].equals(pass.hash)&&uv.equals(pass.vb1))tex++;
        }
        if(position==null||tex!=1||!resources.containsKey(saved)||!"40".equals(resources.get(saved).get("stride")))return null;
        try{
            int count=Integer.parseInt(writer.draw.split(",")[0].trim());
            for(String id:new String[]{position,writer.vb1,uv}){
                Map<String,String> def=resources.get(id);
                if(def==null||!def.containsKey("filename")||!"buffer".equalsIgnoreCase(def.get("type")))return null;
                int stride=Integer.parseInt(def.getOrDefault("stride","0"));
                if(stride<=0||(id.equals(position)&&stride!=40)||(id.equals(writer.vb1)&&stride!=32))return null;
                File data=ModelConverter.inside(root,def.get("filename"));
                if(!data.isFile()||data.length()!=(long)stride*count)return null;
            }
        }catch(Exception invalid){return null;}
        // The owner must already use the same form discriminator. Never
        // invent an object identity from the most recently observed draw.
        String guard=null;
        for(String l:trigger.lines){
            if(l.startsWith("if "))return null;
            if(!l.matches("\\$\\w+\\s*=\\s*\\d+"))continue;
            String cond=l.replace("=","==").replaceAll("\\s+","");
            if(owner.lines.stream().noneMatch(s->s.replaceAll("\\s+","").equals("if"+cond)))continue;
            if(guard!=null)return null;
            guard=cond;
        }
        if(guard==null)return null;
        // Replay the caller's material setup, never its draws or variable writes.
        StringBuilder prefix=new StringBuilder();
        boolean setup=false,material=false;int nested=0;
        for(String l:reader.lines){
            if(l.startsWith("ib ")||l.startsWith("ib=")){setup=true;continue;}
            if(!setup)continue;
            String[] command=ModelConverter.kv(l);
            if(command!=null&&command[0].equals("run")&&ModelConverter.isMaterialCall(command[1])){
                if(nested!=0)return null;
                material=true;prefix.append(l).append('\n');break;
            }
            if(l.startsWith("if "))nested++;
            if(l.equals("endif")&&--nested<0)return null;
            if(!l.matches("ps-t[0-9]+\\s*=.*|if .*|elif .*|else|endif"))return null;
            prefix.append(l).append('\n');
        }
        if(!material)return null;
        additions.merge(owner.end,"\nif "+guard+"\n"+prefix+calls+"endif\n",String::concat);
        return owner.hash;
    }
    // Keep PC stream-output buffers distinct from file-backed VB inputs. A
    // post-skin SO view cannot be replayed as a second unskinned position stream.
    // Isolate only an unconditional tail following a self-contained indexed draw.
    private static String streamFallback(File root,String source,Set<String> notes,Map<String,String[]> skin){
        Map<Integer,String> additions=new HashMap<>();
        if(!STREAM_COPY.matcher(source).find())return source;
        Map<String,List<String>> calls=new HashMap<>();
        String[] lines=source.split("\\r?\\n",-1);
        Map<String,Integer> copies=new HashMap<>();
        Set<String> declared=new HashSet<>(),written=new HashSet<>(),invalid=new HashSet<>();
        String section="";
        for(int i=0;i<lines.length;i++){
            String line=ModelConverter.clean(lines[i]).toLowerCase(Locale.ROOT);
            if(line.startsWith("[")&&line.endsWith("]")){
                section=line.substring(1,line.length()-1).trim();declared.add(section);
                if(section.startsWith("include"))return source;
                continue;
            }
            if(section.startsWith("commandlist"))calls.computeIfAbsent(section,k->new ArrayList<>()).add(line);
            int at=line.indexOf('=');
            if(at<1)continue;
            String key=line.substring(0,at).trim(),value=line.substring(at+1).trim();
            if(key.equals("filename"))invalid.add(section);
            if(!key.startsWith("resource"))continue;
            if(!written.add(key))invalid.add(key);
            if(section.startsWith("textureoverride")&&value.matches("copy\\s+so[0-9]+"))copies.put(key,i);
        }
        copies.keySet().retainAll(declared);copies.keySet().removeAll(invalid);
        if(copies.isEmpty())return source;
        Set<String> used=new HashSet<>();
        int depth=0,tail=-1;
        boolean indexed=false,tailDraw=false;
        for(int i=0;i<=lines.length;i++){
            String line=i==lines.length?"[end]":ModelConverter.clean(lines[i]).toLowerCase(Locale.ROOT);
            if(line.startsWith("[")){
                if(tail>=0){
                    if(depth!=0||!tailDraw)return source;
                    String key=ModelConverter.kv(ModelConverter.clean(lines[tail]).toLowerCase(Locale.ROOT))[1];
                    String owner=streamTail(root,lines,tail,i,copies.get(key),skin,additions);
                    if(notes!=null)notes.add(owner==null?key+" 依赖 PC 蒙皮输出，跳过引用它的附加绘制":key+"：复用蒙皮输出绘制附加几何 IB "+owner);
                    Arrays.fill(lines,tail,i,"");
                }
                section=line;depth=0;tail=-1;indexed=false;tailDraw=false;
                continue;
            }
            if(!section.startsWith("[textureoverride"))continue;
            if(line.startsWith("if ")){depth++;continue;}
            if(line.equals("endif")){depth=Math.max(0,depth-1);continue;}
            if(line.startsWith("elif ")||line.startsWith("else "))continue;
            int at=line.indexOf('=');
            if(at<1)continue;
            String key=line.substring(0,at).trim(),value=line.substring(at+1).trim();
            if(key.startsWith("drawindexed")){
                if(tail>=0)tailDraw=true;
                else indexed=true;
            }
            if(tail>=0&&key.equals("run")&&!materialCall(value,calls))return source;
            if(key.equals("vb0")){
                if(tail>=0)return source;
                if(!copies.containsKey(value))continue;
                if(!indexed||depth!=0)return source;
                used.add(value);tail=i;
            }
            if(tail>=0&&!key.matches("vb[0-9]+|ib|ps-t[0-9]+|drawindexed(?:instanced)?|run"))return source;
        }
        if(used.isEmpty())return source;
        for(String name:used){
            lines[copies.get(name)]="";
        }
        // Only discard an unresolved PS write if it would overwrite an
        // earlier local binding. Never drop explicit namespaced references.
        Set<String> bound=new HashSet<>();
        for(int i=0;i<lines.length;i++){
            String line=ModelConverter.clean(lines[i]).toLowerCase(Locale.ROOT);
            if(line.startsWith("[")){section=line;bound.clear();continue;}
            if(!section.startsWith("[textureoverride")||!line.matches("ps-t[0-9]+\\s*=\\s*resource\\w+"))continue;
            String name=line.substring(line.indexOf('=')+1).trim(),slot=line.substring(0,line.indexOf('=')).trim();
            if(declared.contains(name))bound.add(slot);
            else if(bound.contains(slot)&&!written.contains(name)){
                if(notes!=null)notes.add("未声明 "+name+"，保留原贴图绑定");
                lines[i]="";
            }
        }
        for(Map.Entry<Integer,String> entry:additions.entrySet())lines[entry.getKey()-1]+=entry.getValue();
        return String.join("\n",lines);
    }
    static final int MAX_INI_BYTES = 4 << 20;
    static String source(File file) {return source(file,null);}
    static String source(File file,Set<String> notes) {return source(file,notes,Collections.emptyMap());}
    static String source(File file,Set<String> notes,Map<String,String[]> skin) {
        try {
            if (file.length() > MAX_INI_BYTES) throw new IllegalArgumentException("INI 文件过大：" + file);
            return streamFallback(file.getParentFile(),conversionSource(new String(Files.readAllBytes(file.toPath()), StandardCharsets.UTF_8).replace("\uFEFF", "")),notes,skin);
        } catch (IOException e) { throw new IllegalArgumentException("无法读取 INI：" + file, e); }
    }
    static boolean geometry(File file) {
        boolean vertex = false, draw = false; String section = "";
        for (String raw : source(file).split("\\r?\\n")) {
            int comment = raw.indexOf(';'); String l = (comment < 0 ? raw : raw.substring(0, comment)).trim();
            if (l.startsWith("[") && l.endsWith("]")) section = l.substring(1, l.length() - 1).toLowerCase(Locale.ROOT);
            else if (section.startsWith("textureoverride") || section.startsWith("commandlist")) {
                l=l.replaceFirst("(?i)^(?:pre|post)\\s+","");
                int equals=l.indexOf('=');
                if(equals<0)continue;
                String key=l.substring(0,equals).trim().toLowerCase(Locale.ROOT);
                if((key.equals("ib")||key.matches("vb[0-9]+"))&&ModelConverter.bindingSource(l.substring(equals+1)).startsWith("resource")){
                    if(key.equals("ib"))return true;
                    vertex=true;
                }
                draw |= DRAW.matcher(l).matches();
            }
        }
        return vertex && draw;
    }
    /** The schemes to offer: every model INI XXMI would load, then the ones a mod ships switched off in a "disabled"
     *  folder (a common way to package an alternative), except exact copies of one already listed. Picking one of
     *  those stands for switching it on and the others off, as a PC user would. A file named "DISABLED..." is not
     *  offered: that is how old versions and backups are kept. */
    static List<File> schemeInis(File dir) {
        List<File> out = geometryInis(dir); Set<String> seen = new HashSet<>(); for (File f : out) seen.add(source(f));
        int active = out.size();
        List<File> off = new ArrayList<>(); disabled(dir, off, 0, false);
        for (File f : off) if (geometry(f) && seen.add(source(f))) out.add(f);
        if (active > 1 && active == out.size() && separateMeshes(out)) return Collections.emptyList();
        if (active > 1 && active == out.size() && ModLibrary.overrides(dir).getOrDefault("ini", "").isEmpty()
                && ModelConverter.sharedGeometrySelector(out)) return Collections.emptyList();
        return out;
    }
    /** Where a scheme sits once switched on: a switched-off one (its file, or a folder on its path, named "disabled...")
     *  is moved out of the switched-off folder by a PC user, so its paths are relative to the folder that holds that
     *  folder (to its own folder for a "DISABLED x.ini" file). */
    static File switchedOn(File mod, File ini) {
        try { File root = mod.getCanonicalFile(), f = ini.getCanonicalFile(), on = f.getParentFile();
            for (File d = f.getParentFile(); d != null && !d.equals(root) && d.getPath().startsWith(root.getPath()); d = d.getParentFile())
                if (d.getName().toLowerCase(Locale.ROOT).startsWith("disabled")) on = d.getParentFile();
            return on;
        } catch (IOException e) { return ini.getParentFile(); }
    }
    private static void disabled(File dir, List<File> out, int depth, boolean under) {
        File[] all = dir.listFiles(); if (all == null || depth > 4) return; Arrays.sort(all, PC_ORDER);
        for (File f : all) { String n = f.getName().toLowerCase(Locale.ROOT); if (n.startsWith(".") || n.equals("desktop.ini") || Files.isSymbolicLink(f.toPath())) continue;
            if (f.isDirectory()) disabled(f, out, depth + 1, under || n.startsWith("disabled")); else if (under && !n.startsWith("disabled") && n.endsWith(".ini")) out.add(f); }
    }
    /** Geometry contributors, in recursive load order. */
    static List<File> geometryInis(File dir) { List<File> out = new ArrayList<>(); for (File f : allInis(dir)) if (geometry(f)) out.add(f); return out; }
    /** The scheme's path as stored in modelswap.txt ("ini"): relative to the mod folder, with forward slashes. */
    static String relative(File dir, File ini) { return dir.toPath().toAbsolutePath().normalize().relativize(ini.toPath().toAbsolutePath().normalize()).toString().replace('\\', '/'); }
    /** Both arguments are canonical. Bind mounts can still give the same directory two names. */
    static String relativeInside(File root, File target) throws IOException {
        if (target.toPath().startsWith(root.toPath())) return root.toPath().relativize(target.toPath()).toString();
        for (File dir = target; dir != null; dir = dir.getParentFile()) {
            if (dir.isDirectory() && Files.isSameFile(root.toPath(), dir.toPath())) {
                return dir.toPath().relativize(target.toPath()).toString();
            }
        }
        return null;
    }
    /** A stored scheme, only if it is still a model INI inside dir. */
    static File scheme(File dir, String rel) {
        if (rel == null || rel.isEmpty() || rel.startsWith("/") || rel.contains("..")) return null;
        try {
            File f = new File(dir, rel).getCanonicalFile();
            String path = relativeInside(dir.getCanonicalFile(), f);
            if (path == null || !f.isFile() || !f.getName().toLowerCase(Locale.ROOT).endsWith(".ini") || !geometry(f)) return null;
            return new File(dir, path);
        } catch (IOException e) { return null; }
    }
    // A representative for metadata and single-file conversion only. The
    // importer packages all active contributors before taking the latter path.
    static File find(File dir,String rel) {
        File selected=scheme(dir,rel);
        return selected!=null?selected:find(dir);
    }
    private static File choose(List<File> files) {
        for(File f:files)if(geometry(f))return f;
        for(File f:files)if(OVERRIDE.matcher(source(f)).find())return f;
        if(files.isEmpty())throw new IllegalArgumentException("找不到 MOD 的 INI 文件");
        return files.get(0);
    }
    static File mainIni(File dir) { return choose(inis(dir)); }
    static File find(File dir) { return choose(allInis(dir)); }
    // A shared draw range is a conflict candidate only. Conditions and
    // priority are evaluated by the live INI engine, never by the picker.
    static String sharedRange(List<File> meshes){
        Set<String> seen=new HashSet<>();
        boolean complete=true;
        for(File file:meshes){
            Set<String> local=new LinkedHashSet<>();
            for(ModTargets.Rule rule:ModTargets.rules(file)){
                if(rule.first<0||rule.hash.isEmpty())continue;
                String range=rule.hash+"#"+rule.first;
                if(seen.contains(range))return range;
                local.add(range);
            }
            if(local.isEmpty())complete=false;
            seen.addAll(local);
        }
        return complete?null:"";
    }
    private static boolean separateMeshes(List<File> meshes){
        return meshes.size()>1&&sharedRange(meshes)==null;
    }
    static List<File> activeInis(File root) {
        List<File> files=allInis(root);
        String choice=ModLibrary.overrides(root).get("ini");
        if(choice==null||choice.isEmpty())return files;
        File selected=scheme(root,choice);
        if(selected==null)return files;
        if(files.contains(selected)){
            List<File> meshes=new ArrayList<>();
            for(File f:files)if(geometry(f))meshes.add(f);
            if(separateMeshes(meshes))return files;
        }
        files.removeIf(f->geometry(f)&&!relative(root,f).equals(choice));
        if(!files.contains(selected))files.add(selected);
        return files;
    }
    // A model may bind the matching texture view inside a local CommandList.
    // Walk reachable lists once without evaluating the author's conditions.
    static boolean standaloneTextures(ModelConverter.Ini ini) {
        Deque<String> pending=new ArrayDeque<>();
        Set<String> visited=new HashSet<>();
        for(String section:ini.sections.keySet())if(section.startsWith("textureoverride")){
            if(ModelConverter.standaloneFace(ini,ini.sections.get(section)))return true;
            pending.add(section);
        }
        while(!pending.isEmpty()){
            String name=pending.removeFirst();
            if(!visited.add(name))continue;
            ModelConverter.Section section=ini.sections.get(name);
            if(section==null)continue;
            for(String line:section.lines){
                int equals=line.indexOf('=');
                if(equals<0)continue;
                String key=line.substring(0,equals).trim().toLowerCase(Locale.ROOT).replaceFirst("^(?:pre|post)\\s+","");
                if(key.equals("this"))return true;
                if(key.equals("run")){
                    String target=line.substring(equals+1).trim().toLowerCase(Locale.ROOT);
                    if(target.startsWith("commandlist"))pending.add(target);
                }
            }
        }
        return false;
    }
    static boolean libraryOnly(File root) {
        List<File> files=allInis(root);
        if(files.isEmpty())return false;
        boolean exported=false;
        for(File file:files){
            String body=source(file);
            if(OVERRIDE.matcher(body).find()||Pattern.compile("(?im)^\\s*\\[(?:present|key[^\\]]*)\\]").matcher(body).find())return false;
            exported|=Pattern.compile("(?im)^\\s*namespace\\s*=").matcher(body).find()&&
                Pattern.compile("(?im)^\\s*\\[(?:commandlist|customshader|builtincustomshader|resource)").matcher(body).find();
        }
        return exported;
    }
    static boolean executable(File ini) {
        String body=source(ini);
        return OVERRIDE.matcher(body).find()||Pattern.compile(
            "(?im)^\\s*\\[(?:present|customshader[^\\]]*|builtincustomshader[^\\]]*)\\]").matcher(body).find();
    }
    static List<File> allInis(File dir) {
        if (!dir.isDirectory()) throw new IllegalArgumentException("不是文件夹：" + dir);
        List<File> files=new ArrayList<>();
        Deque<File> pending=new ArrayDeque<>();
        pending.push(dir);
        while(!pending.isEmpty()){
            File current=pending.pop();
            files.addAll(inis(current));
            File[] children=current.listFiles(f->f.isDirectory()&&enabled(f));
            if(children==null)continue;
            Arrays.sort(children,PC_ORDER.reversed());
            for(File child:children)pending.push(child);
        }
        return files;
    }
}
