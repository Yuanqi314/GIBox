package com.gibox.tool;

import java.io.*;
import java.nio.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.util.*;
import java.util.regex.*;

/**
 * INI/vertex-buffer converter. Output: one GIBox model folder
 * (format versions 2–4, read by model.hpp): model.json (manifest) + model.bin (every array on a 16-byte boundary, CRC-32 in
 * the manifest) + conversion.log. The runtime adds learned.json and bonemap-<part>.tsv.
 */
public final class ModelConverter {
    public interface TextureDecoder {
        byte[] decode(byte[] image) throws Exception;
        default File cacheRoot(){return null;}
        default boolean gpuAllowed(){return false;}
        default int compression(){return GpuTextures.DEFAULT_COMPRESSION;}
        default long availableBytes(){return Runtime.getRuntime().maxMemory();}
        default void background(){}
        default void convertFile(byte[] source,byte[] output,int[] options,int[] metadata)throws Exception{
            ConversionIO.texture(source,output,options,metadata);
        }
        default byte[] decodeModel(byte[] image, boolean linear, int colorSpace) throws Exception { return decode(image); }
        default byte[] packDdsBlocks(byte[] image) throws Exception { return null; }
        default byte[] encodeGpu(byte[] image,boolean dds,boolean linear,int color,int role,boolean flip,boolean circle,float aspect,int fit) throws Exception { return null; }
    }
    private static final int DDS_COLOR_DEFAULT=0,DDS_COLOR_LINEAR=1,DDS_COLOR_SRGB=2;
    private static void check(boolean ok,String message) { if(!ok) throw new IllegalArgumentException(message); }
    private static String lower(String s) { return s.toLowerCase(Locale.ROOT); }
    static String clean(String s) { int p=s.indexOf(';'); return (p<0?s:s.substring(0,p)).trim(); }
    private static byte[] read(File f) throws Exception { check(f.length()<=256L*1024*1024,"文件过大："+f); return Files.readAllBytes(f.toPath()); }
    private static ByteBuffer buf(byte[] a) { return ByteBuffer.wrap(a).order(ByteOrder.LITTLE_ENDIAN); }
    private static byte[] text(String s) { return s.getBytes(StandardCharsets.UTF_8); }
    private static void write(File d,String n,byte[] b)throws Exception { Files.write(new File(d,n).toPath(),b); }
    private static String safe(String s) { check(s.matches("[A-Za-z0-9_-]+"),"不支持的部件文件名："+s);return s; }
    /** inside() results of the conversion running (0.7.107: every assignment resolved every [Resource] again through
     *  canonical paths on disk, 4096 times over for Varka). Cleared when a conversion starts. */
    private static final Map<String,File> insideCache=new HashMap<>();
    static File inside(File root,String path)throws Exception {
        String key=root.getPath()+"\0"+path;synchronized(insideCache){File hit=insideCache.get(key);if(hit!=null)return hit;}
        File f=insideUncached(root,path);synchronized(insideCache){if(insideCache.size()>8192)insideCache.clear();insideCache.put(key,f);}return f;}
    private static String checkedRelative(File root,File target,String original)throws IOException {
        String relative=ModConfig.relativeInside(root,target);
        check(relative!=null,"资源超出 MOD 目录："+original);
        return relative;
    }
    private static String resourcePrefix(File root,File base)throws IOException {
        if(root.equals(base))return "";
        String path=checkedRelative(root.getCanonicalFile(),base.getCanonicalFile(),base.getPath());
        return path.isEmpty()?"":path+"/";
    }
    private static File insideUncached(File root,String path)throws Exception {
        path=path.replace('\\','/').replace("\"","");
        File canonicalRoot=root.getCanonicalFile(),f=new File(root,path).getCanonicalFile();
        String relative=checkedRelative(canonicalRoot,f,path);
        // PC archives commonly differ only in casing (TexCoord / Texcoord, Resources / resources). Resolve each
        // missing component uniquely; retain the canonical containment check, including after following symlinks.
        if(!f.exists()){
            File cursor=canonicalRoot;
            for(String part:relative.split("/")){
                File exact=new File(cursor,part);
                if(exact.exists()){cursor=exact;continue;}
                File[] hits=cursor.listFiles(x->x.getName().equalsIgnoreCase(part));
                check(hits==null||hits.length<=1,"资源大小写有歧义："+path);
                cursor=hits!=null&&hits.length==1?hits[0]:exact;
            }
            relative=checkedRelative(canonicalRoot,cursor.getCanonicalFile(),path);
        }
        check(!relative.isEmpty(),"资源超出 MOD 目录："+path);
        return new File(canonicalRoot,relative);
    }

    static final class Section { final String name;final List<String> lines=new ArrayList<>();
        // Only the flattened, offline packing view has these per-draw snapshots.
        List<Map<String,String>> materialSnapshots;
        Section(String n){name=n;} }
    static final class Ini {
        Set<File> bundleMeshes=Collections.emptySet();
        boolean resourceOnly,localConditions;
        int sampledSlots;
        Map<String,Integer> materialSlots;
        boolean runtimeTextureOverrides;
        boolean packingAlternates;
        final Map<String,Integer> liveTextures=new LinkedHashMap<>(),filterChannels=new LinkedHashMap<>();
        final Map<String,Map<String,String>> providerChoices=new LinkedHashMap<>();
        // Logical provider ID -> the one TextureOverride which writes both inputs.
        final Map<String,String> pairedTriggers=new HashMap<>();
        final Map<String,List<String>> providerGuards=new HashMap<>();
        boolean independentProviders,splitAttributes;
        String geometrySelector;
        int geometryValue;
        Boolean ordinarySkinCommands;
        Map<String,Integer> pcMatrixViews=Collections.emptyMap();
        Map<String,Integer> deviceBones=Collections.emptyMap();
        BoneReview review;
        Map<String,Resource> peerResources;
        String mainNamespace;
        Map<String,String[]> pcSkin = Collections.emptyMap();
        final Set<String> rigidHashes=new HashSet<>();
        final Map<String,Integer> auxiliaryDraws=new HashMap<>();
        final Map<String,int[]> materialLayouts=new HashMap<>();
        /** The 3DMigoto backend's draws per assignment (coreDraws); resolve uses them instead of the converter's own. */
        Map<Map<String,Integer>,List<Draw>> coreDraws=null;
        final List<Draw> runtimeDraws=new ArrayList<>();
        final Map<String,Set<String>> transparencyMaterialFields=new HashMap<>();
        final Map<String,Draw> transparencyPasses=new LinkedHashMap<>();
        final LinkedHashMap<String,Section> sections=new LinkedHashMap<>();
        final LinkedHashMap<String,Integer> vars=new LinkedHashMap<>();
        final LinkedHashMap<String,Double> numbers=new LinkedHashMap<>();
        final LinkedHashMap<String,TreeSet<Integer>> choices=new LinkedHashMap<>();
        final LinkedHashMap<String,TreeSet<Integer>> excludedChoices=new LinkedHashMap<>();
        final LinkedHashSet<String> compatibility=new LinkedHashSet<>();
        /** PC texture hash -> {IB hash, match_first_index, role} of the draws that bind it (pc-hashes.json; Options.pcTextures). */
        Map<String,List<String[]>> pcTextures=new HashMap<>();
        final File file;
        File shaderLibraryRoot,managedShaderLibraryRoot;
        private static void readSections(String iniSource,Map<String,Section> sections,Set<String> compatibility){
            List<Section> blocks=new ArrayList<>();
            Section current=null;for(String raw:iniSource.split("\\r?\\n")) {
                String l=clean(raw);if(l.isEmpty())continue;
                if(l.startsWith("[")){
                    // Keep section boundaries identical to migoto/ini.hpp. A missing
                    // bracket must not move the next hash into the preceding draw.
                    int end=l.indexOf(']');
                    if(end<0)end=l.length();
                    current=new Section(l.substring(1,end).trim());blocks.add(current);
                }
                else if(current!=null)current.lines.add(l);
            }
            for(Section s:blocks){String key=lower(s.name);Section previous=sections.get(key);
                if(previous==null)sections.put(key,s);
                else if(key.equals("present")||key.equals("constants")){
                    previous.lines.addAll(s.lines);
                    compatibility.add(key.equals("present")?"已合并重复 Present 段":"已合并重复 Constants 段");
                }
                else if(key.startsWith("key")&&previous.lines.equals(s.lines))compatibility.add("已忽略完全相同的重复按键段："+s.name);
                // 3DMigoto (IniHandler) parses only the first of two sections with one name and warns about the rest.
                else compatibility.add("重复的 INI 段 ["+s.name+"] 后面的段将被忽略");
            }
        }
        Ini(File root)throws Exception {this(root,null);}
        /** chosen: the INI scheme picked for a package with several model INIs; null picks the only one in root. */
        String source(File from){return from.equals(file)&&streamSource!=null?streamSource:ModConfig.source(from);}
        String streamSource;
        Ini(File root,File chosen)throws Exception {this(root,chosen,Collections.emptyMap());}
        Ini(File root,File chosen,Map<String,String[]> skin)throws Exception {
            file=chosen!=null?chosen:ModConfig.mainIni(root);
            String iniSource=ModConfig.source(file,compatibility,skin);
            if(!skin.isEmpty())streamSource=iniSource;
            TextureIni.diagnose(file,iniSource,compatibility);
            readSections(iniSource,sections,compatibility);
            Pattern decl=Pattern.compile("(?i)^(?:global\\s+)?(?:persist\\s+)?(\\$[a-z_][a-z0-9_]*)(?:\\s*=\\s*([+-]?(?:\\d+(?:\\.\\d*)?|\\.\\d+)(?:[eE][+-]?\\d+)?))?\\s*$");
            Pattern cmp=Pattern.compile("(\\$[A-Za-z_][A-Za-z0-9_]*)\\s*(?:===|!==|==|!=|<=|>=|<|>)\\s*(-?\\d+)(?![.\\w])");
            Pattern local=Pattern.compile("(?i)^(?:(?:pre|post)\\s+)?local\\s+(\\$[a-z_][a-z0-9_]*)\\s*(?:=|$)");
            Pattern variable=Pattern.compile("\\$[a-z_][a-z0-9_]*");
            Map<String,Integer> slotReads=new HashMap<>();
            Set<String> conditional=new HashSet<>();
            for(Section section:sections.values()){
                String name=lower(section.name);
                // A local can shadow a global and can read a live binding (e.g. ps-t0).
                // Only globals are candidates for the offline variant table.
                Deque<Set<String>> scopes=new ArrayDeque<>();
                scopes.push(new HashSet<>());
                for(String l:section.lines){
                    String line=lower(l);
                    boolean alternative=line.equals("else")||elseIfOffset(line)>0;
                    if((alternative||line.equals("endif"))&&scopes.size()>1)scopes.pop();
                    Matcher declaration=local.matcher(l);
                    if(declaration.find()){
                        scopes.peek().add(lower(declaration.group(1)));
                        String[] binding=kv(line);
                        if(binding!=null&&binding[1].matches("ps-t[0-2]"))slotReads.merge(name,1<<(binding[1].charAt(4)-'0'),(a,b)->a|b);
                    }
                    Matcher m=decl.matcher(l);
                    if(m.matches()&&(name.equals("constants")||name.equals("persist"))){
                        String v=lower(m.group(1));double n=m.group(2)==null?0:Double.parseDouble(m.group(2));
                        check(Double.isFinite(n),"变量初始值无效："+v);
                        if(name.equals("constants")&&numbers.containsKey(v))continue;
                        numbers.put(v,n);
                        if(n==Math.rint(n)&&n>=Integer.MIN_VALUE&&n<=Integer.MAX_VALUE){
                            vars.put(v,(int)n);choices.computeIfAbsent(v,k->new TreeSet<>()).add((int)n);
                        }
                    }
                    if(!name.equals("present")){
                        if(alternative||line.startsWith("if ")){
                            Matcher use=variable.matcher(line);
                            while(use.find()){
                                String v=use.group();
                                if(scopes.stream().anyMatch(scope->scope.contains(v)))conditional.add(name);
                            }
                        }
                        Matcher c=cmp.matcher(l);
                        while(c.find()){
                            String v=lower(c.group(1));
                            if(scopes.stream().noneMatch(scope->scope.contains(v)))
                                choices.computeIfAbsent(v,k->new TreeSet<>()).add(Integer.parseInt(c.group(2)));
                        }
                    }
                    if(alternative||line.startsWith("if "))scopes.push(new HashSet<>());
                    if(name.startsWith("key")){int eq=l.indexOf('=');if(eq>0&&l.substring(0,eq).trim().startsWith("$")){String v=lower(l.substring(0,eq).trim());for(String v0:l.substring(eq+1).split(","))if(v0.trim().matches("-?\\d+"))choices.computeIfAbsent(v,k->new TreeSet<>()).add(Integer.parseInt(v0.trim()));}}
                }
            }
            // Presentation and menu-only command lists do not affect draw packing.
            Deque<String> pending=new ArrayDeque<>();
            for(String name:sections.keySet())if(name.startsWith("textureoverride"))pending.add(name);
            Set<String> visited=new HashSet<>();
            while(!pending.isEmpty()){
                String name=pending.remove();
                if(!visited.add(name))continue;
                localConditions|=conditional.contains(name);
                sampledSlots|=slotReads.getOrDefault(name,0);
                for(String line:sections.get(name).lines){
                    String[] a=kv(line);
                    if(a!=null&&(a[0].equals("run")||a[0].equals("pre run"))){
                        String target=lower(a[1]);
                        if(target.startsWith("commandlist")&&sections.containsKey(target))pending.add(target);
                    }
                }
            }
            // Fractional parameters belong to the live expression evaluator, never the integer enumerator.
            choices.keySet().removeIf(v->numbers.containsKey(v)&&!vars.containsKey(v));
            for(String v:choices.keySet())check(vars.containsKey(v),"条件变量缺少初始值："+v);
            // A variable a key sets can only take the values the keys list (cycle, toggle, hold or activate), the value it
            // starts with, and literal values other sections assign to it. Constants that only appear in comparisons may
            // be old, disabled states or bounds; they must not add variants (Ayaka's key cycles $dress = 0,1,2, while old
            // ifs still test 3..7). A variable no key sets keeps the values its comparisons name.
            Map<String,TreeSet<Integer>> cycles=new LinkedHashMap<>();
            // Validate each column iteratively. A repeated regex group can overflow the
            // Java stack before a long cycle even reaches the style confirmation.
            for(Section s:sections.values())if(lower(s.name).startsWith("key"))
                for(String l:s.lines){
                    String[] a=kv(l);if(a==null||!vars.containsKey(a[0]))continue;
                    String[] cells=a[1].split(",",-1);
                    if(!Arrays.stream(cells).allMatch(cell->cell.trim().matches("-?\\d+")))continue;
                    TreeSet<Integer> values=cycles.computeIfAbsent(a[0],k->new TreeSet<>());
                    for(String cell:cells)values.add(Integer.parseInt(cell.trim()));
                }
            for(Section s:sections.values()){String n=lower(s.name);if(n.startsWith("key")||n.equals("constants"))continue;
                for(String l:s.lines){String[] a=kv(l);if(a!=null&&cycles.containsKey(a[0])&&a[1].matches("-?\\d+"))cycles.get(a[0]).add(Integer.parseInt(a[1]));}}
            for(Map.Entry<String,TreeSet<Integer>> e:cycles.entrySet()){
                e.getValue().add(vars.get(e.getKey())); // The declared initial state is reachable even outside the cycle.
                TreeSet<Integer> excluded=new TreeSet<>(choices.get(e.getKey()));excluded.removeAll(e.getValue());
                if(!excluded.isEmpty())excludedChoices.put(e.getKey(),excluded);
                choices.put(e.getKey(),e.getValue());
            }
        }
        Section section(String n) { Section s=sections.get(lower(n));check(s!=null,"缺少段："+n);return s; }
        final LinkedHashSet<String> external=new LinkedHashSet<>();
        /** External calls cannot bind this mod's buffers. Known texture-reference conventions are handled below. */
        Section run(String n) { Section s=sections.get(lower(n.trim()));if(s==null){check(lower(n.trim()).startsWith("commandlist")||customShaderName(n)&&n.contains("\\"),"缺少段："+n);external.add(n.trim());}return s; }
        /** if / else / endif lines 3DMigoto does not act on (CommandList.cpp): an endif, else or else if with no open
         *  if ("endif missing if": the line is dropped), and an if that never gets its endif with its else lines ("if
         *  missing endif": a no-op, the lines after it stay in the list and always run). */
        static Set<Integer> unmatchedLines(Section s){Set<Integer> out=new HashSet<>();Deque<List<Integer>> open=new ArrayDeque<>();
            for(int i=0;i<s.lines.size();i++){String a=lower(s.lines.get(i));
                if(a.startsWith("if ")){List<Integer> f=new ArrayList<>();f.add(i);open.push(f);}
                else if(elseIfOffset(a)>0||a.equals("else")){if(open.isEmpty())out.add(i);else open.peek().add(i);}
                else if(a.equals("endif")){if(open.isEmpty())out.add(i);else open.pop();}}
            for(List<Integer> f:open)out.addAll(f);
            return out;
        }
        Set<Integer> unmatched(Section s){
            Set<Integer> out=unmatchedLines(s);
            if(!out.isEmpty())compatibility.add("["+s.name+"] 的 if / endif 不成对 多余的 endif / else 将被忽略，缺 endif 的 if 不起作用（其后的行总是执行）");
            return out;}
        private final Map<String,Expr> expressions=new LinkedHashMap<>();
        Expr formula(String text){
            Expr compiled=expressions.get(text);
            if(compiled==null){
                compiled=new Expr(text,vars);
                if(expressions.size()>=256)expressions.clear();
                expressions.put(text,compiled);
            }
            return compiled;
        }
        float evaluate(String expression,Map<String,Integer> assignment){
            return formula(expression).eval(assignment,numbers);
        }
        List<String> active(Section s,Map<String,Integer> v){
            class Branch {boolean parent,taken,enabled,otherwise;Branch(boolean p,boolean e){parent=p;enabled=p&&e;taken=e;} }
            Deque<Branch> stack=new ArrayDeque<>();List<String> out=new ArrayList<>();boolean on=true;Set<Integer> skip=unmatched(s);
            for(int i=0;i<s.lines.size();i++){String l=s.lines.get(i),a=lower(l);
                if(skip.contains(i))continue;
                if(a.startsWith("if ")){boolean yes;try{yes=on&&evaluate(l.substring(3),v)!=0;}
                    // A condition on the clock or the game (time - $lastload < 1.5) cannot be evaluated here. When its
                    // whole block only sets variables, nothing the converter reads depends on it: the block is left out.
                    catch(IllegalArgumentException ex){int end=onlyAssigns(s.lines,i);if(end<0)throw ex;i=end;continue;}
                    Branch b=new Branch(on,yes);stack.push(b);on=b.enabled;}
                else if(elseIfOffset(a)>0){
                    check(!stack.isEmpty(),"elseif 缺少 if");Branch b=stack.peek();check(!b.otherwise,"elseif 位于 else 后");
                    // XXMI only visits the next condition through the false branch.
                    b.enabled=b.parent&&!b.taken&&evaluate(condition(a),v)!=0;
                    b.taken|=b.enabled;on=b.enabled;
                }
                else if(a.equals("else")){check(!stack.isEmpty(),"else 缺少 if");Branch b=stack.peek();check(!b.otherwise,"重复 else");b.otherwise=true;b.enabled=b.parent&&!b.taken;b.taken=true;on=b.enabled;}
                else if(a.equals("endif")){check(!stack.isEmpty(),"endif 缺少 if");stack.pop();on=stack.isEmpty()||stack.peek().enabled;}
                else if(on)out.add(l);
            }check(stack.isEmpty(),"if 未结束："+s.name);return out;
        }
        /** The endif of the if at line i when every line of its block sets a variable or is an if / else / endif of
         *  the same kind; -1 otherwise. */
        static int onlyAssigns(List<String> lines,int i){int depth=0;
            for(int k=i;k<lines.size();k++){String a=lower(lines.get(k)).trim();
                if(a.startsWith("if ")){depth++;continue;}if(a.equals("endif")){if(--depth==0)return k;continue;}
                if(a.equals("else")||elseIfOffset(a)>0)continue;
                if(!a.replaceFirst("^(pre|post)\\s+","").startsWith("$"))return -1;}
            return -1;}
        List<Map<String,Integer>> variants(boolean all){List<Map<String,Integer>> o=new ArrayList<>();o.add(new LinkedHashMap<>(vars));if(!all)return o;
            for(String k:vars.keySet()){List<Map<String,Integer>> next=new ArrayList<>();TreeSet<Integer> values=choices.get(k);if(values==null)continue;for(Map<String,Integer> a:o)for(int n:values){Map<String,Integer>b=new LinkedHashMap<>(a);b.put(k,n);next.add(b);check(next.size()<=32,"款式组合超过 32；请关闭枚举或简化变量");}o=next;}return o;
        }
    }
    // Parse through migoto/expr.hpp, just like the live command lists. Only
    // literal expressions retain their result across assignments.
    static final class Expr {
        final String source;
        final byte[] code;
        final String[] inputs;
        final Map<String,Integer> vars;
        final float constant;
        Expr(String expression,Map<String,Integer> vars){
            this.vars=vars;
            source=lower(expression.trim());
            code=text(source);
            try{
                byte[][] dependencies=ConversionIO.expressionInputs(code);
                inputs=new String[dependencies.length];
                for(int i=0;i<inputs.length;i++)inputs[i]=new String(dependencies[i],StandardCharsets.UTF_8);
            }catch(IllegalArgumentException invalid){
                throw new IllegalArgumentException("不支持的表达式："+source,invalid);
            }
            constant=inputs.length==0?evaluate(new float[0]):0;
        }
        private float evaluate(float[] values){
            try{return ConversionIO.expressionValue(code,values);}
            catch(IllegalArgumentException dynamic){
                throw new IllegalArgumentException("表达式需要运行时状态："+source,dynamic);
            }
        }
        float eval(){return eval(vars,Collections.emptyMap());}
        float eval(Map<String,Integer> values,Map<String,Double> defaults){
            if(inputs.length==0)return constant;
            float[] data=new float[inputs.length];
            for(int i=0;i<inputs.length;i++){
                Number value=values.get(inputs[i]);
                if(value==null)value=defaults.get(inputs[i]);
                if(value==null)throw new IllegalArgumentException("未知变量："+inputs[i]);
                data[i]=value.floatValue();
            }
            return evaluate(data);
        }
    }
    static final class Resource {
        File file;int stride;String format;int colorSpace;
        Resource(File f,int s,String t){file=f;stride=s;format=t;}
    }
    static final class Draw {String part,hash="",issuer="";Map<String,String> bindings;int count,start,base;
        Map<String,Object> layerFields;
        Draw(String p,Map<String,String>b,int c,int s){part=p;bindings=new LinkedHashMap<>(b);count=c;start=s;} }
    static String[] kv(String l){int p=l.indexOf('=');return p<0?null:new String[]{lower(l.substring(0,p).trim()),l.substring(p+1).trim()};}
    /** "this" is 3DMigoto's texture the override's hash names (GIMI's FaceHeadDiffuse writes "this = Resource..."). */
    private static boolean binding(String k){return k.equals("ib")||k.matches("vb[0-9]+")||k.matches("ps-t[0-9]+")||k.equals("this");}
    private static boolean unbound(String name){return name==null||name.equalsIgnoreCase("null");}
    static boolean nnFix(String name){return lower(name.trim()).equals("commandlist\\global\\orfix\\nnfix");}
    static boolean customShaderName(String name){
        String key=lower(name.trim());
        return key.startsWith("customshader")||key.startsWith("builtincustomshader");
    }
    private static boolean callsShader(Ini ini){
        for(Section section:ini.sections.values())for(String line:section.lines){
            String[] entry=kv(line);
            if(entry!=null&&(entry[0].equals("run")||entry[0].equals("pre run")||entry[0].equals("post run"))&&customShaderName(entry[1]))return true;
        }
        return false;
    }
    private static boolean texFxComponent(String name){return lower(name.trim()).matches("commandlist\\\\texfx\\\\(?:component(?:natlan)?|c(?:nat|n)?)(?:\\.[01])?");}
    private static boolean texFxTransparency(String name){return lower(name.trim()).matches("commandlist\\\\texfx\\\\(?:transparency(?:natlan)?|t(?:nat|n)?)(?:\\.[01])?");}
    private static boolean texFxArgument(String key){return key.matches("\\$\\\\texfx\\\\_[123]");}
    private static void componentDraw(Map<String,String> bindings,List<Draw> draws,String part){
        String prefix="$\\texfx\\"; // Namespace-qualified INI arguments, not local variant names.
        int count=Integer.parseInt(bindings.getOrDefault(prefix+"_1","0")),start=Integer.parseInt(bindings.getOrDefault(prefix+"_2","0"));
        int base=Integer.parseInt(bindings.getOrDefault(prefix+"_3","0"));
        check(count>=0&&start>=0,"TexFx Component 绘制参数无效："+part);
        if(count>0){Draw d=new Draw(part,bindings,count,start);d.base=base;d.issuer=part;d.bindings.put("compat:texfx-component","true");draws.add(d);}
        for(int i=1;i<=3;i++)bindings.remove(prefix+"_"+i);
    }
    // Captured input references are per application of a public material CommandList. These
    // names describe packed-model metadata, never extra Vulkan descriptor bindings.
    private static final Map<String,Map<String,String>> MATERIAL_CALLS=new LinkedHashMap<>();
    private static final Set<String> MATERIAL_FIELDS=new TreeSet<>();
    static {
        Map<String,String> orfix=new LinkedHashMap<>(),nn=new LinkedHashMap<>(),gimi=new LinkedHashMap<>();
        for(int i=0;i<4;i++)orfix.put("mat-or"+i,"ps-t"+i);
        nn.put("mat-nn-color","ps-t0");nn.put("mat-nn-light","ps-t1");
        for(String role:new String[]{"diffuse","lightmap","normalmap","natlanglow","natlantattoo"})gimi.put("mat-"+role,"resource\\gimi\\"+role);
        MATERIAL_CALLS.put("commandlist\\global\\orfix\\orfix",orfix);
        MATERIAL_CALLS.put("commandlist\\global\\orfix\\nnfix",nn);
        MATERIAL_CALLS.put("commandlist\\gimi\\settextures",gimi);
        MATERIAL_CALLS.put("commandlist\\gimi\\settexture",gimi);
        for(Map<String,String> call:MATERIAL_CALLS.values())MATERIAL_FIELDS.addAll(call.keySet());
    }
    static boolean isMaterialCall(String target){return MATERIAL_CALLS.containsKey(target);}
    private static void applyMaterial(Map<String,String> bindings,Map<String,String> sources){
        for(String field:MATERIAL_FIELDS)bindings.remove(field);
        for(Map.Entry<String,String> e:sources.entrySet()){
            String value=lower(bindings.getOrDefault(e.getValue(),"null")).trim();
            bindings.put(e.getKey(),value.replaceFirst("^ref(?:erence)?\\s+",""));
        }
        bindings.keySet().removeIf(k->k.startsWith("resource\\gimi\\"));
    }
    // The converter records file identities only. GPU copies, views and their
    // execution order still belong to the original INI engine.
    private static final Pattern REF_OPTIONS=Pattern.compile("^(?:(?:ref|reference|unless_null|no_view_cache)\\s+)+");
    private static final Pattern TRAILING_UNLESS=Pattern.compile("\\s+unless_null$");
    private static final Pattern UNLESS_NULL=Pattern.compile("(?:^|\\s)unless_null(?:\\s|$)");
    static String bindingSource(String value){
        String src=lower(value.trim());
        if(src.indexOf(' ')<0&&src.indexOf('\t')<0)return src;
        return TRAILING_UNLESS.matcher(REF_OPTIONS.matcher(src).replaceFirst("")).replaceFirst("");
    }
    static boolean retainNull(String value){
        String src=lower(value);
        return src.contains("unless_null")&&UNLESS_NULL.matcher(src).find();
    }
    static String snapshotSource(Map<String,String> bindings,String value){
        String src=bindingSource(value);
        if(bindings.containsKey(src))return bindings.get(src);
        if(src.startsWith("ps-t")||src.startsWith("vs-t")||src.startsWith("resource\\gimi\\")||
           src.matches("vb[0-9]+")||src.equals("ib")||src.equals("this"))return null;
        return src;
    }
    private static void bindReference(Map<String,Resource> rs,Map<String,String> bindings,String key,String value){
        String source=snapshotSource(bindings,value);
        // Preserve the old named material copy projection for file-backed images.
        if(key.startsWith("resource\\gimi\\")&&source!=null&&source.startsWith("copy "))
            source=snapshotSource(bindings,source.substring(5));
        if(retainNull(value)&&unbound(source))return;
        if(key.startsWith("resource")&&source!=null&&!source.startsWith("resource")&&!unbound(source))return;
        assign(rs,bindings,key,source==null?"null":source);
    }
    // Provider identity belongs to the override and logical stream, not the
    // first file it happens to bind. Draw-local streams have no provider.
    private static String providerId(String part,int kind){return kind+":"+lower(part);}
    private static String providerKey(int kind){return "vertex-provider:"+kind;}
    private static Map<String,String> alternatives(Ini ini,Draw draw,int kind){
        String id=draw.bindings.get(providerKey(kind));
        return id==null?Collections.emptyMap():ini.providerChoices.getOrDefault(id,Collections.emptyMap());
    }
    private static String streamKey(int kind){return "vertex-stream:"+kind;}
    private static String streamName(int kind){return new String[]{"Position","Blend","Texcoord","Packed28"}[kind];}
    private static int streamKind(Resource r,String slot){
        // In the supported layouts VB0 can be a single interleaved static mesh.
        // A 28-byte auxiliary stream instead contains color and three float2 UVs.
        // Bindings are per draw: the same file can be used by different views.
        if(r.stride==28&&(slot.equals("vb0")||slot.equals(streamKey(3))))return 3;
        if(r.stride>=40)return 0;
        if(r.stride==32)return 1;
        if(texcoordStride(r.stride))return 2;
        return -1;
    }
    private static boolean texcoordStride(int stride){return stride==8||(stride>=12&&stride<=36&&(stride-4)%8==0);}
    private static void assign(Map<String,Resource> rs,Map<String,String> bindings,String key,String value){
        if(key.matches("vb[0-9]+")){
            String previous=bindings.get(key);
            if(unbound(value)){
                if(!unbound(previous)){int kind=streamKind(resource(rs,previous),key);if(kind>=0&&previous.equals(bindings.get(streamKey(kind))))bindings.remove(streamKey(kind));}
            }else{
                int kind=streamKind(resource(rs,value),key);
                // One physical slot can carry different logical data in separate stages.
                if(kind>=0)bindings.put(streamKey(kind),value);
            }
        }
        bindings.put(key,value);
    }
    /** A drawindexed argument: a number or an expression of the variables, as 3DMigoto takes them. */
    private static int drawArgument(Ini ini,String text,Map<String,Integer> vars){
        double n=ini.evaluate(text,vars);
        check(n>=Integer.MIN_VALUE&&n<=Integer.MAX_VALUE,"drawindexed 参数越界："+text);
        return (int)n;
    }
    private static boolean indexedCommand(String key){
        return key.equals("drawindexed")||key.equals("drawindexedinstanced");
    }
    // Only these three arguments address packed geometry. The live engine
    // evaluates the instance range on each call, including INSTANCE_COUNT
    // and FIRST_INSTANCE, which have no author-independent import value.
    private static boolean fixedIndexRange(Ini ini,String command,String value){
        if(value.equalsIgnoreCase("auto"))return true;
        boolean instanced=command.equals("drawindexedinstanced");
        String[] args=value.split(",",-1);
        if(args.length!=(instanced?5:3))return false;
        for(String arg:args)if(arg.trim().isEmpty())return false;
        try{
            return fixedArgument(ini,args[0],false)&&fixedArgument(ini,args[instanced?2:1],false)
                &&fixedArgument(ini,args[instanced?3:2],true);
        }catch(IllegalArgumentException dynamic){
            return false;
        }
    }
    private static boolean fixedArgument(Ini ini,String text,boolean signed){
        Expr expr=ini.formula(text);
        double value=expr.constant;
        return expr.inputs.length==0&&value>=Integer.MIN_VALUE&&value<=Integer.MAX_VALUE&&
            (signed||(int)value>=0);
    }
    private static void checkInstance(Ini ini,Map<String,Integer> vars,String text){
        String arg=text.trim();
        check(!arg.isEmpty(),"drawindexedinstanced 缺少实例参数");
        if(ini.resourceOnly&&!arg.matches("[+-]?[0-9]+"))return;
        double value=ini.evaluate(arg,vars);
        check(value>-1&&value<=Integer.MAX_VALUE,"drawindexedinstanced 实例范围");
    }
    private static void commands(Ini ini,Section s,Map<String,Integer> vars,Map<String,Resource> rs,Map<String,String> bindings,List<Draw> draws,String part,int depth){
        check(depth<16,"CommandList 递归过深");
        List<String> lines=ini.active(s,vars);
        if(customShaderName(s.name)){
            List<String> ordered=new ArrayList<>(lines.size()),post=new ArrayList<>();
            for(String line:lines){
                if(lower(line).startsWith("post "))post.add(line.substring(5).trim());
                else ordered.add(lower(line).startsWith("pre ")?line.substring(4).trim():line);
            }
            ordered.addAll(post);lines=ordered;
        }
        int projectedDraw=0;
        for(String l:lines){String[] a=kv(l);if(a==null)continue;String k=a[0],v=a[1];
            if(k.startsWith("pre "))k=k.substring(4).trim();
            if(binding(k)||k.startsWith("resource")||k.matches("vs-t[0-9]+"))bindReference(rs,bindings,k,v);
            else if(k.equals("handling"))bindings.put(k,lower(v));
            else if(texFxArgument(k)){int n=drawArgument(ini,v,vars);check(n>=0||k.endsWith("_3"),"TexFx 绘制参数越界");bindings.put(k,Integer.toString(n));}
            else if(k.equals("run")){Section target=ini.run(v);if(target!=null)commands(ini,target,vars,rs,bindings,draws,part,depth+1);else if(MATERIAL_CALLS.containsKey(lower(v)))applyMaterial(bindings,MATERIAL_CALLS.get(lower(v)));
                else if(texFxComponent(v)){componentDraw(bindings,draws,part);}}
            else if(indexedCommand(k)){
                boolean instanced=k.equals("drawindexedinstanced");
                boolean auto=v.equalsIgnoreCase("auto");
                String[] f=v.split(",",-1);
                check(auto||(instanced?f.length==5:f.length<=3),k+" 参数");
                int count=auto?-1:drawArgument(ini,f[0],vars);
                int start=auto||f.length==1?0:drawArgument(ini,f[instanced?2:1],vars);
                int base=auto||f.length<3?0:drawArgument(ini,f[instanced?3:2],vars);
                check((auto||count>=0)&&start>=0,k+" 索引范围");
                if(instanced&&!auto){
                    check(count>=0,k+" 索引数量");
                    checkInstance(ini,vars,f[1]);checkInstance(ini,vars,f[4]);
                }
                Map<String,String> material=s.materialSnapshots==null?null:s.materialSnapshots.get(projectedDraw++);
                if(count!=0){
                    Draw d=new Draw(part,bindings,count,start);d.base=base;d.issuer=part;
                    if(material!=null)d.bindings.putAll(material);
                    draws.add(d);
                }
            }
        }
    }
    private static Map<String,Resource> resources(Ini ini,File root,Map<String,Integer> vars)throws Exception {
        File base=ini.resourceOnly?ModConfig.switchedOn(root,ini.file):root;
        Map<String,Resource> out=resourceDeclarations(ini,root,base,vars);
        if(!ini.resourceOnly)return out;
        if(ini.peerResources==null){
            Map<String,Resource> peers=new HashMap<>();
            for(File file:logicSet(ini,root)){
                if(file.equals(ini.file))continue;
                File location=placed(ini,root,file);
                String ns=lower(logicNamespace(root,location,ModConfig.source(file)));
                Ini peer=new Ini(root,file);
                for(Map.Entry<String,Resource> entry:resourceDeclarations(peer,root,location.getParentFile(),peer.vars).entrySet()){
                    peers.putIfAbsent("resource\\"+ns+"\\"+entry.getKey().substring(8),entry.getValue());
                }
            }
            ini.peerResources=peers;
        }
        out.putAll(ini.peerResources);
        if(ini.mainNamespace==null)ini.mainNamespace=lower(logicNamespace(root,placed(ini,root,ini.file),ModConfig.source(ini.file)));
        Map<String,Resource> own=new HashMap<>();
        out.forEach((key,value)->{
            if(!key.contains("\\"))own.put("resource\\"+ini.mainNamespace+"\\"+key.substring(8),value);
        });
        out.putAll(own);
        return out;
    }

    private static Map<String,Resource> resourceDeclarations(Ini ini,File root,File base,Map<String,Integer> vars)throws Exception {
        Map<String,Resource> out=new HashMap<>();
        String prefix=resourcePrefix(root,base);
        for(Section s:ini.sections.values()){
            if(!lower(s.name).startsWith("resource"))continue;
            String file=null,format="";int stride=0,color=DDS_COLOR_DEFAULT;
            for(String l:ini.active(s,vars)){
                String[] a=kv(l);if(a==null)continue;
                switch(a[0]){
                    case "filename":file=a[1];break;
                    case "stride":stride=Integer.parseInt(a[1]);break;
                    case "format":format=a[1];break;
                    case "color_space":color=a[1].equalsIgnoreCase("linear")?DDS_COLOR_LINEAR:a[1].equalsIgnoreCase("srgb")?DDS_COLOR_SRGB:DDS_COLOR_DEFAULT;break;
                }
            }
            if(file!=null){
                Resource r=new Resource(inside(root,prefix+file),stride,format);
                r.colorSpace=color;out.put(lower(s.name),r);
            }
        }
        return out;
    }
    private static Resource resource(Map<String,Resource> resources,String name){if(name==null)return null;String n=name.replaceFirst("(?i)^ref\\s+","").trim();Resource r=resources.get(lower(n));check(r!=null,"缺少资源定义："+name);return r;}
    private static String identity(Resource r){return r.file.getPath()+"|"+r.stride;}
    private static Resource localStream(Map<String,Resource> rs,Map<String,String> bindings,int kind){
        LinkedHashMap<String,Resource> hits=new LinkedHashMap<>();
        for(Map.Entry<String,String> a:bindings.entrySet())if((a.getKey().matches("vb[0-9]+")||a.getKey().equals(streamKey(kind)))&&!unbound(a.getValue())){
            Resource r=resource(rs,a.getValue());if(streamKind(r,a.getKey())==kind)hits.put(identity(r),r);
        }
        check(hits.size()<=1,"局部 "+streamName(kind)+" 顶点流有歧义："+hits.keySet());
        return hits.isEmpty()?null:hits.values().iterator().next();
    }
    private static Resource stream(Map<String,Resource> rs,Map<String,String> bindings,int kind){Resource r=localStream(rs,bindings,kind);if(r==null&&(kind==0||kind==2))r=localStream(rs,bindings,3);check(r!=null,"缺少 "+streamName(kind)+" 顶点流");return r;}
    private static boolean declaresDraw(Ini ini,Section s,Set<String> visited){
        if(!visited.add(lower(s.name)))return false;
        for(String l:s.lines){String[] a=kv(l);if(a==null)continue;String command=a[0];
            if(command.startsWith("pre "))command=command.substring(4).trim();
            else if(customShaderName(s.name))command=command.replaceFirst("^(?:pre|post)\\s+","");
            if(indexedCommand(command))return true;if(command.equals("run")){Section target=ini.run(a[1]);if(target!=null&&declaresDraw(ini,target,visited))return true;if(target==null&&texFxComponent(a[1]))return true;}}
        return false;
    }
    static final class Evaluated {
        final String name,scope,hash;final Map<String,String> bindings=new LinkedHashMap<>();final List<Draw> draws=new ArrayList<>();final boolean declaresDraw;
        Evaluated(Ini ini,Section s,Map<String,Integer> vars,Map<String,Resource> rs){
            name=s.name.substring(15);scope=lower(name).replaceFirst("(?:position|blend|texcoords?|vertexlimitraise)(?:[_-]?[0-9]+)?$","");
            String h="";for(String l:ini.active(s,vars)){String[] a=kv(l);if(a!=null&&a[0].equals("hash"))h=lower(a[1]);}hash=h;
            declaresDraw=declaresDraw(ini,s,new HashSet<>());commands(ini,s,vars,rs,bindings,draws,name,0);
        }
    }
    private static String inputHash(Ini ini,Draw draw,int kind){
        String[] inputs=ini.pcSkin.get(draw.hash);
        return inputs!=null&&kind<inputs.length?inputs[kind]:"";
    }
    // A draw-local VB wins. Otherwise select the override on the corresponding
    // original VB, or the single distinct file view bound to this stream. Only
    // older INIs with competing providers and no hash link need section scopes.
    private static List<Evaluated> streamProviders(Ini ini,Draw draw,int kind,List<Evaluated> providers,Map<String,Resource> rs){
        String wanted=inputHash(ini,draw,kind),key=streamKey(kind);
        List<Evaluated> all=new ArrayList<>(),matched=new ArrayList<>();
        Set<String> views=new HashSet<>();
        for(Evaluated p:providers){
            String source=p.bindings.get(key);
            if(unbound(source))continue;
            all.add(p);
            if(!wanted.isEmpty()&&wanted.equals(p.hash))matched.add(p);
            views.add(identity(resource(rs,source)));
        }
        if(!matched.isEmpty())return matched;
        if(views.size()<=1)return all;
        String part=lower(draw.part);
        int best=-1;
        for(Evaluated p:all){
            if(!part.startsWith(p.scope))continue;
            if(p.scope.length()>best){best=p.scope.length();matched.clear();}
            if(p.scope.length()==best)matched.add(p);
        }
        return matched.isEmpty()?all:matched;
    }
    private static final int[] SKIN_STREAMS={0,1,2},RIGID_STREAMS={3,0,2};
    private static void resolveStreams(Ini ini,Draw d,List<Evaluated> providers,Map<String,Resource> rs,boolean rigid){
        // A standalone interleaved VB0 has no Position/Blend overrides and
        // does not need an offline mesh record. Never borrow an unrelated
        // packed view when the draw also has split stream providers.
        if(ini.resourceOnly&&!rigid){
            boolean local=localStream(rs,d.bindings,3)!=null;
            if(local||providers.stream().anyMatch(p->!unbound(p.bindings.get(streamKey(3))))){
                rigid=true;
                for(int k:SKIN_STREAMS)if(localStream(rs,d.bindings,k)!=null||
                        (!local&&!streamProviders(ini,d,k,providers,rs).isEmpty())){rigid=false;break;}
            }
        }
        for(int kind:rigid?RIGID_STREAMS:SKIN_STREAMS){
            if(localStream(rs,d.bindings,kind)!=null){if(kind==3)return;continue;}
            LinkedHashMap<String,String> unique=new LinkedHashMap<>();
            List<String> details=new ArrayList<>();
            String origin=null;
            for(Evaluated p:streamProviders(ini,d,kind,providers,rs)){
                String value=p.bindings.get(streamKey(kind));
                if(!ini.providerChoices.isEmpty()){
                    String id=providerId(p.name,kind);
                    if(origin!=null)check(ini.providerChoices.getOrDefault(origin,Collections.emptyMap()).equals(
                        ini.providerChoices.getOrDefault(id,Collections.emptyMap())),
                        "部件 "+d.part+" 的 "+streamName(kind)+" 顶点流有多个不同的动态来源");
                    origin=id;
                }
                unique.put(identity(resource(rs,value)),value);
                details.add("TextureOverride"+p.name+" -> "+value);
            }
            if(kind==3&&unique.isEmpty())continue;
            check(unique.size()==1,"部件 "+d.part+" 的 "+streamName(kind)+" 顶点流"+(unique.isEmpty()?"缺失":"有歧义")+"："+details);
            d.bindings.put(streamKey(kind),unique.values().iterator().next());
            if(origin!=null)d.bindings.put(providerKey(kind),origin);
            if(kind==3)return;
        }
    }
    private static List<Draw> drawCalls(Ini ini,Map<String,Integer> vars,Map<String,Resource> rs,Map<String,String> mapping){
        List<Evaluated> sections=new ArrayList<>(),providers=new ArrayList<>();List<Draw> draws=new ArrayList<>();Set<String> autoHashes=new HashSet<>(),usedHashes=new HashSet<>();Map<String,String> autoIssuer=new HashMap<>();
        for(Section s:ini.sections.values())if(lower(s.name).startsWith("textureoverride")){
            Evaluated e=new Evaluated(ini,s,vars,rs);sections.add(e);
            if(!e.declaresDraw&&!e.bindings.containsKey("ib")&&(e.bindings.containsKey(streamKey(0))||e.bindings.containsKey(streamKey(1))||e.bindings.containsKey(streamKey(2))||e.bindings.containsKey(streamKey(3))))providers.add(e);
            for(Draw d:e.draws){d.hash=e.hash;
                if(d.bindings.containsKey("ib")){if(!unbound(d.bindings.get("ib"))){draws.add(d);usedHashes.add(e.hash);}continue;}
                // Standard GIMI: a hash-level auto draw uses the IB of its
                // match_first_index child section, whose resource is already split.
                if(d.count==-1&&d.start==0&&!e.hash.isEmpty()){autoHashes.add(e.hash);autoIssuer.putIfAbsent(e.hash,e.name);}
                else throw new IllegalArgumentException("绘制区段 "+e.name+" 缺少 ib 资源");
            }
        }
        for(Evaluated e:sections)if(!e.declaresDraw&&autoHashes.contains(e.hash)&&!unbound(e.bindings.get("ib"))){{Draw d=new Draw(e.name,e.bindings,-1,0);d.hash=e.hash;d.issuer=autoIssuer.get(e.hash);draws.add(d);}usedHashes.add(e.hash);}
        // drawindexed = auto under a hash no section gives a mod IB: 3DMigoto draws the game's own geometry there, which
        // is nothing to convert (ModFix deleted such sections by hand).
        for(String hash:autoHashes)if(!usedHashes.contains(hash))ini.compatibility.add("hash "+hash+" 上的 drawindexed = auto 没有 MOD 自己的索引缓冲：在游戏里画的是游戏原有的几何，不转换");
        for(Draw d:draws)if(!"skip".equalsIgnoreCase(mapping.get(lower(d.part))))resolveStreams(ini,d,providers,rs,ini.rigidHashes.contains(d.hash));
        if(ini.packingAlternates&&!ini.providerChoices.isEmpty()){
            List<Draw> extra=new ArrayList<>();
            for(Draw draw:draws){
                if(ini.independentProviders){
                    // Only distinct file views used by this draw, never a product of Key/Present values.
                    List<Draw> rows=new ArrayList<>();rows.add(draw);
                    String pos=draw.bindings.get(providerKey(0)),blend=draw.bindings.get(providerKey(1));
                    String trigger=ini.pairedTriggers.get(pos);
                    List<String> guards=ini.providerGuards.get(pos);
                    boolean paired=(trigger!=null&&trigger.equals(ini.pairedTriggers.get(blend)))||
                        (guards!=null&&guards.equals(ini.providerGuards.get(blend)));
                    if(paired){
                        // The same branch selected both files. Preserve the pair even when
                        // several exits share one Position or Blend. A pinned slot above
                        // has no provider and therefore only expands the other stream.
                        Map<String,String> weights=alternatives(ini,draw,1);
                        Set<List<String>> seen=new HashSet<>();
                        seen.add(Arrays.asList(draw.bindings.get(streamKey(0)),draw.bindings.get(streamKey(1))));
                        for(Map.Entry<String,String> choice:alternatives(ini,draw,0).entrySet()){
                            String blendView=weights.get(choice.getKey());
                            check(blendView!=null,"蒙皮分支缺少对应的 Blend 资源");
                            if(!seen.add(Arrays.asList(choice.getValue(),blendView)))continue;
                            check(draws.size()+extra.size()+rows.size()<=MAX_RUNTIME_ROWS,"运行时几何绘制段数量超限");
                            Draw copy=new Draw(draw.part,draw.bindings,draw.count,draw.start);
                            copy.base=draw.base;copy.hash=draw.hash;copy.issuer=draw.issuer;
                            copy.bindings.put(streamKey(0),choice.getValue());
                            copy.bindings.put(streamKey(1),blendView);
                            rows.add(copy);
                        }
                    }
                    for(int k=paired?2:0;k<3;k++){
                        String field=streamKey(k),first=draw.bindings.get(field);
                        if(unbound(first))continue;
                        int bases=k==2&&ini.splitAttributes?1:rows.size();
                        for(String next:new LinkedHashSet<>(alternatives(ini,draw,k).values())){
                            if(first.equals(next))continue;
                            check(draws.size()+extra.size()+rows.size()-1+bases<=MAX_RUNTIME_ROWS,"运行时几何绘制段数量超限");
                            for(int i=0;i<bases;i++){
                                Draw copy=new Draw(draw.part,rows.get(i).bindings,draw.count,draw.start);
                                copy.base=draw.base;copy.hash=draw.hash;copy.issuer=draw.issuer;
                                copy.bindings.put(field,next);rows.add(copy);
                            }
                        }
                    }
                    extra.addAll(rows.subList(1,rows.size()));
                    continue;
                }
                Map<String,Draw> alternatives=new LinkedHashMap<>();
                for(int k=0;k<3;k++){
                    String original=draw.bindings.get(streamKey(k));if(unbound(original))continue;
                    for(Map.Entry<String,String> item:alternatives(ini,draw,k).entrySet()){
                        Draw next=alternatives.computeIfAbsent(item.getKey(),branch->{
                            Draw copy=new Draw(draw.part,draw.bindings,draw.count,draw.start);
                            copy.base=draw.base;copy.hash=draw.hash;copy.issuer=draw.issuer;return copy;
                        });
                        next.bindings.put(streamKey(k),item.getValue());
                    }
                }
                check(draws.size()+extra.size()+alternatives.size()<=MAX_RUNTIME_ROWS,"运行时几何绘制段数量超限");
                extra.addAll(alternatives.values());
            }
            draws.addAll(extra);
        }
        return draws;
    }
    /** No replacement draw can mean the mod's geometry switch is off, or a deliberate hide. Active vertex/index
     * bindings or handling=skip retain the hide behavior; no active geometry override leaves the game's model alone. */
    private static boolean geometryOverride(Ini ini,Map<String,Integer> vars,Map<String,Resource> rs){
        for(Section s:ini.sections.values())if(lower(s.name).startsWith("textureoverride")){
            Evaluated e=new Evaluated(ini,s,vars,rs);
            if("skip".equals(e.bindings.get("handling")))return true;
            for(Map.Entry<String,String> b:e.bindings.entrySet())if((b.getKey().equals("ib")||b.getKey().matches("vb[0-9]+"))&&!unbound(b.getValue()))return true;
        }
        return false;
    }
    /** The face diffuse a texture-only override puts on (GIMI's FaceHeadDiffuse: hash = the game's face texture, ps-t0 =
     *  the mod's, or "this = " the mod's as XXMI's exporters write it; no draw and no buffers): on PC the game's own face
     *  mesh draws with it. The section or its resource must be named as a face diffuse; null when there is none. Two
     *  different files in one assignment are refused. */
    private static Resource faceTexture(Ini ini,Map<String,Integer> vars,Map<String,Resource> rs){Resource found=null;
        for(Section s:ini.sections.values())if(lower(s.name).startsWith("textureoverride")){Evaluated e=new Evaluated(ini,s,vars,rs);String t=e.bindings.get("ps-t0");if(unbound(t))t=e.bindings.get("this");
            if(e.declaresDraw||!e.draws.isEmpty()||unbound(t))continue;boolean buffers=false;for(String k:e.bindings.keySet())buffers|=k.equals("ib")||k.matches("vb[0-9]+")||k.startsWith("vertex-stream:");
            if(buffers||!faceDiffuse(e.name)&&!faceDiffuse(t))continue;Resource r=resource(rs,t);
            if(found!=null&&!textureIdentity(found).equals(textureIdentity(r)))check(false,"脸部贴图有多个来源："+found.file.getName()+"、"+r.file.getName());found=r;}
        return found;}
    /** Named as a face diffuse, or binding one to ps-t0 itself or in a CommandList it runs. */
    private static boolean faceSection(Ini ini,Section s,Set<String> visited){if(faceDiffuse(s.name))return true;if(!visited.add(lower(s.name)))return false;
        for(String l:s.lines){String[] a=kv(l);if(a==null)continue;if((a[0].equals("ps-t0")||a[0].equals("this"))&&faceDiffuse(a[1]))return true;if(a[0].equals("run")){Section t=ini.sections.get(lower(a[1].trim()));if(t!=null&&faceSection(ini,t,visited))return true;}}
        return false;}
    // A texture-only ps-t0 write can be behind local command lists and
    // may be absent from the default preset. Preserve all branches verbatim.
    static boolean standaloneFace(Ini ini,Section section){
        if(!faceSection(ini,section,new HashSet<>()))return false;
        Deque<Section> pending=new ArrayDeque<>();
        Set<Section> seen=new HashSet<>();
        pending.add(section);
        boolean image=false;
        while(!pending.isEmpty()){
            Section current=pending.removeFirst();
            if(!seen.add(current))continue;
            for(String line:current.lines){
                String[] a=kv(line);if(a==null)continue;
                String key=a[0].replaceFirst("^(?:pre|post)\\s+","");
                if(key.equals("ib")||key.matches("vb[0-9]+")||key.startsWith("draw")||key.equals("match_first_index"))return false;
                if(key.equals("ps-t0"))image=true;
                if(key.equals("run")){
                    Section nested=ini.sections.get(lower(a[1].trim()));
                    if(nested!=null)pending.add(nested);
                }
            }
        }
        return image;
    }
    private static boolean faceDiffuse(String name){String n=lower(name).replaceAll("[^a-z]","");return n.contains("face")&&n.contains("diffuse");}
    /** The face texture of every assignment converted (variants or frames), each also with every listed value of the
     *  variables the texture-only sections read themselves (they need not be variants of the geometry): kept only when it
     *  is one file in all of them. */
    private static Resource faceTexture(Ini ini,File src,List<Map<String,Integer>> converted,StringBuilder log)throws Exception{
        // The companion texture package runs the original hash overrides, including conditional faces.
        if(ini.runtimeTextureOverrides){
            for(Section s:ini.sections.values())if(lower(s.name).startsWith("textureoverride")&&faceSection(ini,s,new HashSet<>())){
                log.append("脸部贴图按原始 INI 条件实时选择，未绑定时保留游戏原图\n");
                break;
            }
            return null;
        }
        Resource face=null;boolean varies=false;
        Set<String> own=new TreeSet<>();for(Section s:ini.sections.values())if(lower(s.name).startsWith("textureoverride")&&faceSection(ini,s,new HashSet<>()))own.addAll(sectionVars(ini,s,new HashSet<>()));
        own.retainAll(ini.choices.keySet());
        List<Map<String,Integer>> assignments=expandedStyles(ini,converted,new ArrayList<>(own));
        for(int i=0;i<assignments.size();i++){Map<String,Integer> a=assignments.get(i);Resource f=faceTexture(ini,a,resources(ini,src,a));
            if(i==0)face=f;else varies|=!textureIdentity(face).equals(textureIdentity(f));}
        if(varies){log.append("脸部贴图随款式或动画帧变化，暂不导入，脸部保持游戏原版\n");return null;}
        if(face!=null)log.append("脸部贴图：").append(face.file.getName()).append(" -> 游戏的 ").append(FACE_RENDERER).append(" 渲染器（只换贴图，不换脸部网格）\n");
        return face;}
    /** The texture swap entry of model.json, its material added to the build. */
    private static List<Object> faceSwap(Resource face,Build b){MaterialDef m=new MaterialDef();m.name="FaceTexture";m.diffuse=face;b.materials.put("face|"+path(face),m);
        return Collections.singletonList(Json.of("renderer",FACE_RENDERER,"material",m.name));}
    static final String FACE_RENDERER="Face";
    /** A texture-only mod: no section binds an IB or a vertex buffer of its own, and some section sets textures for the
     *  game's draws (ps-t slots, or GIMI's Resource\GIMI\... = ref ... with CommandList\GIMI\SetTextures). */
    /** The hashes the INI's TextureOverride sections name (lower case): which outfit the mod is for (Outfits.guess). */
    static Set<String> overrideHashes(File src,File chosen)throws Exception{Ini ini=new Ini(src,chosen);Set<String> out=new TreeSet<>();
        for(Section s:ini.sections.values()){if(!lower(s.name).startsWith("textureoverride"))continue;for(String l:s.lines){String[] a=kv(l);if(a!=null&&a[0].equals("hash")){String h=lower(a[1]).trim();if(h.matches("[0-9a-f]{8}"))out.add(h);}}}
        return out;}
    static boolean textureOnly(Ini ini){boolean textures=false,forwarded=false,draws=false;
        for(Section s:ini.sections.values()){if(!lower(s.name).startsWith("textureoverride")&&!lower(s.name).startsWith("shaderoverride")&&!lower(s.name).startsWith("commandlist"))continue;
            for(String l:s.lines){String[] a=kv(l);if(a==null)continue;
                a[0]=a[0].replaceFirst("^(?:pre|post)\\s+","");
                if((a[0].equals("ib")||a[0].matches("vb[0-9]+"))&&bindingSource(a[1]).startsWith("resource"))return false;
                if(a[0].equals("this")||a[0].matches("(ps|vs)-t[0-9]+")||a[0].startsWith("resource\\gimi\\")||(a[0].equals("run")&&lower(a[1]).contains("settextures")))textures=true;
                if(a[0].equals("checktextureoverride")||(a[0].equals("run")&&lower(a[1]).startsWith("commandlist")))forwarded=true;
                if(a[0].startsWith("draw"))draws=true;}}
        return textures||(forwarded&&!draws);}
    static boolean independentGeometry(Ini ini){
        boolean vertex=false,typedVertex=false,draw=false,ordinaryIndexed=false;
        Set<String> typedByDeclaration=new HashSet<>(),rawVertices=new HashSet<>(),boundVertices=new HashSet<>();
        Map<String,Integer> strides=new HashMap<>();
        Map<String,Set<String>> aliases=new HashMap<>();
        for(Section section:ini.sections.values()){
            String name=lower(section.name);
            if(name.startsWith("resource")){
                String filename="",format="",type="";
                for(String line:section.lines){
                    String[] field=kv(line);
                    if(field==null)continue;
                    if(field[0].equals("filename"))filename=lower(field[1].replace("\"",""));
                    if(field[0].equals("format"))format=lower(field[1]).replaceFirst("^dxgi_format_","");
                    if(field[0].equals("type"))type=lower(field[1]);
                    if(field[0].equals("stride"))try{strides.put(name,Integer.parseInt(field[1]));}
                    catch(NumberFormatException ignored){}
                }
                boolean typed=type.equals("buffer")&&!filename.isEmpty()&&
                    format.matches("r[0-9]+g[0-9]+[a-z0-9]*_[a-z0-9]+");
                if(typed)typedByDeclaration.add(name);
                if(filename.matches(".*\\.vb[0-9]*"))rawVertices.add(name);
            }else if(name.startsWith("textureoverride")||name.startsWith("shaderoverride")||name.startsWith("commandlist")){
                for(String line:section.lines){
                    String[] field=kv(line);
                    if(field!=null){
                        String key=field[0].replaceFirst("^(pre|post)\\s+","");
                        if(key.matches("vb[0-9]+")){
                            boundVertices.add(bindingSource(field[1]));
                        }else if(key.startsWith("resource")){
                            aliases.computeIfAbsent(key,x->new HashSet<>()).add(bindingSource(field[1]));
                        }
                        draw|=key.equals("draw")||key.equals("drawinstanced")||key.equals("drawindexedinstanced");
                        if(key.equals("drawindexed")){
                            ordinaryIndexed=true;
                            String[] args=field[1].split(",");
                            draw|=args.length==3&&!args[2].trim().equals("0");
                        }
                    }
                }
            }
        }
        // Only files reachable from an actual VB assignment participate in routing.
        Deque<String> pending=new ArrayDeque<>(boundVertices);
        while(!pending.isEmpty()){
            for(String src:aliases.getOrDefault(pending.pop(),Collections.emptySet()))
                if(boundVertices.add(src))pending.add(src);
        }
        boolean position=false,blend=false;
        for(String key:boundVertices){
            int stride=strides.getOrDefault(key,0);
            position|=stride>=40;
            blend|=stride==32;
            vertex|=rawVertices.contains(key);
            typedVertex|=typedByDeclaration.contains(key);
        }
        return (vertex||typedVertex)&&!(position&&blend)&&(draw||typedVertex&&ordinaryIndexed);
    }
    static boolean standaloneShader(Ini ini){
        boolean shader=false;
        for(Section section:ini.sections.values()){
            final String name=lower(section.name);
            shader|=TextureIni.shaderSection(name);
            for(String line:section.lines){
                String[] field=kv(line);
                if(field==null)continue;
                if(name.startsWith("resource")&&field[0].equals("filename")&&
                   TextureIni.geometryAsset(field[1].replace("\"","")))return false;
                if(field[0].matches("(?:(?:pre|post)\\s+)?run")&&TextureIni.shaderSection(lower(field[1])))shader=true;
                if(name.equals("present")&&field[0].matches("(?:(?:pre|post)\\s+)?run")&&field[1].contains("\\"))shader=true;
            }
        }
        return shader;
    }
    // Warn before allocating the Cartesian product. A warning leaves the model lock
    // before the app asks for consent, and never drops a variable from the package.
    static final int STYLE_WARNING=4096;
    public static final class StyleWarning extends RuntimeException {
        public final String iniName;
        public final long count;
        StyleWarning(Ini ini,long count){
            super("款式组合较多（"+count+" 种）");
            this.iniName=ini.file.getParentFile().getName()+"/"+ini.file.getName();
            this.count=count;
        }
    }
    private static int styleCount(Ini ini,long count){
        check(count>0&&count<Integer.MAX_VALUE,"款式组合数量超出索引范围");
        if(ini.review!=null&&count>ini.review.approvedStyles)throw new StyleWarning(ini,count);
        return (int)count;
    }
    private static long multiplyChoices(long count,int values){
        check(values>0&&count<=(Integer.MAX_VALUE-1L)/values,"款式组合数量超出索引范围");
        return count*values;
    }
    // Face and TexFx scans only need the current row. Avoid retaining a second
    // full set of assignments while evaluating the material conditions.
    private static List<Map<String,Integer>> expandedStyles(Ini ini,List<Map<String,Integer>> base,List<String> names){
        if(names.isEmpty()||base.isEmpty())return base;
        List<List<Integer>> choices=new ArrayList<>();
        long total=base.size();
        for(String name:names){
            TreeSet<Integer> values=ini.choices.get(name);
            total=multiplyChoices(total,values.size());
            choices.add(new ArrayList<>(values));
        }
        int count=styleCount(ini,total),stride=count/base.size();
        return new AbstractList<Map<String,Integer>>(){
            public int size(){return count;}
            public Map<String,Integer> get(int index){
                Map<String,Integer> row=new LinkedHashMap<>(base.get(index/stride));
                for(int i=names.size()-1;i>=0;i--){
                    List<Integer> values=choices.get(i);
                    row.put(names.get(i),values.get(index%values.size()));
                    index/=values.size();
                }
                return row;
            }
        };
    }
    private static final Pattern CONDITION_VAR=Pattern.compile("\\$[a-z_][a-z0-9_]*");
    private static boolean controlSection(String name){String n=lower(name);return n.startsWith("key")||n.equals("present")||n.equals("constants");}
    /** Only commands reached by model overrides/resources affect imported geometry. PC mouse/menu helpers do not. */
    private static Set<Section> conversionSections(Ini ini){Set<Section> out=new LinkedHashSet<>();
        for(Section s:ini.sections.values())if(lower(s.name).startsWith("textureoverride")||lower(s.name).startsWith("resource"))conversionSections(ini,s,out);
        return out;}
    private static void conversionSections(Ini ini,Section s,Set<Section> out){if(!out.add(s))return;
        for(String l:s.lines){String[] a=kv(l);if(a!=null&&(a[0].equals("run")||a[0].equals("pre run"))){Section t=ini.sections.get(lower(a[1].trim()));if(t!=null)conversionSections(ini,t,out);}}}
    // ParseCommandListFlowControl accepts "elif" and "else if". Keep the
    // converter's legacy "elseif" spelling for existing packages.
    static int elseIfOffset(String low){
        return low.startsWith("elif ")?5:low.startsWith("else if ")?8:low.startsWith("elseif ")?7:0;
    }
    private static String condition(String line){
        String low=lower(line);
        int offset=low.startsWith("if ")?3:elseIfOffset(low);
        return offset==0?null:low.substring(offset);
    }
    /** Variables an if / else if of one section reads, with the CommandLists it runs (this INI's own). */
    private static Set<String> sectionVars(Ini ini,Section s,Set<String> visited){Set<String> out=new HashSet<>();if(!visited.add(lower(s.name)))return out;
        for(String l:s.lines){String c=condition(l);if(c!=null){Matcher m=CONDITION_VAR.matcher(c);while(m.find())out.add(m.group());}
            String[] a=kv(l);if(a!=null&&(a[0].equals("run")||a[0].equals("pre run"))){Section t=ini.sections.get(lower(a[1].trim()));if(t!=null)out.addAll(sectionVars(ini,t,visited));}}
        return out;}
    /** Variables an if / else if of a drawing, CommandList or Resource section reads: the only ones that can change what is drawn. */
    static List<String> conditionVars(Ini ini){
        Set<String> used=new HashSet<>();for(Section s:conversionSections(ini))if(!controlSection(s.name))used.addAll(sectionVars(ini,s,new HashSet<>()));
        List<String> out=new ArrayList<>();for(String k:ini.vars.keySet())if(used.contains(k)&&ini.choices.containsKey(k))out.add(k);return out;}
    // Only memoize the offline geometry signature. Keep all authored key values, runtime
    // assignments and table indices. Any arithmetic, write or indirect use opts out.
    static Map<String,Map<Integer,Integer>> equivalentChoices(Ini ini,List<String> names){
        Map<String,Set<Integer>> tests=new HashMap<>();
        for(String name:names)tests.put(name,new HashSet<>());
        if(tests.isEmpty())return Collections.emptyMap();
        Pattern literal=Pattern.compile("("+CONDITION_VAR.pattern()+")\\s*(?:==|!=)\\s*(-?[0-9]{1,7})");
        for(Section section:ini.sections.values()){
            String kind=lower(section.name);
            if(kind.startsWith("key")||kind.equals("constants")||kind.equals("persist"))continue;
            for(String line:section.lines){
                if(line.indexOf('$')<0)continue;
                String expr=condition(line);
                Matcher simple=literal.matcher(expr==null?"":expr.trim());
                if(simple.matches()){
                    Set<Integer> seen=tests.get(simple.group(1));
                    if(seen!=null)seen.add(Integer.parseInt(simple.group(2)));
                }else{
                    Matcher vars=CONDITION_VAR.matcher(lower(line));
                    while(vars.find())tests.remove(vars.group());
                }
            }
        }
        Map<String,Map<Integer,Integer>> result=new HashMap<>();
        for(Map.Entry<String,Set<Integer>> row:tests.entrySet()){
            if(row.getValue().isEmpty())continue;
            Map<Integer,Integer> aliases=new HashMap<>();
            Integer other=null;
            for(int value:ini.choices.get(row.getKey())){
                if(Math.abs((long)value)>16777216||row.getValue().contains(value))continue;
                if(other==null)other=value;else aliases.put(value,other);
            }
            if(!aliases.isEmpty())result.put(row.getKey(),aliases);
        }
        return result;
    }
    /**
     * The variables in groups that change what is drawn independently of each other: variables read by one section
     * (with its CommandLists) belong together, so do those of the sections drawing one IB hash, and those of a section that
     * binds vertex streams or of a Resource section go with every section using them. Each group is enumerated on its own
     * with the others at their initial values, so the limit applies per group, not to the whole mod.
     */
    static List<List<Integer>> groupVars(Ini ini,List<String> names){
        int[] up=new int[names.size()];for(int i=0;i<up.length;i++)up[i]=i;
        java.util.function.IntUnaryOperator root=x->{while(up[x]!=x){up[x]=up[up[x]];x=up[x];}return x;};
        Map<String,Integer> positions=new HashMap<>();
        for(int i=0;i<names.size();i++)positions.put(names.get(i),i);
        java.util.function.Consumer<Collection<String>> join=vs->{int first=-1;for(String v:vs){int k=positions.getOrDefault(v,-1);if(k<0)continue;if(first<0)first=k;else up[root.applyAsInt(k)]=root.applyAsInt(first);}};
        Map<String,Set<String>> byHash=new HashMap<>(),resources=new HashMap<>();List<Set<String>> providers=new ArrayList<>();Map<Section,Set<String>> own=new LinkedHashMap<>();
        for(Section s:conversionSections(ini)){if(controlSection(s.name))continue;Set<String> vs=sectionVars(ini,s,new HashSet<>());own.put(s,vs);join.accept(vs);if(vs.isEmpty())continue;
            String hash="";boolean draws=false,binds=false;for(String l:s.lines){String[] a=kv(l);if(a==null)continue;if(a[0].equals("hash"))hash=lower(a[1]);if(a[0].equals("drawindexed")||a[0].equals("drawindexedinstanced"))draws=true;if(a[0].matches("vb[0-9]+"))binds=true;}
            boolean child=false;for(String l:s.lines){String[] a=kv(l);if(a!=null&&a[0].equals("ib"))child=true;}
            if(!hash.isEmpty()&&!child)byHash.computeIfAbsent(hash,k->new HashSet<>()).addAll(vs);
            if(lower(s.name).startsWith("resource"))resources.put(lower(s.name),vs);
            else if(lower(s.name).startsWith("textureoverride")&&binds&&!draws)providers.add(vs);}
        // Sections of one IB hash draw their own parts; only the hash-level section (no ib of its own, e.g. drawindexed =
        // auto) reaches all of them, so its variables join each of theirs.
        for(Section s:own.keySet()){String hash="";boolean child=false;for(String l:s.lines){String[] a=kv(l);if(a==null)continue;if(a[0].equals("hash"))hash=lower(a[1]);if(a[0].equals("ib"))child=true;}
            Set<String> parent=byHash.get(hash);if(!child||parent==null||parent.isEmpty())continue;Set<String> both=new HashSet<>(parent);both.addAll(own.get(s));join.accept(both);}
        // Vertex streams bound by a section without draws can reach any draw: their variables join every section's.
        // A Resource section's variables join those of the sections that name it.
        for(Map.Entry<Section,Set<String>> e:own.entrySet()){Set<String> both=new HashSet<>(e.getValue());
            for(Set<String> vs:providers)both.addAll(vs);
            for(String l:e.getKey().lines){String low=lower(l);for(Map.Entry<String,Set<String>> r:resources.entrySet())if(low.contains(r.getKey()))both.addAll(r.getValue());}
            if(!e.getValue().isEmpty()||both.size()>e.getValue().size())join.accept(both);}
        Map<Integer,List<Integer>> groups=new LinkedHashMap<>();for(int i=0;i<names.size();i++)groups.computeIfAbsent(root.applyAsInt(i),k->new ArrayList<>()).add(i);
        return new ArrayList<>(groups.values());}
    /**
     * Runs to evaluate: run 0 has every variable at its initial value; then, group by group, every other assignment of that
     * group's variables with the rest at their initial values.
     */
    static final class Variation {
        final Ini ini;final List<String> names;final List<List<Integer>> values=new ArrayList<>();final List<List<Integer>> groups;
        final List<Map<String,Integer>> runs=new ArrayList<>();final List<int[]> runOf=new ArrayList<>();  // {group, local index}
        // runAt[g][i]: the run of group g's local assignment i (0.7.107: run() searched every run, and drawTable asks it
        // for every draw x variable x assignment, about 3e9 steps for Varka's 4096 outfits).
        // Bound auxiliary row sets even when there are thousands of different signatures.
        final Map<String,Set<String>> signatures=new LinkedHashMap<String,Set<String>>(64,.75f,true){
            protected boolean removeEldestEntry(Map.Entry<String,Set<String>> row){return size()>64;}
        };
        Set<String> rows(String signature){return signatures.computeIfAbsent(signature,ModelConverter::lines);}
        final int[][] runAt;
        Variation(Ini ini,List<String> names,List<List<Integer>> groups){this.ini=ini;this.names=names;this.groups=groups;for(String k:names)values.add(new ArrayList<>(ini.choices.get(k)));
            runs.add(new LinkedHashMap<>(ini.vars));runOf.add(new int[]{-1,0});runAt=new int[groups.size()][];
            for(int g=0;g<groups.size();g++){int n=size(g),d=local(g,ini.vars);runAt[g]=new int[n];for(int i=0;i<n;i++){if(i==d)continue;runAt[g][i]=runs.size();runs.add(assignment(g,i));runOf.add(new int[]{g,i});}}}
        int size(int g){long t=1;for(int v:groups.get(g))t=multiplyChoices(t,values.get(v).size());return (int)t;}
        /** Value index of the k-th variable of group g in local assignment i (the group's first variable changes slowest). */
        int digit(int g,int i,int k){List<Integer> vs=groups.get(g);int stride=1;for(int j=vs.size()-1;j>k;j--)stride*=values.get(vs.get(j)).size();return i/stride%values.get(vs.get(k)).size();}
        int local(int g,Map<String,Integer> a){List<Integer> vs=groups.get(g);int i=0;for(int k=0;k<vs.size();k++){int v=vs.get(k);i=i*values.get(v).size()+values.get(v).indexOf(a.get(names.get(v)));}return i;}
        Map<String,Integer> assignment(int g,int i){Map<String,Integer> a=new LinkedHashMap<>(ini.vars);List<Integer> vs=groups.get(g);for(int k=0;k<vs.size();k++)a.put(names.get(vs.get(k)),values.get(vs.get(k)).get(digit(g,i,k)));return a;}
        /** The run of group g's local assignment i (its initial assignment is run 0). */
        int run(int g,int i){if(i<0||i>=runAt[g].length)throw new IllegalStateException();return runAt[g][i];}
    }
    private static Set<String> lines(String signature){Set<String> out=new HashSet<>();for(String l:signature.split("\n"))if(!l.isEmpty())out.add(l);return out;}
    interface Sig {String of(Map<String,Integer> assignment)throws Exception;}
    /** What some groups changed together draw, against what each one's own run adds and removes (lines as sets). */
    static boolean consistent(Ini ini,Variation var,String[] sig,Map<Integer,Integer> set,Sig sigOf)throws Exception{
        int changed=0;
        for(Map.Entry<Integer,Integer> e:set.entrySet())if(var.run(e.getKey(),e.getValue())!=0)changed++;
        // The default and each single-group assignment have already been evaluated.
        if(changed<2)return true;
        Set<String> base=var.rows(sig[0]),want=new HashSet<>(base);Map<String,Integer> a=new LinkedHashMap<>(ini.vars);
        for(Map.Entry<Integer,Integer> e:set.entrySet()){int g=e.getKey(),i=e.getValue();Map<String,Integer> mine=var.assignment(g,i);for(int v:var.groups.get(g))a.put(var.names.get(v),mine.get(var.names.get(v)));
            Set<String> l=var.rows(sig[var.run(g,i)]);for(String x:base)if(!l.contains(x))want.remove(x);for(String x:l)if(!base.contains(x))want.add(x);}
        return var.rows(sigOf.of(a)).equals(want);}
    /** The t-th pair of n groups (0,1), (0,2) … (n-2,n-1): does it include group g? */
    static boolean pairHas(int t,int n,int g){for(int a=0;a<n;a++)for(int b=a+1;b<n;b++){if(t--==0)return g==a||g==b;}return false;}
    /** Variables a draw depends on in more than one group: the groups were not independent after all. */
    static final class Entangled extends RuntimeException {final Set<Integer> groups;Entangled(Set<Integer> g){super("款式变量组之间相互影响");groups=g;}}
    /**
     * One part's draws (model.json version 2): each distinct draw once, in order of first use, with "when" (the variables
     * it depends on and the value tuples it is drawn for) unless it is always drawn. A variable is a dependency when
     * changing it alone turns the draw on or off somewhere in its group's runs; then the draw depends on those only.
     */
    static List<Object> drawTable(Group g,Variation var,int[] sigOf,int signatures,Set<String> shown){
        List<String> keys=new ArrayList<>();Map<String,String[]> fields=new HashMap<>();List<Set<String>> present=new ArrayList<>();
        for(int c=0;c<signatures;c++){Set<String> on=new HashSet<>();ComboRows cr=g.combos.get(c);
            if(cr!=null){check(cr.subs.size()<=64,"子网格超过 64");for(int i=0;i<cr.subs.size();i++){
                String[] row=cr.rows.get(i);String source=row.length>2?row[2]:"";
                String k=cr.subs.get(i)[0]+","+cr.subs.get(i)[1]+","+row[0]+","+row[1]+","+source;
                if(!fields.containsKey(k)){keys.add(k);fields.put(k,new String[]{Integer.toString(cr.subs.get(i)[0]),Integer.toString(cr.subs.get(i)[1]),row[0],row[1],source});}on.add(k);}}
            present.add(on);}
        check(!keys.isEmpty()&&keys.size()<=1024,"部件绘制段数量："+keys.size());
        List<Object> out=new ArrayList<>();
        for(String k:keys){Set<Integer> varies=new TreeSet<>();List<Integer> deps=new ArrayList<>();int depGroup=-1;
            for(int gr=0;gr<var.groups.size();gr++){List<Integer> vs=var.groups.get(gr);int n=var.size(gr);
                for(int kk=0;kk<vs.size();kk++){boolean depends=false;int stride=1;for(int j=vs.size()-1;j>kk;j--)stride*=var.values.get(vs.get(j)).size();int count=var.values.get(vs.get(kk)).size();
                    for(int i=0;i<n&&!depends;i++){if(var.digit(gr,i,kk)+1>=count)continue;depends=present.get(sigOf[var.run(gr,i)]).contains(k)!=present.get(sigOf[var.run(gr,i+stride)]).contains(k);}
                    if(depends){deps.add(kk);varies.add(gr);depGroup=gr;}}}
            if(varies.size()>1)throw new Entangled(varies);
            String[] f=fields.get(k);Map<String,Object> d=Json.of("start",Integer.parseInt(f[0]),"count",Integer.parseInt(f[1]),"material",f[2],"slot",Integer.parseInt(f[3]));
            if(!f[4].isEmpty())d.put("sourceSlot",Integer.parseInt(f[4]));
            if(!deps.isEmpty()){List<Integer> vs=var.groups.get(depGroup);LinkedHashSet<List<Integer>> allow=new LinkedHashSet<>();
                for(int i=0;i<var.size(depGroup);i++)if(present.get(sigOf[var.run(depGroup,i)]).contains(k)){List<Integer> t=new ArrayList<>();for(int kk:deps)t.add(var.values.get(vs.get(kk)).get(var.digit(depGroup,i,kk)));allow.add(t);}
                List<Object> names=new ArrayList<>();for(int kk:deps){String n=var.names.get(vs.get(kk));names.add(n);shown.add(n);}
                d.put("when",Json.of("vars",names,"allow",new ArrayList<Object>(allow)));}
            else if(!present.get(sigOf[0]).contains(k))throw new Entangled(new TreeSet<>(Arrays.asList(-1)));
            out.add(d);}
        return out;}
    static final class Bones {String name;Map<String,Object> target;List<String> names;List<Integer> parents;byte[] binds;int count;boolean synthetic,rigid;
        Bones(String n,List<String> a,byte[] b,Map<String,Object> t){name=n;names=a;binds=b;target=t;count=a.size();check(count>0&&count<=512&&b.length==64*count,"骨骼记录无效："+n);}
        /** No skeleton library: a renderer known only by name; the runtime takes the skeleton from the game (GIMI indices are the game's own order). */
        Bones(String n){name=n;count=512;synthetic=true;} }
    static final String[] DEFAULT_RENDERERS={"Body","Face","Brow","Face_Eye"};
    /**
     * skeletons/<id>/skeleton.json, written by the runtime (the library folder, or a manual export <id>-<time>): one record
     * per renderer with its bone names, bindposes and the identity of its original mesh. `id` 0 accepts any character.
     */
    static List<Bones> bones(File root,int id)throws Exception {
        File f=root.isDirectory()?new File(root,"skeleton.json"):root;check(f.isFile(),"骨骼目录里没有 skeleton.json："+root);
        Map<String,Object> j=Json.obj(Json.read(f,64L<<20),"skeleton.json");
        check("gibox-skeleton".equals(j.get("format")),"不是 GIBox 骨骼记录："+f);long version=Json.integer(j.get("version"),"version",1,1000000);check(version==1,"骨骼记录版本 "+version+" 不支持（新版 GIBox 记录的？）");
        long sid=Json.integer(j.get("id"),"id",1,10001999);check(sid==Characters.SCENE||sid>=10000000,"骨骼记录角色无效");check(id==0||sid==id,"骨骼记录属于另一个角色（"+sid+"）");
        List<Bones> out=new ArrayList<>();Set<String> seen=new HashSet<>();
        for(Object r:Json.arr(j.get("renderers"),"renderers",1,64)){
            Map<String,Object> x=Json.obj(r,"renderer");String n=safe(Json.str(x.get("name"),"renderer.name",64));check(seen.add(lower(n)),"重复的渲染器："+n);
            Map<String,Object> target=fingerprint(x.get("target"));
            if(Boolean.TRUE.equals(x.get("indexOrder"))){
                check(sid==Characters.SCENE&&SceneModels.loginDoor(target),"仅已核实的天空门可按原骨骼索引转换");
                Bones b=new Bones(n);b.target=target;b.count=((Number)target.get("bones")).intValue();out.add(b);continue;
            }
            List<String> names=new ArrayList<>();for(Object b:Json.arr(x.get("bones"),n+".bones",1,512)){String bn=Json.str(b,n+".bones",256);check(bn.indexOf('\t')<0&&bn.indexOf('\n')<0&&bn.indexOf('\r')<0,"骨骼名无效："+n);names.add(bn);}
            List<Integer> parents=new ArrayList<>();for(Object p:Json.arr(x.get("parents"),n+".parents",names.size(),names.size()))parents.add((int)Json.integer(p,n+".parents",-1,names.size()-1));
            ByteBuffer binds=buf(new byte[64*names.size()]);for(Object v:Json.arr(x.get("bindposes"),n+".bindposes",16*names.size(),16*names.size()))binds.putFloat(Json.finite(v,n+".bindposes"));
            check(target==null||((Number)target.get("bones")).intValue()==0||!ModelManifest.lowerLod((String)target.get("mesh")),"骨骼记录里 "+n+" 是低精度模型 "+(target==null?"":target.get("mesh"))+"（角色刚加载时记下的），骨骼比完整模型少。让角色在大世界出场一次（骨骼库会自动更新）或靠近角色重新导出后再转换");
            Bones b=new Bones(n,names,binds.array(),target);b.parents=parents;out.add(b);
        }
        return out;}
    /** A re-conversion can reuse this model's complete source palette when the separate library is unavailable. */
    static List<Bones> previousBones(File dir,int id,String outfit)throws Exception {
        if(!ModelManifest.exists(dir)||id==0)return null;ModelManifest summary=ModelManifest.read(dir);if(summary.id!=id)return null;
        if(!summary.outfit.equals(outfit==null?"":outfit))return null;
        Map<String,Object> model=Json.obj(Json.read(new File(dir,"model.json"),4L<<20),"model.json");List<Object> parts=Json.arr(model.get("parts"),"parts",1,64);
        for(Object raw:parts){Map<String,Object> p=Json.obj(raw,"part");if(!(p.get("skeleton") instanceof Map))return null;}
        Map<String,Object> blob=Json.obj(model.get("blob"),"blob");check("model.bin".equals(blob.get("file")),"已有模型 blob.file 无效");long size=Json.integer(blob.get("size"),"blob.size",1,768L<<20),expected=Json.integer(blob.get("crc32"),"blob.crc32",0,0xffffffffL);
        File file=new File(dir,"model.bin");java.util.zip.CRC32 crc=new java.util.zip.CRC32();
        List<Bones> out=new ArrayList<>();Set<String> seen=new HashSet<>();
        try(RandomAccessFile bin=new RandomAccessFile(file,"r")){check(bin.length()==size,"已有模型数据尺寸不符，不能复用骨骼");byte[] chunk=new byte[65536];for(long left=size;left>0;){int n=(int)Math.min(left,chunk.length);bin.readFully(chunk,0,n);crc.update(chunk,0,n);left-=n;}check(crc.getValue()==expected,"已有模型数据校验失败，不能复用骨骼");
         for(Object raw:parts){Map<String,Object> p=Json.obj(raw,"part"),sk=Json.obj(p.get("skeleton"),"skeleton"),target=fingerprint(p.get("target"));
            check(p.get("target")==null||target!=null,"已有模型目标记录无效");if(target!=null&&ModelManifest.lowerLod((String)target.get("mesh")))return null;String name=Json.str(p.get("renderer"),"renderer",256);if(!seen.add(lower(name)))return null;
            int count=(int)Json.integer(p.get("bones"),"bones",1,512);if(target!=null){check(((Number)target.get("bones")).intValue()==count,"已有模型目标骨骼数不符");check(name.equalsIgnoreCase((String)target.get("renderer")),"已有模型目标渲染器不符");}
            List<String> names=new ArrayList<>();for(Object value:Json.arr(sk.get("bones"),"skeleton.bones",count,count)){String n=Json.str(value,"bone",256);check(n.indexOf('\t')<0&&n.indexOf('\n')<0&&n.indexOf('\r')<0,"已有模型骨骼名无效");names.add(n);}
            List<Object> view=Json.arr(sk.get("bindposes"),"bindposes",2,2);long offset=Json.integer(view.get(0),"bindposes offset",0,size),length=Json.integer(view.get(1),"bindposes size",64L*count,64L*count);check(offset<=size-length,"已有模型绑定矩阵越界");
            byte[] bytes=new byte[(int)length];bin.seek(offset);bin.readFully(bytes);ByteBuffer values=buf(bytes);while(values.hasRemaining())check(Float.isFinite(values.getFloat()),"已有模型绑定矩阵含无效数值");
            Bones b=new Bones(name,names,bytes,target);if(sk.get("parents")!=null){b.parents=new ArrayList<>();for(Object parent:Json.arr(sk.get("parents"),"parents",count,count))b.parents.add((int)Json.integer(parent,"parent",-1,count-1));}out.add(b);
        }}return out;
    }
    /** The original mesh's identity (model.hpp fingerprintOf); one that does not check out is left for the runtime to learn. */
    static Map<String,Object> fingerprint(Object v){
        if(!(v instanceof Map))return null;
        try{Map<String,Object> t=Json.obj(v,"target");Object mesh=t.get("mesh");check(mesh==null||(mesh instanceof String&&((String)mesh).length()<=256),"mesh");
            return Json.of("renderer",Json.str(t.get("renderer"),"renderer",256),"mesh",mesh==null?"":mesh,"vertices",Json.integer(t.get("vertices"),"vertices",1,500000),"submeshes",Json.integer(t.get("submeshes"),"submeshes",1,64),"bones",Json.integer(t.get("bones"),"bones",0,512));}
        catch(IllegalArgumentException e){return null;}
    }
    /**
     * Parts by the renderer their IB hash is on in the game (Options.deviceRenderers), before names: a mod names its parts
     * freely (Alyosha's Hat_Off is "Hood" in his mods), and a part no renderer name matches would go to Body and be
     * skinned with Body's bones. Without a bone library the renderer is added like the default ones (the runtime takes
     * its bones from the game); with one that lacks it, the part is left out rather than put on another renderer.
     */
    private static void deviceParts(Ini ini,List<Bones> bones,Map<String,String> map,Options o,StringBuilder log){
        if(o.deviceRenderers.isEmpty())return;boolean synthetic=true;for(Bones b:bones)synthetic&=b.synthetic;
        for(Section s:ini.sections.values()){if(!lower(s.name).startsWith("textureoverride"))continue;String h=null;boolean draws=false,indexed=false;
            for(String l:s.lines){String[] a=kv(l);if(a==null)continue;if(a[0].equals("hash"))h=lower(a[1].trim());if(a[0].equals("ib")||a[0].equals("draw")||a[0].equals("drawindexed")||a[0].equals("drawindexedinstanced"))draws=true;if(a[0].equals("ib")||a[0].equals("drawindexed")||a[0].equals("drawindexedinstanced"))indexed=true;}
            if(!o.sceneTargets.isEmpty()&&indexed&&h!=null)check(o.deviceRenderers.containsKey(h),"场景部件 "+s.name+" 的 hash "+h+" 没有可用的内置骨骼，不能套用其他网格");
            String r=h==null?null:o.deviceRenderers.get(h),part=s.name.substring(15);if(r==null||map.containsKey(lower(part)))continue;
            Bones have=null;for(Bones b:bones)if(b.name.equalsIgnoreCase(r))have=b;
            if(have==null&&(synthetic||o.indexedVulkan&&o.sceneTargets.isEmpty())){have=new Bones(r);bones.add(have);}
            if(have!=null){if(rigid(have))ini.rigidHashes.add(h);map.put(lower(part),have.name);if(draws)log.append(part).append(" -> ").append(have.name).append("（IB hash ").append(h).append(" 在设备 hash 表中是游戏的 ").append(have.name).append("）\n");}
            else{map.put(lower(part),"skip");if(draws)log.append(part).append("：IB hash ").append(h).append(" 在设备 hash 表中是游戏的 ").append(r).append("，骨骼库中没有它的记录，此部件不转换（让角色出场一次更新骨骼库后重新转换）\n");}}
    }
    private static Bones target(String part,List<Bones> bones,Map<String,String> map){String manual=map.get(lower(part));if(manual!=null){for(Bones b:bones)if(b.name.equalsIgnoreCase(manual))return b;throw new IllegalArgumentException("映射目标不存在："+manual);}String a=lower(part).replaceFirst("[a-z]$","");Bones best=null;int score=0;boolean tie=false;for(Bones b:bones){String n=lower(b.name).replaceFirst("_lod[0-9]+$","");int k=lower(part).endsWith(n)||a.endsWith(n)?n.length():0;if(k>score){score=k;best=b;tie=false;}else if(k>0&&k==score)tie=true;}check(!tie,"渲染器映射有歧义："+part);if(best!=null)return best;if(bones.size()==1)return bones.get(0);throw new IllegalArgumentException("请手工映射部件："+part);}
    static final class IntList {
        int[] data;int size;
        IntList(){this(1024);}
        IntList(int capacity){data=new int[capacity];}
        int size(){return size;}
        void reserve(int count){
            check(count>=0&&count<=15000000-size,"索引数超限");
            if(size+count>data.length)data=Arrays.copyOf(data,Math.min(15000000,Math.max(size+count,size+size/2)));
        }
        void add(int n){reserve(1);data[size++]=n;}
    }
    /** Per import, including all members of a bundle. A lossy result stays outside the live model
     * until confirmed. Do not hold the shared library lock while the user is deciding. */
    public static final class BoneReview implements AutoCloseable {
        long approvedStyles=STYLE_WARNING;
        private long links;
        private File pending, destination;
        private boolean replace;
        public long ignoredLinks(){return links;}
        public boolean needsConfirmation(){return pending!=null;}
        File output(File installed){return pending!=null?pending:installed;}

        void finish(File source,File dest,boolean allowReplace)throws Exception{
            if(links==0){commit(source,dest,allowReplace);return;}
            check(pending==null,"已有待确认的骨骼转换");
            File holder=Files.createTempDirectory(dest.getParentFile().toPath(),".bone-review-").toFile();
            File staged=new File(holder,dest.getName());
            try{Files.move(source.toPath(),staged.toPath(),StandardCopyOption.ATOMIC_MOVE);}
            catch(Exception ex){Files.deleteIfExists(holder.toPath());throw ex;}
            destination=dest;pending=staged;replace=allowReplace;
        }
        public void accept()throws Exception{
            check(pending!=null,"没有待确认的骨骼转换");
            commit(pending,destination,replace);
            close();
        }
        @Override public void close()throws IOException{
            if(pending!=null){remove(pending.getParentFile());pending=null;}
        }
        // Only modify vertices that have both a real out-of-range influence and a usable local one.
        // Do not normalize valid authored weights, or infer an attachment for a completely unbound vertex.
        void repair(float[] w,int[] ids,int count,String file,int vertex){
            validateIndexedWeights(w);
            float total=w[0]+w[1]+w[2]+w[3],kept=0;
            int bad=0;
            for(int k=0;k<4;k++)if(w[k]>0){
                if(Integer.compareUnsigned(ids[k],count)>=0)bad++;
                else kept+=w[k];
            }
            if(bad==0)return;
            check(kept>total*WEIGHT_EPSILON,"骨骼索引越界："+file+" 顶点 "+vertex+" 没有可保留的有效权重，无法忽略");
            for(int k=0;k<4;k++){
                if(Integer.compareUnsigned(ids[k],count)>=0){w[k]=0;ids[k]=0;}
                else w[k]/=kept;
            }
            links+=bad;
        }
    }
    private static int reviewLimit(Ini ini,Group group,Draw draw,File src)throws Exception{
        if(ini.review==null||rigid(group.bones)||ini.pcMatrixViews.containsKey(draw.hash))return 0;
        int recorded=ini.deviceBones.getOrDefault(draw.hash,0);
        int count=group.bones.synthetic?recorded:group.bones.count;
        if(count<=0||count>512||(ini.deviceBones.containsKey(draw.hash)&&recorded!=count))return 0;
        return ordinarySkinCommands(ini,src)?count:0;
    }
    private static void finishConversion(Options o,File tmp,File dest,StringBuilder log)throws Exception{
        ConversionProgress.at("正在保存转换结果",91);
        if(o.review!=null&&!o.sharedIni)o.review.finish(tmp,dest,o.replace);
        else commit(tmp,dest,o.replace);
        log.append(o.review!=null&&o.review.needsConfirmation()?"等待确认骨骼兼容：":"完成：").append(dest).append('\n');
    }
    /** Packed records keep retained vertex data out of thousands of Java objects and tiny arrays. */
    static final class PackedVertices {
        static final int STRIDE=112,CHUNK=4096;final List<byte[]> chunks=new ArrayList<>();int count,trimmed,requiredBones=1,extras=0;
        int size(){return count;}byte[] chunk(int i){return chunks.get(i/CHUNK);}int offset(int i){return i%CHUNK*STRIDE;}
        boolean unweighted(int i){return chunk(i)[offset(i)+108]!=0;}
        float position(int i,int axis){return buf(chunk(i)).getFloat(offset(i)+axis*4);}
        void copyWeights(int to,int from){System.arraycopy(chunk(from),offset(from)+32,chunk(to),offset(to)+32,32);chunk(to)[offset(to)+108]=0;}
        byte[] column(int stride,int field){byte[] out=new byte[count*stride];for(int i=0;i<count;i++)System.arraycopy(chunk(i),offset(i)+field,out,i*stride,stride);return out;}
    }
    /** A permutation is exact: move every attribute together and remap every index, without changing any triangle. */
    static final class WeightOrder {
        static final class Bucket {final IntList slots=new IntList(4);int cursor;}
        final Map<ByteBuffer,Bucket> buckets=new HashMap<>();final int count;
        WeightOrder(PackedVertices vertices){count=vertices.size();byte[] weights=vertices.column(32,32);for(int i=0;i<count;i++)buckets.computeIfAbsent(ByteBuffer.wrap(weights,32*i,32).slice(),k->new Bucket()).slots.add(i);}
        boolean align(Group group){if(group.vertices.size()!=count)return false;for(Bucket b:buckets.values())b.cursor=0;
            byte[] weights=group.vertices.column(32,32);int[] order=new int[count];for(int i=0;i<count;i++){Bucket b=buckets.get(ByteBuffer.wrap(weights,32*i,32).slice());if(b==null||b.cursor>=b.slots.size())return false;order[i]=b.slots.data[b.cursor++];}
            permute(group,order);return true;}
        static void permute(Group group,int[] order){
            int count=order.length;
            PackedVertices old=group.vertices,sorted=new PackedVertices();sorted.count=count;sorted.trimmed=old.trimmed;sorted.requiredBones=old.requiredBones;sorted.extras=old.extras;
            for(int i=0;i<count;i+=PackedVertices.CHUNK)sorted.chunks.add(new byte[PackedVertices.CHUNK*PackedVertices.STRIDE]);
            for(int i=0;i<count;i++)System.arraycopy(old.chunk(i),old.offset(i),sorted.chunk(order[i]),sorted.offset(order[i]),PackedVertices.STRIDE);
            for(int i=0;i<group.indices.size();i++)group.indices.data[i]=order[group.indices.data[i]];group.vertices=sorted;}
    }
    private static boolean usesCompute(Ini ini){
        for(Section section:ini.sections.values())if(lower(section.name).startsWith("customshader"))
            for(String line:section.lines){String[] field=kv(line);if(field!=null&&field[0].equals("cs"))return true;}
        return false;
    }
    // Compute addresses the original vertex IDs. Keep complete streams in file
    // order, remapping the packed IB and all attributes together. The runtime
    // independently verifies the entire source before accepting a GPU write.
    static void sourceOrder(Group g){
        int n=g.vertices.size(),next=0;int[] order=new int[n];boolean changed=false;
        for(int[] stream:g.compact.values())for(int slot:stream)if(slot!=0){
            if(slot<1||slot>n||next>=n)throw new IllegalStateException("无效的顶点流重排");
            changed|=slot-1!=next;order[slot-1]=next++;
        }
        if(changed&&next==n)WeightOrder.permute(g,order);
    }
    // Immutable file-backed views are borrowed by Rust for one range. Never
    // copy full vertex/index buffers onto the Java heap.
    static final class BufferCache extends LinkedHashMap<File,ByteBuffer> {
        BufferCache(){super(16,.75f,true);}
        @Override protected boolean removeEldestEntry(Map.Entry<File,ByteBuffer> e){return size()>16;}
        ByteBuffer stream(File file)throws IOException{
            ByteBuffer hit=get(file);if(hit!=null)return hit;
            try(java.nio.channels.FileChannel input=java.nio.channels.FileChannel.open(file.toPath(),StandardOpenOption.READ)){
                long bytes=input.size();check(bytes>0&&bytes<=256L<<20,"缓冲文件大小无效："+file);
                ByteBuffer view=input.map(java.nio.channels.FileChannel.MapMode.READ_ONLY,0,bytes).order(ByteOrder.LITTLE_ENDIAN);
                put(file,view);return view;
            }
        }
    }
    /** Submeshes and material rows of one renderer part in one variant combination. */
    static final class ComboRows {boolean runtimeCatalog;final List<int[]> subs=new ArrayList<>();final List<String[]> rows=new ArrayList<>();final List<Draw> authored=new ArrayList<>();String key(){StringBuilder s=new StringBuilder();for(int i=0;i<subs.size();i++)s.append(subs.get(i)[0]).append(',').append(subs.get(i)[1]).append(':').append(rows.get(i)[0]).append('#').append(rows.get(i)[1]).append(';');return s.toString();}}
    /** One renderer: union of every combination's vertices and index ranges, plus per-combination submeshes. */
    static final class Group {boolean splitAttributes;Bones bones;String name;PackedVertices vertices=new PackedVertices();IntList indices=new IntList();Map<String,int[]> compact=new LinkedHashMap<>();Map<String,int[]> ranges=new HashMap<>();Map<Integer,ComboRows> combos=new HashMap<>();List<Object> draws,runtimeDraws;
        final Map<String,Integer> sourceSlots=new HashMap<>(), sectionSlots=new HashMap<>();final List<Object> sourceDraws=new ArrayList<>();
        Group transparency;boolean vulkanOnly;
        Map<String,Object> sourceSkin;boolean ambiguousSkin;Integer pcMatrixView;
        Group(Bones b,String n){bones=b;name=n;} }
    static final class MaterialDef {String name;Resource diffuse,light,normal,glow,tattoo;boolean flipRows=true;}
    static final class Build {boolean indexedVulkan=false,resourceOnly=false;final LinkedHashMap<String,Group> groups=new LinkedHashMap<>();final LinkedHashMap<String,MaterialDef> materials=new LinkedHashMap<>();final BufferCache cache=new BufferCache();}
    /** Relative to this vertex's total: a little above one float32 ULP at 1. Unused exporter slots can contain a tiny
     * positive residue and a sentinel bone index. Remove that residue before checking indices; real weights still fail. */
    static final float WEIGHT_EPSILON=2e-7f;
    static int cleanWeights(float[] w,int[] ids,int boneCount){
        float sum=0;for(float x:w){check(Float.isFinite(x)&&x>=0,"非法权重");sum+=x;}check(Float.isFinite(sum),"非法权重");int trimmed=0;
        for(int k=0;k<4;k++){
            if(sum==0||w[k]/sum<=WEIGHT_EPSILON){if(w[k]>0)trimmed++;w[k]=0;ids[k]=0;}
            else check(ids[k]>=0&&ids[k]<boneCount,"骨骼索引越界：索引 "+ids[k]+"，骨骼数 "+boneCount+"，有效权重 "+(w[k]/sum));
        }
        return trimmed;
    }
    static void validateIndexedWeights(float[] weights){
        float sum=0;
        for(int k=0;k<4;k++){
            float w=weights[k];
            check(Float.isFinite(w)&&w>=0,"非法权重");
            sum+=w;
        }
        check(Float.isFinite(sum),"蒙皮权重总和溢出");
    }
    /** For a strict refusal: every vertex of the Blend buffer whose effective weights reach past the skeleton, the
     *  indices, and how many still sum to 1 without those links (links added on top of a complete set, as weights 1 and
     *  1; if they have no effect on PC, leaving them out is what PC shows), and how many have nothing left. */
    static String outOfRange(ByteBuffer bi,int boneCount){int n=bi.capacity()/32,bad=0,whole=0,none=0,min=Integer.MAX_VALUE,max=-1;
        for(int i=0;i<n;i++){float total=0,kept=0;boolean out=false;
            for(int k=0;k<4;k++){float x=bi.getFloat(i*32+4*k);if(Float.isFinite(x)&&x>0)total+=x;}
            if(!(total>0)||!Float.isFinite(total))continue;
            for(int k=0;k<4;k++){float x=bi.getFloat(i*32+4*k);int id=bi.getInt(i*32+16+4*k);if(!(Float.isFinite(x)&&x/total>WEIGHT_EPSILON))continue;
                if(id<0||id>=boneCount){out=true;min=Math.min(min,id);max=Math.max(max,id);}else kept+=x;}
            if(!out)continue;bad++;if(kept==0)none++;else if(Math.abs(kept-1)<=1e-3f)whole++;}
        return "此 Blend 文件 "+n+" 个顶点里 "+bad+" 个引用骨骼库外的骨骼（编号 "+min+".."+max+"，库内 0.."+(boneCount-1)+"）；其中 "+whole+" 个去掉这些关联后其余权重总和仍为 1，"+none+" 个的有效权重全在库外";}
    /** One vertex's four weights: the same bone listed twice added together, largest first, summing to 1; empty slots 0 on bone 0. */
    static void tidy(float[] w,int[] ids,ByteBuffer out){
        float[] tw=new float[4];int[] ti=new int[4];int n=0;
        for(int k=0;k<4;k++){if(!(w[k]>0))continue;int j=0;while(j<n&&ti[j]!=ids[k])j++;if(j<n)tw[j]+=w[k];else{tw[n]=w[k];ti[n]=ids[k];n++;}}
        Integer[] order=new Integer[n];for(int k=0;k<n;k++)order[k]=k;final float[] fw=tw;final int[] fi=ti;Arrays.sort(order,(x,y)->fw[x]!=fw[y]?Float.compare(fw[y],fw[x]):Integer.compare(fi[x],fi[y]));
        float sum=0;for(int k=0;k<n;k++)sum+=tw[k];
        for(int k=0;k<4;k++){out.putFloat(4*k,k<n?tw[order[k]]/sum:0f);out.putInt(16+4*k,k<n?ti[order[k]]:0);}}
    /** RGBA8, most-detailed level first, with each level in the same row order as the mesh UVs. */
    private static Map<String,Object> texture(Resource resource,boolean flipRows,boolean linear,int use,TextureDecoder decoder,BlobWriter blob,Map<String,Map<String,Object>> done)throws Exception {
        File f=resource.file;String key=textureIdentity(resource)+"|"+flipRows+"|"+linear+"|"+use;
        Map<String,Object> known=done.get(key);if(known!=null)return known;
        if(decoder.cacheRoot()!=null){
            ConversionTextures.Entry entry=blob.batch==null?
                new ConversionTextures.Plan(f,ConversionTextures.MODEL,linear,resource.colorSpace,use,flipRows,false,0,null)
                    .prepare(decoder,ConversionProgress.current.get(),85):blob.batch.get(key);
            Map<String,Object> packed=entry.model(blob);done.put(key,packed);return packed;
        }
        String ext=lower(f.getName());check(ConversionTextures.supported(ext),"当前转换器支持 DDS / PNG / JPEG 纹理："+f);
        byte[] source=read(f),raw=decoder.decodeModel(source,linear,resource.colorSpace);check(raw.length>=8,"纹理解码返回值无效");
        ByteBuffer h=buf(raw);int w=h.getInt(),y=h.getInt(),levels=1,color=resource.colorSpace,offset=8;
        check(w>0&&y>0&&w<=8192&&y<=8192,"纹理解码尺寸无效");
        boolean chain=raw.length!=8+4L*w*y;
        if(chain){
            check(raw.length>=16&&w<=1024&&y<=1024,"纹理 mipmap 头无效");
            levels=h.getInt();color=h.getInt();offset=16;
            check(levels==32-Integer.numberOfLeadingZeros(Math.max(w,y))&&color>=0&&color<=2,"纹理 mipmap 或色彩空间无效");
            long bytes=offset;
            for(int i=0,mw=w,mh=y;i<levels;i++,mw=Math.max(1,mw/2),mh=Math.max(1,mh/2))bytes+=4L*mw*mh;
            check(raw.length==bytes,"纹理 mipmap 数据不完整");
        }
        byte[] pixels=Arrays.copyOfRange(raw,offset,raw.length);
        while(w>1024||y>1024){int nw=Math.max(1,w/2),nh=Math.max(1,y/2);byte[] n=new byte[nw*nh*4];for(int j=0;j<nh;j++)for(int i=0;i<nw;i++)for(int c=0;c<4;c++){int sum=0,count=0;for(int dy=0;dy<2&&j*2+dy<y;dy++)for(int dx=0;dx<2&&i*2+dx<w;dx++){sum+=pixels[((j*2+dy)*w+i*2+dx)*4+c]&255;count++;}n[(j*nw+i)*4+c]=(byte)(sum/count);}pixels=n;w=nw;y=nh;}
        if(flipRows){
            byte[] row=new byte[4*w];int first=0;
            for(int i=0,mw=w,mh=y;i<levels;i++,mw=Math.max(1,mw/2),mh=Math.max(1,mh/2)){
                int stride=mw*4;
                for(int j=0;j<mh/2;j++){
                    int top=first+j*stride,bottom=first+(mh-1-j)*stride;
                    System.arraycopy(pixels,top,row,0,stride);System.arraycopy(pixels,bottom,pixels,top,stride);System.arraycopy(row,0,pixels,bottom,stride);
                }
                first+=stride*mh;
            }
        }
        List<Object> location=blob.put(pixels);
        Map<String,Object> t=Json.of("width",w,"height",y,"data",location);
        if(levels>1)t.put("mips",levels);
        if(color!=DDS_COLOR_DEFAULT)t.put("colorSpace",color==DDS_COLOR_LINEAR?"linear":"srgb");
        GpuTextures.writeModel(blob.dir,"m-"+location.get(0),t,decoder,source,ConversionTextures.dds(source),
                               pixels,w,y,levels,color,linear,use,flipRows);
        done.put(key,t);return t;
    }
    /** Draws of one variable assignment, each resolved to its target renderer. */
    private static LinkedHashMap<Draw,Bones> resolve(Ini ini,File src,List<Bones> boneRecords,Map<String,String> mapping,Map<String,Integer> vars,Map<String,Resource> rs,StringBuilder log,String fallback)throws Exception {
        // The initial state may legitimately have geometry replacement disabled (e.g. Shenhe's $vision=1).
        // Reject a mod only after examining all available assignments, not before its active state is visited.
        List<Draw> core=ini.coreDraws==null?null:ini.coreDraws.get(vars);List<Draw> draws=new ArrayList<>();
        if(core!=null)for(Draw d:core){Draw x=new Draw(d.part,d.bindings,d.count,d.start);x.base=d.base;x.hash=d.hash;x.issuer=d.issuer;draws.add(x);}else draws=drawCalls(ini,vars,rs,mapping);
        thisTextures(ini,vars,draws,rs);
        if(draws.isEmpty())return new LinkedHashMap<>();
        if(ini.resourceOnly){
            LinkedHashMap<Draw,Bones> result=new LinkedHashMap<>();
            Map<String,Bones> groups=new LinkedHashMap<>();
            for(Draw d:draws){
                check(d.hash.matches("[0-9a-f]{8}"),"缺少原始 IB hash：["+d.part+"]");
                Resource position=stream(rs,d.bindings,0);
                boolean isRigid=position.stride==28||unbound(d.bindings.get(streamKey(1)));
                Bones part=groups.get(d.hash);
                if(part==null){
                    part=new Bones("IB_"+d.hash);part.rigid=isRigid;groups.put(d.hash,part);
                }
                check(part.rigid==isRigid,"同一个原始 IB 同时绑定静态和蒙皮顶点流："+d.hash);
                result.put(d,part);
            }
            return result;
        }
        LinkedHashMap<Draw,Bones> targets=new LinkedHashMap<>();Map<String,Bones> byHash=new HashMap<>();List<Draw> pending=new ArrayList<>();
        for(Draw d:draws){if("skip".equalsIgnoreCase(mapping.get(lower(d.part))))continue;try{Bones b=target(d.part,boneRecords,mapping);targets.put(d,b);if(!d.hash.isEmpty()){Bones prev=byHash.putIfAbsent(d.hash,b);check(prev==null||prev==b,"同一 IB hash 的部件映射到了不同渲染器："+d.hash);}}catch(IllegalArgumentException e){if(d.hash.isEmpty()||mapping.containsKey(lower(d.part)))throw e;pending.add(d);}}
        Bones fallbackBones=null;if(fallback!=null)for(Bones b:boneRecords)if(b.name.equalsIgnoreCase(fallback))fallbackBones=b;
        for(Draw d:pending){Bones b=byHash.get(d.hash);if(b==null&&fallbackBones!=null){b=fallbackBones;byHash.put(d.hash,b);if(log!=null)log.append(d.part).append(" -> ").append(b.name).append("（未匹配到渲染器名，按默认渲染器）\n");targets.put(d,b);continue;}check(b!=null,"请手工映射部件："+d.part+"（同一 hash 的其他部件也没有匹配到渲染器）");targets.put(d,b);if(log!=null)log.append(d.part).append(" -> ").append(b.name).append("（按同一 IB hash 推定）\n");}
        LinkedHashMap<Draw,Bones> ordered=new LinkedHashMap<>();for(Draw d:draws)if(targets.containsKey(d))ordered.put(d,targets.get(d));
        skiffStreams(ordered,rs,log);
        return ordered;
    }
    private static void skiffStreams(Map<Draw,Bones> draws,Map<String,Resource> rs,StringBuilder log)throws Exception {
        for(Map.Entry<Draw,Bones> entry:draws.entrySet()){
            Draw draw=entry.getKey();if(!draw.hash.equals("1ef85754")||!rigid(entry.getValue()))continue;
            Resource ib=resource(rs,draw.bindings.get("ib"));if(ib==null||!lower(ib.format).contains("r16_uint")||ib.file.length()>(2L<<20))continue;
            ByteBuffer indices=buf(read(ib.file));int end=draw.count<0?indices.limit()/2:draw.start+draw.count;
            if(draw.start<0||end<draw.start||end>indices.limit()/2)continue;
            int max=-1;for(int i=draw.start;i<end;i++)max=Math.max(max,indices.getShort(i*2)&65535);
            Resource pos=stream(rs,draw.bindings,0),uv=stream(rs,draw.bindings,2);
            if(max<pos.file.length()/pos.stride&&max<uv.file.length()/uv.stride)continue;
            // The original skiff INI reuses the full-resolution Body IB in its LOD2 section.
            Draw source=null;
            for(Draw candidate:draws.keySet()){
                if(!candidate.hash.equals("ddcd0f8b")||!rigid(draws.get(candidate)))continue;
                Resource other=resource(rs,candidate.bindings.get("ib"));if(other==null||!ib.file.equals(other.file)||!ib.format.equals(other.format))continue;
                Resource p=stream(rs,candidate.bindings,0),t=stream(rs,candidate.bindings,2);
                if(max<p.file.length()/p.stride&&max<t.file.length()/t.stride){source=candidate;break;}
            }
            if(source!=null){for(int channel:new int[]{0,2})draw.bindings.put(streamKey(channel),source.bindings.get(streamKey(channel)));
                if(log!=null)log.append(draw.part).append("：复用同一索引流对应的完整浪船顶点\n");}
        }
    }
    // Older GIMI exports can use an IB absent from the current PC capture. Only
    // accept the complete, direct four-resource set from one part. A lone
    // "Diffuse" label is unreliable on exports with a leading normal map.
    private static boolean legacyAuxiliarySet(Section section){
        String[] slots=new String[4];
        for(String line:section.lines){
            String[] field=kv(line);
            if(field==null)return false;
            String key=field[0];
            if(key.equals("hash")||key.equals("match_first_index")||key.equals("ib"))continue;
            // Conditions, commands and rebinds need per-draw evaluation.
            if(!key.matches("ps-t[0-3]"))return false;
            int slot=key.charAt(4)-'0';
            if(slots[slot]!=null)return false;
            slots[slot]=lower(field[1]);
        }
        if(slots[0]==null||!slots[0].startsWith("resource")||!slots[0].endsWith("diffuse"))return false;
        String part=slots[0].substring(0,slots[0].length()-"diffuse".length());
        return (part+"lightmap").equals(slots[1])&&(part+"metalmap").equals(slots[2])
            &&(part+"shadowramp").equals(slots[3]);
    }
    static void indexMaterialLayouts(Ini ini,Options o){
        for(Section section:ini.sections.values()){
            if(!lower(section.name).startsWith("textureoverride"))continue;
            String hash="",first="";
            for(String line:section.lines){
                String[] field=kv(line);if(field==null)continue;
                if(field[0].equals("hash"))hash=lower(field[1]);
                if(field[0].equals("match_first_index"))first=field[1].trim();
            }
            List<String> roles=o.materialLayouts.get(hash+"#"+first);
            if(roles!=null)ini.materialLayouts.put(lower(section.name),new int[]{
                roles.indexOf("diffuse"),roles.indexOf("lightmap"),roles.indexOf("normal")});
            Integer mask=o.auxiliarySlots.get(hash+"#"+first);
            if(mask==null&&roles==null&&!first.isEmpty()&&legacyAuxiliarySet(section))mask=0xf;
            if(mask!=null)ini.auxiliaryDraws.put(lower(section.name),mask);
        }
    }
    // Register layout at the call site. Public material calls snapshot their
    // own arguments, so later PS rebinds must not overwrite the snapshot.
    private static final int[] BASIC_SLOTS={0,1,-1}, NORMAL_SLOTS={1,2,0}, EXTENDED_SLOTS={2,3,0};
    private static int[] materialSlots(int mask,boolean orfix,int auxiliary,int[] captured){
        if(!orfix&&captured!=null&&mask==(captured[2]<0?3:7))return captured;
        if(!orfix&&(mask&7)==7&&(mask&auxiliary)==mask)return BASIC_SLOTS;
        if(orfix&&(mask&12)==12)return EXTENDED_SLOTS;
        if((mask&6)==6||(orfix&&(mask&4)!=0))return NORMAL_SLOTS;
        return BASIC_SLOTS;
    }
    static String materialRole(int mask,boolean orfix,int slot,int auxiliary){
        return materialRole(mask,orfix,slot,auxiliary,null);
    }
    static String materialRole(int mask,boolean orfix,int slot,int auxiliary,int[] captured){
        int[] layout=materialSlots(mask,orfix,auxiliary,captured);
        if(slot==layout[0])return "diffuse";
        if(slot==layout[1])return "lightmap";
        if(slot>=0&&slot==layout[2])return "normal";
        return "unknown";
    }
    private static Resource[] textures(Ini ini,Draw d,Map<String,Resource> rs){
        Map<String,String> bindings=d.bindings;
        if(bindings.containsKey("mat-nn-color")){
            String color=bindings.get("mat-nn-color"),mask=bindings.get("mat-nn-light");
            return new Resource[]{unbound(color)?null:resource(rs,color),unbound(mask)?null:resource(rs,mask),null};
        }
        boolean orfix=bindings.containsKey("mat-or0");
        String prefix=orfix?"mat-or":"ps-t";
        String[] slots=new String[4];
        int mask=0;
        for(int slot=0;slot<slots.length;slot++){
            String ref=bindings.get(prefix+slot);
            if(!unbound(ref)){slots[slot]=ref;mask|=1<<slot;}
        }
        int auxiliary=ini.auxiliaryDraws.isEmpty()?0:ini.auxiliaryDraws.getOrDefault("textureoverride"+lower(d.part),0);
        int[] layout=materialSlots(mask,orfix,auxiliary,ini.materialLayouts.get("textureoverride"+lower(d.part)));
        String[] gimi={"mat-diffuse","mat-lightmap","mat-normalmap","mat-natlanglow","mat-natlantattoo"};
        Resource[] out=new Resource[gimi.length];
        for(int k=0;k<out.length;k++){
            String ref=bindings.get(gimi[k]);
            if(k<layout.length&&unbound(ref)&&layout[k]>=0)ref=slots[layout[k]];
            if(!unbound(ref))out[k]=resource(rs,ref);
        }
        String[] viaThis={"this:diffuse","this:lightmap","this:normalmap"};
        for(int k=0;k<3;k++){
            // A texture-hash override can replace an inherited game view, not an explicit unbind.
            if(out[k]!=null||!bindings.containsKey(viaThis[k]))continue;
            if(layout[k]>=0&&"null".equalsIgnoreCase(bindings.get(prefix+layout[k])))continue;
            out[k]=resource(rs,bindings.get(viaThis[k]));
        }
        return out;}
    // A hash override only fills an inherited view. The shared Vulkan INI resolves
    // unknown or ambiguous views on the real draw. Standalone legacy conversions
    // without that companion can still use a section hint if no hash data exists.
    private static void thisTextures(Ini ini,Map<String,Integer> vars,List<Draw> draws,Map<String,Resource> rs){
        List<String[]> ov=new ArrayList<>();   // {texture hash, section name, resource}
        for(Section s:ini.sections.values()){if(!lower(s.name).startsWith("textureoverride"))continue;Evaluated e=new Evaluated(ini,s,vars,rs);String t=e.bindings.get("this");
            if(unbound(t)||e.declaresDraw||!e.draws.isEmpty())continue;boolean buffers=false;for(String k:e.bindings.keySet())buffers|=k.equals("ib")||k.matches("vb[0-9]+");if(buffers)continue;
            ov.add(new String[]{lower(e.hash),s.name,t});}
        if(ov.isEmpty())return;
        for(Draw d:draws){Section s=ini.sections.get("textureoverride"+lower(d.part));if(s==null)continue;String first="";
            for(String l:s.lines){String[] a=kv(l);if(a!=null&&a[0].equals("match_first_index"))first=a[1].trim();}
            Map<String,String[]> selected=new LinkedHashMap<>();
            Set<String> ambiguous=new HashSet<>();
            for(String[] o:ov){
                List<String[]> hits=ini.pcTextures.get(o[0]);
                String role=null,why=null;
                if(hits!=null&&!hits.isEmpty()){
                    Set<String> roles=new HashSet<>();
                    for(String[] hit:hits)if(hit[0].equals(lower(d.hash))&&hit[1].equals(first))roles.add(hit[2]);
                    if(roles.size()!=1)continue;
                    role=roles.iterator().next();why="PC 数据库";
                }else if(!ini.runtimeTextureOverrides){
                    String stem=lower(d.part).replaceAll("[^a-z0-9]","");
                    String name=lower(o[1].substring(15)).replaceAll("[^a-z0-9]","");
                    for(String channel:new String[]{"diffuse","lightmap","normalmap"}){
                        if(name.equals(stem+channel)){role=channel;why="段名";break;}
                    }
                }
                if(role==null)continue;
                String[] previous=selected.putIfAbsent(role,new String[]{o[1],o[2],why});
                if(previous!=null&&!previous[1].equals(o[2]))ambiguous.add(role);
            }
            for(Map.Entry<String,String[]> entry:selected.entrySet()){
                String role=entry.getKey();String[] pick=entry.getValue();
                if(ambiguous.contains(role)||d.bindings.containsKey("this:"+role))continue;
                d.bindings.put("this:"+role,pick[1]);
                ini.compatibility.add("贴图替换 ["+pick[0]+"]（this =）→ "+d.part+" 的"+
                    (role.equals("diffuse")?"颜色贴图":role.equals("lightmap")?"光照贴图":"法线贴图")+"（依据"+pick[2]+"）");
            }
        }
    }
    // A self-contained static mesh has no live state to share with the
    // other INIs. Reject conditional draws, dynamic bindings and callbacks.
    private static boolean staticBundlePart(Ini ini,Build build){
        if(!ini.resourceOnly||build.groups.isEmpty()||build.groups.values().stream().anyMatch(g->!rigid(g.bones)))return false;
        return staticCommands(ini);
    }
    static boolean staticCommands(Ini ini){
        for(Section section:ini.sections.values()){
            String name=lower(section.name);
            if(name.startsWith("resource")){
                for(String line:section.lines){
                    String[] field=kv(line);
                    if(field==null||line.contains("$")||!field[0].matches("type|stride|format|filename"))return false;
                }
                continue;
            }
            if(!name.startsWith("textureoverride"))return false;
            for(String line:section.lines){
                String[] a=kv(line);
                if(a==null||line.contains("$"))return false;
                String value=lower(a[1]);
                switch(a[0]){
                    case "hash":case "match_first_index":break;
                    case "handling":if(!value.equals("skip"))return false;break;
                    case "drawindexed":if(!value.equals("auto"))return false;break;
                    case "run":if(!MATERIAL_CALLS.containsKey(value))return false;break;
                    default:if(!a[0].matches("ib|vb0|ps-t[0-3]")||!value.startsWith("resource"))return false;
                }
            }
        }
        return true;
    }
    private static boolean rigid(Bones b){return b.rigid||(b.target!=null&&((Number)b.target.get("bones")).intValue()==0);}
    private static String path(Resource r){return r==null?"-":r.file.getPath();}
    private static String textureIdentity(Resource r){return r==null?"-":path(r)+"|"+r.colorSpace;}
    // All overrides of the same IB range share a slot, even if their names
    // differ. Include inactive ranges so switching variants keeps the ordering.
    private static int slot(Ini ini,Draw draw){
        if(ini.materialSlots==null){
            ini.materialSlots=new HashMap<>();
            int unindexed=0;
            Map<String,TreeMap<Long,List<String>>> ranges=new HashMap<>();
            for(Section section:ini.sections.values()){
                if(!lower(section.name).startsWith("textureoverride"))continue;
                String hash="";long first=-1;
                for(String line:section.lines){
                    String[] pair=kv(line);if(pair==null)continue;
                    if(pair[0].equals("hash"))hash=lower(pair[1]);
                    if(pair[0].equals("match_first_index"))try{first=Long.parseLong(pair[1]);}
                    catch(NumberFormatException ignored){}
                }
                if(hash.isEmpty()){
                    // Legacy unindexed sections must still identify distinct conditional draws.
                    if(declaresDraw(ini,section,new HashSet<>()))
                        ini.materialSlots.put("|"+lower(section.name.substring(15)),unindexed++);
                    continue;
                }
                if(first<0)continue;
                ranges.computeIfAbsent(hash,k->new TreeMap<>()).computeIfAbsent(first,k->new ArrayList<>())
                    .add(hash+"|"+lower(section.name.substring(15)));
            }
            for(TreeMap<Long,List<String>> parts:ranges.values()){
                int index=0;
                for(List<String> aliases:parts.values()){
                    for(String key:aliases)ini.materialSlots.put(key,index);
                    index++;
                }
            }
        }
        return checkedSlot(ini.materialSlots.getOrDefault(draw.hash+"|"+lower(draw.part),0));
    }
    private static int checkedSlot(int s){check(s<64,"材质槽越界");return s;}
    /** Draw conditions refer to the original draw, never to drawindexed's replacement range. Keep only exact rules. */
    private static int sourceDraw(Ini ini,Group g,Draw draw){
        return g.sectionSlots.computeIfAbsent(lower(draw.part)+"|"+draw.hash,k->readSourceDraw(ini,g,draw));
    }
    private static int readSourceDraw(Ini ini,Group g,Draw draw){
        Map<String,Object> rule=sourceRule(ini,draw.part,draw.hash);
        if(rule==null)return -1;
        String key=rule.getOrDefault("gpu",draw.hash)+"|"+rule.get("first")+"|"+rule.get("count");
        Integer existing=g.sourceSlots.get(key);if(existing!=null)return existing;
        int slot=g.sourceDraws.size();if(slot>=64)return -1;
        rule.put("slot",slot);g.sourceSlots.put(key,slot);g.sourceDraws.add(rule);return slot;
    }
    private static Map<String,Object> sourceRule(Ini ini,String part,String hash){
        Section s=ini.sections.get("textureoverride"+lower(part));if(s==null)return null;
        Long first=null,count=null;String gpu=null;
        try{for(String line:s.lines){String[] a=kv(line);if(a==null)continue;
            if(a[0].equals("match_first_index"))first=Long.parseLong(a[1].trim());
            if(a[0].equals("match_index_count"))count=Long.parseLong(a[1].trim());
            if(a[0].equals("match_vulkan"))gpu=lower(a[1].trim());
            if(a[0].startsWith("match_")&&!a[0].equals("match_first_index")&&!a[0].equals("match_index_count")&&!a[0].equals("match_priority")&&!a[0].equals("match_vulkan")&&!a[0].equals("match_vulkan_skin"))return null;}}
        catch(NumberFormatException e){return null;}
        if((first!=null&&(first<0||first>0xffffffffL))||(count!=null&&(count<=0||count>0xffffffffL)))return null;
        if(gpu!=null){
            check(!gpu.isEmpty()&&gpu.length()<=512&&first!=null&&count!=null,"match_vulkan 必须同时提供 match_first_index 和 match_index_count");
        }else if(!hash.matches("[0-9a-f]{8}"))return null;
        Map<String,Object> rule=gpu==null?Json.of("ib",hash):Json.of("gpu",gpu);
        if(gpu!=null&&hash.matches("[0-9a-f]{8}"))rule.put("logicIb",hash);
        if(first!=null)rule.put("first",first);if(count!=null)rule.put("count",count);
        return rule;
    }
    // Keep the verified stock matrix view only while the original commands leave it intact.
    private static boolean ordinarySkinCommands(Ini ini,File src)throws Exception{
        if(ini.ordinarySkinCommands!=null)return ini.ordinarySkinCommands;
        boolean ordinary=true;
        outer:for(File file:logicSet(ini,src)){
            for(String raw:ModConfig.source(file).split("\\r?\\n")){
                String line=lower(clean(raw));
                if(line.isEmpty())continue;
                if(line.startsWith("[")){
                    if(!line.matches("\\[(?:textureoverride|resource|key|commandlist)[^\\]]+\\]|\\[(?:constants|present)\\]")){ordinary=false;break outer;}
                    continue;
                }
                if(line.startsWith("if ")||line.startsWith("elif ")||line.startsWith("else if ")||line.equals("else")||line.equals("endif"))continue;
                String[] assignment=kv(line);
                if(assignment==null){
                    if(line.matches("(?:global |persist )+\\$[a-z0-9_]+"))continue;
                    ordinary=false;break outer;
                }
                String key=assignment[0].replaceFirst("^(?:pre|post)\\s+","");
                if(key.equals("run")&&lower(assignment[1]).matches("commandlist[a-z0-9_.]+")&&ini.sections.containsKey(lower(assignment[1])))continue;
                if(key.matches("(?:(?:global|persist) )*\\$[a-z0-9_]+|namespace|hash|match_first_index|match_index_count|handling|draw|drawindexed|ib|vb[012]|ps-t[0-9]+|type|stride|format|filename|key|back|condition"))continue;
                ordinary=false;break outer;
            }
        }
        ini.ordinarySkinCommands=ordinary;
        return ordinary;
    }
    private static boolean providerSource(Ini ini,Map<String,Resource> resources,Evaluated provider,int kind,Resource actual){
        String name=provider.bindings.get(streamKey(kind));
        if(unbound(name))return false;
        if(identity(actual).equals(identity(resource(resources,name))))return true;
        for(String alternate:ini.providerChoices.getOrDefault(providerId(provider.name,kind),Collections.emptyMap()).values())
            if(identity(actual).equals(identity(resource(resources,alternate))))return true;
        return false;
    }
    private static void recordSourceSkin(Ini ini,Group group,Draw draw,List<Evaluated> providers,Map<String,Resource> resources,Resource position,Resource blend){
        if(group.ambiguousSkin)return;
        Set<String> positions=new HashSet<>(),blends=new HashSet<>();
        for(Evaluated provider:providers){
            if(providerSource(ini,resources,provider,0,position))positions.add(provider.hash);
            if(providerSource(ini,resources,provider,1,blend))blends.add(provider.hash);
        }
        String[] stock=ini.pcSkin.get(draw.hash);
        if(stock!=null){
            if(positions.contains(stock[0]))positions.retainAll(Collections.singleton(stock[0]));
            if(blends.contains(stock[1]))blends.retainAll(Collections.singleton(stock[1]));
        }
        int view=!ini.pcMatrixViews.isEmpty()&&stock!=null&&positions.equals(Collections.singleton(stock[0]))&&blends.equals(Collections.singleton(stock[1]))
            ?ini.pcMatrixViews.getOrDefault(draw.hash,0):0;
        if(group.pcMatrixView==null)group.pcMatrixView=view;
        else if(group.pcMatrixView!=view)group.pcMatrixView=0;
        Map<String,Object> evidence=new LinkedHashMap<>();
        // One checked override writing two slots is not evidence of two original VB hashes.
        if(positions.size()==1&&positions.equals(blends)&&ini.pairedTriggers.containsValue(positions.iterator().next())){
            positions.clear();blends.clear();
        }
        if(positions.size()==1&&blends.size()==1){
            evidence.put("position",positions.iterator().next());evidence.put("blend",blends.iterator().next());
        }
        if(positions.isEmpty()&&blends.isEmpty()&&ini.pcSkin.containsKey(draw.hash)){
            String[] inputs=ini.pcSkin.get(draw.hash);
            evidence.put("position",inputs[0]);evidence.put("blend",inputs[1]);
        }
        Section section=ini.sections.get("textureoverride"+lower(draw.part));
        if(section!=null)for(String line:section.lines){
            String[] a=kv(line);
            if(a!=null&&a[0].equals("match_vulkan_skin")&&!a[1].isEmpty()&&a[1].length()<=512)evidence.put("vulkan",lower(a[1]));
        }
        if(group.sourceSkin==null)group.sourceSkin=evidence;
        else if(!group.sourceSkin.equals(evidence))group.ambiguousSkin=true;
    }
    /** What a combination draws, without reading buffers: used to find the variables that actually change the model. */
    private static String signature(Ini ini,File src,List<Bones> boneRecords,Map<String,String> mapping,Map<String,Integer> vars,String fallback)throws Exception{
        Map<String,Resource> rs=resources(ini,src,vars);LinkedHashMap<Draw,Bones> resolved=resolve(ini,src,boneRecords,mapping,vars,rs,null,fallback);
        StringBuilder s=new StringBuilder(!resolved.isEmpty()||geometryOverride(ini,vars,rs)?"replace\n":"original\n");
        for(Map.Entry<Draw,Bones> e:resolved.entrySet()){Draw d=e.getKey();Resource[] t=textures(ini,d,rs);
            s.append(e.getValue().name).append('|').append(d.part).append('#').append(slot(ini,d)).append('|').append(path(stream(rs,d.bindings,0))).append('|').append(path(rigid(e.getValue())?null:stream(rs,d.bindings,1))).append('|').append(path(stream(rs,d.bindings,2))).append('|').append(path(resource(rs,d.bindings.get("ib")))).append('|').append(d.start).append('|').append(d.base).append('|').append(d.count).append('|').append(textureIdentity(t[0])).append('|').append(textureIdentity(t[1])).append('|').append(textureIdentity(t[2]));
            for(String field:MATERIAL_FIELDS)if(d.bindings.containsKey(field))s.append('|').append(field).append('=').append(d.bindings.get(field));
            s.append('\n');}
        return s.toString();}
    private static void collect(Ini ini,File src,List<Bones> boneRecords,Map<String,String> mapping,Map<String,Integer> vars,int combo,Build b,StringBuilder log,String fallback)throws Exception {
        Map<String,Resource> rs=resources(ini,src,vars);LinkedHashMap<Draw,Bones> targets=resolve(ini,src,boneRecords,mapping,vars,rs,combo==0?log:null,fallback);
        List<Evaluated> skinProviders=new ArrayList<>();
        if(b.indexedVulkan)for(Section section:ini.sections.values()){
            if(!lower(section.name).startsWith("textureoverride"))continue;
            try{
                Evaluated provider=new Evaluated(ini,section,vars,rs);
                if(!provider.declaresDraw&&!provider.bindings.containsKey("ib")&&provider.hash.matches("[0-9a-f]{8}"))skinProviders.add(provider);
            }catch(IllegalArgumentException ignored){}
        }
        for(Map.Entry<Draw,Bones> entry:targets.entrySet()){Draw d=entry.getKey();Bones target=entry.getValue();Group g=b.groups.computeIfAbsent(lower(target.name),k->new Group(target,"Part"+b.groups.size()));
            boolean rigid=rigid(target);int sourceSlot=sourceDraw(ini,g,d);
            int boneLimit=b.indexedVulkan&&sourceSlot>=0&&!rigid?512:target.count;
            Resource pos=stream(rs,d.bindings,0),blend=rigid?new Resource(pos.file,32,""):stream(rs,d.bindings,1),tex=stream(rs,d.bindings,2),indices=resource(rs,d.bindings.get("ib"));check(indices!=null,"缺少索引流");
            if(b.indexedVulkan&&sourceSlot>=0&&!rigid)recordSourceSkin(ini,g,d,skinProviders,rs,pos,blend);

            Resource[] tx=textures(ini,d,rs);
            boolean flipV=rigid||tx[0]!=null;
            int[] range=packRange(g,b,d,pos,blend,tex,indices,boneLimit,flipV,ini.review,reviewLimit(ini,g,d,src));
            if(g.pcMatrixView!=null&&g.pcMatrixView>0&&g.vertices.requiredBones>g.pcMatrixView&&
                (sourceSlot<0||g.ambiguousSkin||!ordinarySkinCommands(ini,src)))
                throw new IllegalArgumentException("蒙皮索引超过 PC 原版矩阵视图，存在未确认的额外绑定或绘制命令");
            ComboRows rows=g.combos.computeIfAbsent(combo,k->new ComboRows());
            if(tx[0]!=null&&tx[1]!=null&&tx[2]!=null)
                ini.compatibility.add("按绘制时的 GIMI 材质槽及公共命令快照绑定贴图，优先于文件名");
            MaterialDef m=packedMaterial(b,tx,flipV);
            int materialSlot=slot(ini,d);
            rows.rows.add(new String[]{m.name,Integer.toString(materialSlot),sourceSlot<0?"":Integer.toString(sourceSlot)});rows.subs.add(range);
            if(b.indexedVulkan)rows.authored.add(d);
        }
    }
    private static int[] packRange(Group g,Build b,Draw d,Resource pos,Resource blend,Resource tex,
                                   Resource indices,int boneLimit,boolean flipV,BoneReview review,int limit)throws Exception {
        boolean rigid=rigid(g.bones);
        ConversionProgress.at("正在转换顶点和蒙皮权重",36);
        int stride=indexStride(indices),count=indexCount(d,indices.file.length(),stride);
        String streamId=vertexStreams(pos,blend,tex,rigid,flipV);
        String rangeKey=indexRange(d,streamId,indices,stride,count);
        int[] range=g.ranges.get(rangeKey);
        if(range!=null)return range;
        check((rigid&&pos.stride==28)||(pos.stride>=40&&(rigid||blend.stride==32)&&texcoordStride(tex.stride)),"顶点流 stride 不兼容");
        ByteBuffer p=b.cache.stream(pos.file),bl=rigid?null:b.cache.stream(blend.file);
        ByteBuffer t=pos.stride==28?null:b.cache.stream(tex.file),ix=b.cache.stream(indices.file);
        int available=p.capacity()/pos.stride;
        if(bl!=null)available=Math.min(available,bl.capacity()/32);
        if(t!=null)available=Math.min(available,t.capacity()/tex.stride);
        int[] remap=g.compact.get(streamId);
        if(remap==null){remap=new int[available];g.compact.put(streamId,remap);}
        PackedVertices vertices=g.vertices;
        int start=g.indices.size();g.indices.reserve(count);
        int[] args={pos.stride,tex.stride,boneLimit,limit,flipV?1:0,b.resourceOnly?1:0,stride,d.start,count,d.base,vertices.count,0,0,0,0};
        // At most one partial chunk is shared with the preceding range.
        byte[][] chunks=vertices.chunks.toArray(new byte[(500000+PackedVertices.CHUNK-1)/PackedVertices.CHUNK][]);
        int err=ConversionIO.pack(new ByteBuffer[]{p,bl,t,ix},args,remap,chunks,g.indices.data,start);
        if(err!=0){
            String[] reasons={"","顶点索引与 baseVertex 超出顶点流范围","非法几何数值","非法 UV","非法权重或权重总和溢出",
                "骨骼索引越界","骨骼索引越界，没有可保留的有效权重，无法忽略","不支持的 Packed28 位置格式","不支持的 Packed28 法线格式",
                "顶点流 stride 不兼容","顶点数超限","写入顶点失败"};
            String detail="";
            if(err>=4&&err<=6&&bl!=null){
                float[] weights=new float[4];int[] ids=new int[4];
                for(int k=0;k<4;k++){weights[k]=bl.getFloat(args[14]*32+k*4);ids[k]=bl.getInt(args[14]*32+16+k*4);}
                detail=" ["+blend.file.getName()+" vertex="+args[14]+" rawWeights="+Arrays.toString(weights)+" rawIndices="+Arrays.toString(ids)+"]";
                if(err==5)detail+="；"+outOfRange(bl,boneLimit);
            }
            throw new IllegalArgumentException(reasons[err]+detail);
        }
        while(vertices.chunks.size()*PackedVertices.CHUNK<args[10])vertices.chunks.add(chunks[vertices.chunks.size()]);
        // Rust zero-initializes missing channels per vertex. Keep the union of
        // all streams, including wider streams selected by later INI draws.
        if(args[10]>vertices.count)vertices.extras=Math.max(vertices.extras,pos.stride==28?1:tex.stride/8-1);
        vertices.count=args[10];vertices.requiredBones=Math.max(vertices.requiredBones,args[11]);vertices.trimmed+=args[12];
        if(limit>0)review.links+=args[13];
        g.indices.size+=count;
        range=new int[]{start,count};g.ranges.put(rangeKey,range);
        return range;
    }
    private static int indexStride(Resource indices){
        int stride=lower(indices.format).contains("r16_uint")?2:lower(indices.format).contains("r32_uint")?4:indices.stride;
        check(stride==2||stride==4,"索引格式必须为 R16_UINT 或 R32_UINT");return stride;
    }
    private static int indexCount(Draw draw,long length,int stride){
        check(length<=256L*1024*1024&&length%stride==0,"索引流长度");
        int count=draw.count==-1?(int)(length/stride)-draw.start:draw.count;
        check(draw.start>=0&&count>0&&count%3==0&&(long)draw.start+count<=length/stride,"drawindexed 范围");return count;
    }
    private static String vertexStreams(Resource pos,Resource blend,Resource tex,boolean rigid,boolean flipped){
        return identity(pos)+"|"+(rigid?"rigid":identity(blend))+"|"+identity(tex)+"|"+flipped;
    }
    private static String indexRange(Draw draw,String streams,Resource ib,int stride,int count){
        return streams+"|"+identity(ib)+"|"+stride+"|"+draw.start+"|"+draw.base+"|"+count;
    }
    private static MaterialDef packedMaterial(Build b,Resource[] tx,boolean flipV){
        Resource glow=tx.length>3?tx[3]:null,tattoo=tx.length>4?tx[4]:null;
        String key=textureIdentity(tx[0])+"|"+textureIdentity(tx[1])+"|"+textureIdentity(tx[2])+"|"
            +textureIdentity(glow)+"|"+textureIdentity(tattoo)+"|"+flipV;
        return b.materials.computeIfAbsent(key,k->{
            MaterialDef m=new MaterialDef();m.name="Material"+b.materials.size();
            m.diffuse=tx[0];m.light=tx[1];m.normal=tx[2];m.glow=glow;m.tattoo=tattoo;m.flipRows=flipV;return m;
        });
    }
    /**
     * Vertices the mod author left without any bone weight (all four 0). On PC such a vertex is skinned by nothing and
     * collapses to the origin (a spike towards the feet); here it takes the weights of the nearest weighted vertex of the
     * same part, which is where it was meant to move with. A part with no weighted vertex at all is refused.
     */
    static int fixUnweighted(Group g){
        IntList bad=new IntList(),good=new IntList();for(int i=0;i<g.vertices.size();i++)(g.vertices.unweighted(i)?bad:good).add(i);
        if(bad.size()==0)return 0;
        check(good.size()>0,g.bones.name+"：所有顶点的权重都是 0（MOD 没有绑定骨骼），无法转换");
        check(bad.size()<=20000,g.bones.name+"：有 "+bad.size()+" 个顶点没有权重（MOD 本身的问题），太多了，无法自动修补");
        float[] gp=new float[good.size()*3];for(int j=0;j<good.size();j++)for(int k=0;k<3;k++)gp[j*3+k]=g.vertices.position(good.data[j],k);
        for(int j=0;j<bad.size();j++){int i=bad.data[j];float x=g.vertices.position(i,0),y=g.vertices.position(i,1),z=g.vertices.position(i,2);int best=0;double bd=Double.MAX_VALUE;
            for(int k=0;k<good.size();k++){double dx=gp[k*3]-x,dy=gp[k*3+1]-y,dz=gp[k*3+2]-z,d=dx*dx+dy*dy+dz*dz;if(d<bd){bd=d;best=k;}}
            g.vertices.copyWeights(i,good.data[best]);}
        return bad.size();}
    /** model.bin: written front to back with its CRC-32; put() returns the [offset, length] view of what it wrote. */
    static final class BlobWriter implements Closeable {
        static final long MAX=768L<<20;
        final File dir;private long handle;long size;
        final Map<String,Map<String,Object>> textures=new HashMap<>();
        ConversionTextures.Batch batch;
        BlobWriter(File f)throws IOException{
            dir=f.getParentFile();handle=ConversionIO.open(ConversionIO.path(f));
            if(handle==0)throw new IOException("无法创建模型数据："+f);
        }
        private void written(boolean ok)throws IOException{if(!ok)throw new IOException("模型数据写入失败，检查存储空间");}
        private List<Object> reserve(long length)throws IOException{
            int pad=(int)((16-size%16)%16);
            check(length>=0&&size+pad+length<=MAX,"模型数据超过 768 MB");
            if(pad!=0)written(ConversionIO.write(handle,new byte[pad],pad,0,0));
            size+=pad+length;return Arrays.<Object>asList(size-length,length);
        }
        List<Object> put(byte[] b)throws IOException{
            List<Object> at=reserve(b.length);written(ConversionIO.write(handle,b,b.length,0,0));return at;
        }
        List<Object> put(File file,long length)throws IOException{
            List<Object> at=reserve(length);written(ConversionIO.copy(ConversionIO.path(file),null,handle,0,length));return at;
        }
        List<Object> column(PackedVertices vertices,int width,int offset)throws IOException{
            List<Object> at=reserve((long)vertices.size()*width);
            int left=vertices.size();
            for(byte[] data:vertices.chunks){
                int n=Math.min(PackedVertices.CHUNK,left);
                written(ConversionIO.write(handle,data,n*PackedVertices.STRIDE,width,offset));left-=n;
            }
            check(left==0,"顶点数据不完整");return at;
        }
        List<Object> indices(IntList data)throws IOException{
            List<Object> at=reserve(data.size()*4L);written(ConversionIO.indices(handle,data.data,data.size()));return at;
        }
        long checksum()throws IOException{long value=ConversionIO.finish(handle,false);written(value>=0);return value;}
        @Override public void close()throws IOException{
            if(handle!=0){long h=handle;handle=0;written(ConversionIO.finish(h,true)>=0);}
        }
    }
    private static Map<String,Object> emitGeometry(Group g,BlobWriter blob)throws Exception {
        int n=g.vertices.size(),ni=g.indices.size();
        check(n>0&&n<=500000&&ni>=3&&ni<=15000000&&ni%3==0,"部件尺寸越界");
        Map<String,Object> data=new LinkedHashMap<>();
        data.put("positions",blob.column(g.vertices,12,0));data.put("normals",blob.column(g.vertices,12,12));data.put("uv",blob.column(g.vertices,8,24));
        data.put("indices",blob.indices(g.indices));
        data.put("weights",blob.column(g.vertices,32,32));
        data.put("colors",blob.column(g.vertices,4,64));data.put("tangents",blob.column(g.vertices,16,68));
        for(int e=0;e<g.vertices.extras;e++)data.put("uv"+(e+2),blob.column(g.vertices,8,84+8*e));
        return Json.of("vertices",n,"indices",ni,"data",data);
    }
    private static List<Object> emitParts(Build b,BlobWriter blob)throws Exception {
        List<Object> parts=new ArrayList<>();
            for(Group g:b.groups.values()){
                for(ComboRows c:g.combos.values())if(!c.runtimeCatalog)check(c.subs.size()<=64,"子网格超过 64");
                boolean indexed=g.bones.synthetic||g.vertices.requiredBones>g.bones.count;
                int bones=indexed?g.vertices.requiredBones:g.bones.count;
                Map<String,Object> part=Json.of("name",g.name,"renderer",g.bones.name,"bones",bones);
                if(b.resourceOnly&&g.pcMatrixView!=null&&g.pcMatrixView>0&&!g.ambiguousSkin&&g.vertices.requiredBones>g.pcMatrixView){
                    part.put("pcMatrixView",g.pcMatrixView);part.put("bones",g.pcMatrixView);
                }else check(bones<=512,"蒙皮索引超过实时后端支持的 512 根上限，PC 矩阵读取范围或额外绑定未确认");
                if(g.vulkanOnly)part.put("vulkanOnly",true);
                if(g.bones.rigid)part.put("rigid",true);
                part.putAll(emitGeometry(g,blob));
                if(g.transparency!=null){
                    Map<String,Object> layers=new LinkedHashMap<>();
                    if(g.transparency.vertices.size()>0){
                        layers.putAll(emitGeometry(g.transparency,blob));
                        layers.put("bones",g.transparency.vertices.requiredBones);
                    }
                    layers.put("draws",g.transparency.draws);
                    part.put("transparency",layers);
                }
                if(!indexed){Map<String,Object> sk=Json.of("bones",g.bones.names,"bindposes",blob.put(g.bones.binds));if(g.bones.parents!=null)sk.put("parents",new ArrayList<Object>(g.bones.parents));part.put("skeleton",sk);}
                if(g.bones.target!=null&&(!indexed||g.bones.synthetic))part.put("target",g.bones.target);
                if(!g.sourceDraws.isEmpty())part.put("sourceDraws",new ArrayList<>(g.sourceDraws));
                if(!g.ambiguousSkin&&g.sourceSkin!=null&&!g.sourceSkin.isEmpty())part.put("sourceSkin",g.sourceSkin);
                // A part not drawn at all with the initial values (only possible after falling back to them) shows nothing.
                part.put("draws",g.draws!=null?g.draws:Collections.singletonList(Json.of("start",0,"count",0,"material",b.materials.values().iterator().next().name,"slot",0)));parts.add(part);
                if(g.runtimeDraws!=null)part.put("runtimeDraws",g.runtimeDraws);
                if(g.splitAttributes)part.put("splitAttributes",true);
            }
        return parts;
    }
    private static void schedule(ConversionTextures.Batch batch,Resource resource,boolean flip,boolean linear,int use){
        if(resource==null)return;
        String id=textureIdentity(resource)+"|"+flip+"|"+linear+"|"+use;
        batch.add(id,new ConversionTextures.Plan(resource.file,ConversionTextures.MODEL,linear,resource.colorSpace,use,flip,false,0,null));
    }
    private static final class TextureTables {
        List<Object> materials;
        Map<String,Object> shader,present;
    }
    private static TextureTables emitTextures(Build b,TextureDecoder decode,BlobWriter blob,Map<String,Resource> shaders,
                                               Map<String,Resource> present,StringBuilder log)throws Exception {
        try(ConversionTextures.Batch batch=decode.cacheRoot()==null?null:new ConversionTextures.Batch(decode)){
            blob.batch=batch;
            if(batch!=null){
                boolean flipped=false,unflipped=false;
                for(MaterialDef m:b.materials.values()){
                    flipped|=m.flipRows;unflipped|=!m.flipRows;
                    schedule(batch,m.diffuse,m.flipRows,false,GpuTextures.COLOR);
                    schedule(batch,m.light,m.flipRows,true,GpuTextures.EXACT);
                    schedule(batch,m.normal,m.flipRows,true,GpuTextures.NORMAL);
                    schedule(batch,m.glow,m.flipRows,false,GpuTextures.EXACT);
                    schedule(batch,m.tattoo,m.flipRows,true,GpuTextures.EXACT);
                }
                for(Map.Entry<String,Resource> asset:shaders.entrySet()){
                    boolean mask=asset.getKey().startsWith("69:");
                    int use=mask?GpuTextures.EXACT:GpuTextures.COLOR;
                    if(unflipped)schedule(batch,asset.getValue(),false,mask,use);
                    if(flipped)schedule(batch,asset.getValue(),true,mask,use);
                }
                for(Resource texture:present.values())schedule(batch,texture,false,false,GpuTextures.EXACT);
            }
            TextureTables tables=new TextureTables();
            tables.materials=serializeMaterials(b,decode,blob);
            tables.shader=emitShaderTextures(b,shaders,decode,blob,log);
            tables.present=emitPresentTextures(present,decode,blob,log);
            if(batch!=null&&batch.done>0)log.append("贴图缓存复用 ").append(batch.hits).append('/').append(batch.done).append('\n');
            return tables;
        }finally{blob.batch=null;}
    }
    private static List<Object> serializeMaterials(Build b,TextureDecoder decode,BlobWriter blob)throws Exception {
        List<Object> materials=new ArrayList<>();Map<String,Map<String,Object>> textures=new HashMap<>();
        for(MaterialDef m:b.materials.values()){
            Map<String,Object> e=Json.of("name",m.name);boolean flipRows=m.flipRows;
            if(m.diffuse==null&&m.light==null&&m.normal==null&&m.glow==null&&m.tattoo==null)e.put("original",true);
            if(m.diffuse!=null)e.put("main",texture(m.diffuse,flipRows,false,GpuTextures.COLOR,decode,blob,textures));
            if(m.light!=null)e.put("lightmap",texture(m.light,flipRows,true,GpuTextures.EXACT,decode,blob,textures));
            if(m.normal!=null)e.put("normalmap",texture(m.normal,flipRows,true,GpuTextures.NORMAL,decode,blob,textures));
            if(m.glow!=null)e.put("natlanglow",texture(m.glow,flipRows,false,GpuTextures.EXACT,decode,blob,textures));
            if(m.tattoo!=null)e.put("natlantattoo",texture(m.tattoo,flipRows,true,GpuTextures.EXACT,decode,blob,textures));
            materials.add(e);
        }
        return materials;
    }
    /** Parts and textures share one blob. Source buffers/remaps are not needed during texture decoding. */
    private static Map<String,Object> emit(File out,Build b,int combos,TextureDecoder decode,
                                            Map<String,Resource> shaderAssets,Map<String,Resource> presentAssets,StringBuilder log)throws Exception {
        b.cache.clear();for(Group g:b.groups.values()){g.compact.clear();g.ranges.clear();if(g.transparency!=null){g.transparency.compact.clear();g.transparency.ranges.clear();}}
        try(BlobWriter blob=new BlobWriter(new File(out,"model.bin"))){
            ConversionProgress.at("正在打包顶点和索引",45);
            List<Object> parts=emitParts(b,blob);b.groups.clear();
            TextureTables tables=emitTextures(b,decode,blob,shaderAssets,presentAssets,log);
            List<Object> materials=tables.materials;
            Map<String,Object> shaderTextures=tables.shader,presentTextures=tables.present;
            Map<String,Object> data=Json.of("blob",Json.of("file","model.bin","size",blob.size,"crc32",blob.checksum()),"parts",parts,"materials",materials,
                           "gpuTextureVersion",GpuTextures.MODEL_VERSION);
            if(!shaderTextures.isEmpty())data.put("shaderTextures",shaderTextures);
            if(!presentTextures.isEmpty())data.put("presentTextures",presentTextures);
            return data;
        }
    }
    private static Map<String,Object> emitPresentTextures(Map<String,Resource> assets,TextureDecoder decoder,
                                                           BlobWriter blob,StringBuilder log){
        Map<String,Object> textures=new LinkedHashMap<>();
        Map<String,Map<String,Object>> known=new HashMap<>();
        for(Map.Entry<String,Resource> entry:assets.entrySet()){
            if(textures.size()>=128){log.append("Present 贴图资源超过 128 张\n");break;}
            try{
                textures.put(entry.getKey(),texture(entry.getValue(),false,false,GpuTextures.EXACT,decoder,blob,known));
            }catch(Exception ex){log.append("Present 贴图 ").append(entry.getKey()).append("：").append(ex.getMessage()).append('\n');}
        }
        return textures;
    }
    private static Map<String,Object> emitShaderTextures(Build b,Map<String,Resource> shaderAssets,TextureDecoder decode,
                                                         BlobWriter blob,StringBuilder log){
        Map<String,Object> shaderTextures=new LinkedHashMap<>();
        Map<String,Map<String,Object>> known=new HashMap<>();
        boolean flipped=b.materials.values().stream().anyMatch(m->m.flipRows);
        boolean unflipped=b.materials.values().stream().anyMatch(m->!m.flipRows);
        for(Map.Entry<String,Resource> asset:shaderAssets.entrySet()){
            boolean mask=asset.getKey().startsWith("69:");
            try{
                int use=mask?GpuTextures.EXACT:GpuTextures.COLOR;
                if(unflipped)shaderTextures.put(asset.getKey(),texture(asset.getValue(),false,mask,use,decode,blob,known));
                if(flipped)shaderTextures.put(asset.getKey()+":flip",texture(asset.getValue(),true,mask,use,decode,blob,known));
            }catch(Exception ex){log.append("ShaderRegex 贴图 ").append(asset.getKey()).append("：").append(ex.getMessage()).append('\n');}
        }
        return shaderTextures;
    }
    /** A JSON request in, a JSON reply out (logic_import.hpp). */
    public interface Rehearsal {String run(String request)throws Exception;}
    /** The same for the 3DMigoto backend's draws (logic_import.hpp drawsJson). */
    public interface CoreDraws {String run(String request)throws Exception;}
    /** The Present program follows the game (its clock, its draws), so no order can be rehearsed; what it draws can
     *  still be converted as outfits, for the logic core to pick in the game. */
    static final class Driven extends IllegalArgumentException {Driven(String m){super(m);}}
    /** A bounded frame loop, compiled from Present: the counter / modulo / wrap pattern (present-loop), or else what
     *  the logic core's rehearsal of the program finds (present-sequence: frames by the values of what the draws read,
     *  and the order without input). Other dynamic programs fail explicitly. */
    static final class Animation {
        boolean stableWeights=true;String variable;int first,last,step,initial;double counter,period,counterStep;final List<Integer> values=new ArrayList<>();
        final List<Map<String,Integer>> assignments=new ArrayList<>();final List<Integer> sequence=new ArrayList<>();int loop;String rehearsal="";
        /** The variables a frame is converted with. */
        Map<String,Integer> frameState(int frame){return sequence.isEmpty()?Collections.singletonMap(variable,values.get(frame)):assignments.get(frame);}
        Map<String,Integer> vars(Ini ini,int frame){Map<String,Integer> v=new LinkedHashMap<>(ini.vars);v.putAll(frameState(frame));return v;}
        static Animation parse(Ini ini,File src,Rehearsal r)throws Exception{
            try{return parse(ini);}
            catch(IllegalArgumentException ex){if(r==null||ini.sections.get("present")==null)throw ex;return rehearsed(ini,src,r,ex.getMessage());}}
        /** The program's frames from the logic core; null when what is drawn never changes (an ordinary model then). */
        static Animation rehearsed(Ini ini,File src,Rehearsal r,String why)throws Exception{
            List<File> files=logicSet(ini,src);check(!files.isEmpty()&&files.size()<=64,why+"；逻辑核心预演：INI 文件数 "+files.size());
            List<Object> list=new ArrayList<>();String main=null;
            for(File f:files){String body=ini.source(f);String ns=logicNamespace(src,placed(ini,src,f),body);list.add(Json.of("namespace",ns,"text",body));if(f.getCanonicalFile().equals(ini.file.getCanonicalFile()))main=ns;}
            check(main!=null,why+"；逻辑核心预演：主 INI 不在 XXMI 会加载的文件里");
            Map<String,Object> j=Json.obj(Json.parse(r.run(Json.write(Json.of("main",main,"files",list)))),"预演结果");
            if(!Boolean.TRUE.equals(j.get("ok"))){String m=why+"；逻辑核心预演也无法确定："+j.get("reason");if(Boolean.TRUE.equals(j.get("external")))throw new Driven(m);throw new IllegalArgumentException(m);}
            Animation a=new Animation();
            for(Object x:Json.arr(j.get("frames"),"预演 frames",1,64)){Map<String,Integer> m=new LinkedHashMap<>();for(Map.Entry<String,Object> e:Json.obj(x,"预演 frame").entrySet()){check(e.getKey().startsWith("$"),"预演变量："+e.getKey());m.put(e.getKey(),(int)Json.integer(e.getValue(),e.getKey(),-1000000,1000000));}a.assignments.add(m);}
            if(a.assignments.size()<2)return null;
            for(Object x:Json.arr(j.get("sequence"),"预演 sequence",1,1<<20))a.sequence.add((int)Json.integer(x,"预演 sequence",0,a.assignments.size()-1));
            a.loop=(int)Json.integer(j.get("loop"),"预演 loop",0,a.sequence.size()-1);for(int i=0;i<a.assignments.size();i++)a.values.add(i);
            StringBuilder t=new StringBuilder("逻辑核心预演 ").append(j.get("states")).append(" 个程序状态、").append(j.get("presents")).append(" 次 Present");
            for(Object p:Json.arr(j.get("phases"),"phases",0,4096)){Map<String,Object> ph=Json.obj(p,"phase");t.append("；").append(ph.get("var")).append(" 只按取余使用，按相位（模 ").append(ph.get("modulus")).append("）比较");}
            List<Object> keys=Json.arr(j.get("keys"),"keys",0,4096);if(!keys.isEmpty())t.append("；探索了按键 ").append(keys).append("，其中 ").append(j.get("keyFrames")).append(" 帧只有按键能到");
            for(Object n:Json.arr(j.get("notes"),"notes",0,4096))t.append("；").append(n);
            t.append("；未采用取余循环的原因：").append(why);a.rehearsal=t.toString();return a;}
        static double number(Ini ini,String expression){String x=lower(expression.trim());Double n=x.startsWith("$")?ini.numbers.get(x):Double.valueOf(x);check(n!=null&&Double.isFinite(n),"动画常量无效："+expression);return n;}
        static int integer(Ini ini,String x){double n=number(ini,x);check(n==Math.rint(n)&&Math.abs(n)<=1000000,"动画帧号必须是整数："+x);return (int)n;}
        static Animation parse(Ini ini){
            Section present=ini.sections.get("present");if(present==null)return null;List<String> model=conditionVars(ini);boolean dynamic=false;
            Set<Section> ticks=new LinkedHashSet<>();conversionSections(ini,present,ticks);
            // Present changes what is drawn: a draw variable set from a variable, or set at all under an if on one (a
            // constant written when a counter reaches a value is still a change over time; an unconditional reset is not).
            for(Section section:ticks){List<Boolean> open=new ArrayList<>();
                for(String l:section.lines){String x=lower(l).replaceAll("\\s+","").replaceFirst("^post","");
                    if(x.startsWith("if")&&!x.startsWith("if=")){open.add(x.contains("$"));continue;}
                    if(x.startsWith("elseif")||x.startsWith("elif")){if(!open.isEmpty())open.set(open.size()-1,open.get(open.size()-1)||x.contains("$"));continue;}
                    if(x.equals("endif")){if(!open.isEmpty())open.remove(open.size()-1);continue;}
                    int eq=x.indexOf('=');if(eq<=0||!model.contains(x.substring(0,eq)))continue;
                    if(x.substring(eq+1).contains("$")||open.contains(Boolean.TRUE))dynamic=true;}}
            if(!dynamic)return null;
            List<String> lines=new ArrayList<>();for(String l:present.lines)lines.add(lower(l).replaceAll("\\s+",""));
            String why="暂不支持此 Present 动画程序；目前仅支持按计数器取余、递增帧号并循环的模型动画，无法作为普通款式合并";
            check(lines.size()==8,why);
            Matcher timing=Pattern.compile("if(\\$[a-z_][a-z0-9_]*)%(.+)==0").matcher(lines.get(0));
            Matcher bound=Pattern.compile("if(\\$[a-z_][a-z0-9_]*)<(.+)").matcher(lines.get(1));
            check(timing.matches()&&bound.matches(),why);Animation a=new Animation();a.variable=bound.group(1);
            check(model.contains(a.variable),why);for(String v:model)check(v.equals(a.variable),"动画同时带其他绘制款式变量，暂不支持："+v);
            String increment=a.variable+"="+a.variable+"+",clock=timing.group(1);
            check(lines.get(2).startsWith(increment)&&lines.get(3).equals("else")&&lines.get(4).startsWith(a.variable+"=")&&lines.get(5).equals("endif")&&lines.get(6).equals("endif")&&lines.get(7).startsWith("post"+clock+"="+clock+"+"),why);
            a.first=integer(ini,lines.get(4).substring(a.variable.length()+1));a.last=integer(ini,bound.group(2));a.step=integer(ini,lines.get(2).substring(increment.length()));
            a.initial=integer(ini,a.variable);a.counter=number(ini,clock);a.period=number(ini,timing.group(2));a.counterStep=number(ini,lines.get(7).substring(("post"+clock+"="+clock+"+").length()));
            check(a.first<=a.last&&a.step>0&&a.period>0&&a.counterStep>0&&a.period<=1000000&&a.counterStep<=1000000,"动画循环边界或周期无效");
            int frame=a.initial;do{check(!a.values.contains(frame)&&a.values.size()<64,"动画超过 64 帧或帧序列不闭合");a.values.add(frame);frame=frame<a.last?frame+a.step:a.first;}while(frame!=a.initial);
            return a;
        }
        Map<String,Object> json(List<Object> frames){if(!sequence.isEmpty())return Json.of("kind","present-sequence","stableWeights",stableWeights,"sequence",sequence,"loop",loop,"frames",frames);
            return Json.of("kind","present-loop","stableWeights",stableWeights,"variable",variable,"first",first,"last",last,"step",step,"initial",initial,"counter",counter,"period",period,"counterStep",counterStep,"frames",frames);}
    }
    private static void memoryBudget(Ini ini,File src,List<Bones> bones,Map<String,String> map,List<Map<String,Integer>> assignments,String fallback,StringBuilder log)throws Exception {
        Map<String,Long> streams=new HashMap<>();Set<String> ranges=new HashSet<>();long indices=0,input=0;
        for(Map<String,Integer> vars:assignments){Map<String,Resource> rs=resources(ini,src,vars);for(Map.Entry<Draw,Bones> entry:resolve(ini,src,bones,map,vars,rs,null,fallback).entrySet()){Draw d=entry.getKey();boolean rigid=rigid(entry.getValue());
            Resource p=stream(rs,d.bindings,0),b=rigid?null:stream(rs,d.bindings,1),t=stream(rs,d.bindings,2),ix=resource(rs,d.bindings.get("ib"));check(ix!=null&&(p.stride>=40||(rigid&&p.stride==28))&&(rigid||b.stride==32)&&(p.stride==28||texcoordStride(t.stride)),"顶点流或索引流无效");
            int stride=lower(ix.format).contains("r16_uint")?2:lower(ix.format).contains("r32_uint")?4:ix.stride;check(stride==2||stride==4,"索引格式必须为 R16_UINT 或 R32_UINT");
            long count=d.count<0?ix.file.length()/stride-d.start:d.count;check(count>0&&count<=15000000,"drawindexed 范围");String id=identity(p)+"|"+(rigid?"rigid":identity(b))+"|"+identity(t)+"|"+(rigid||textures(ini,d,rs)[0]!=null);
            long vertices=Math.min(p.file.length()/p.stride,Math.min(rigid?p.file.length()/p.stride:b.file.length()/32,t.file.length()/t.stride));streams.put(id,vertices);
            if(ranges.add(id+"|"+identity(ix)+"|"+d.start+"|"+d.base+"|"+count))indices+=count;
            input=Math.max(input,p.file.length()+(rigid?0:b.file.length())+t.file.length()+ix.file.length());}}
        long vertices=0;for(long n:streams.values())vertices+=n;
        long estimate=vertices*128+indices*6+input+16L*1024*1024,budget=Math.min(160L*1024*1024,Runtime.getRuntime().maxMemory()/2);
        log.append("转换内存预算：几何估算 ").append(estimate/1024/1024).append(" MiB，预算 ").append(budget/1024/1024).append(" MiB\n");
        check(estimate<=budget,"模型几何预计超出转换内存预算（"+estimate/1024/1024+" / "+budget/1024/1024+" MiB）；请减少同时转换的款式或拆分动画资源");
    }
    /** The INI files XXMI loads for a mod (include_recursive with exclude_recursive = DISABLED*): every .ini under the
     *  folder except DISABLED* and desktop.ini, a folder's files (case-insensitive order) before its subfolders. */
    /** The INIs XXMI loads with this scheme switched on: what it loads from the mod folder, with the converted INI in
     *  and the other model INIs (the other schemes) out, as a PC user switches one scheme on and the rest off. */
    static List<File> logicSet(Ini ini,File src)throws Exception{
        if(ini.resourceOnly)return ModConfig.activeInis(src);
        List<File> files=ModConfig.allInis(src);File main=ini.file.getCanonicalFile();boolean in=false;
        for(Iterator<File> it=files.iterator();it.hasNext();){File f=it.next().getCanonicalFile();if(f.equals(main)){in=true;continue;}if(ModConfig.geometry(f))it.remove();}
        if(!in)files.add(ini.file);return files;}
    /** Where XXMI sees an INI of the set: the converted one at the folder it is switched on in (its namespace and its
     *  relative paths as on PC once moved there), the others where they are. */
    static File placed(Ini ini,File src,File f)throws Exception{return f.getCanonicalFile().equals(ini.file.getCanonicalFile())?new File(ModConfig.switchedOn(src,f),f.getName()):f;}
    private static final String[] LOGIC_FIELDS={"ib","position","blend","texcoord","ps-t0","ps-t1","ps-t2"};
    /** The namespace XXMI gives an INI: Mods\<mod folder>\<path>, or what its "namespace =" line (before the first
     *  section) says. */
    static String logicNamespace(File root,File f,String text)throws Exception{
        String path=checkedRelative(root.getCanonicalFile(),f.getCanonicalFile(),f.getPath());
        String ns="Mods\\"+root.getName()+"\\"+path.replace('/','\\');
        for(String raw:text.split("\\r?\\n")){String l=raw.trim();if(l.isEmpty()||l.startsWith(";"))continue;if(l.startsWith("["))break;String[] a=kv(l);if(a!=null&&a[0].equals("namespace"))ns=a[1];}
        return ns;}
    /** Every [Resource] of the logic INIs by the key the logic core gives it (lowercase "resource\<namespace>\<name>"),
     *  and what it is: the file it resolves to under the mod (relative to its INI, as 3DMigoto resolves it, letter case
     *  matched like the conversion does) and the layout keys. Equal identities are the same resource to a renderer.
     *  The game side has no access to the mod folder; it looks resources up here (logic_game.hpp), so both use one rule. */
    private static Map<String,String> logicResources(File root,List<File> files,List<String> namespaces,List<String> texts)throws Exception{
        Map<String,String> out=new TreeMap<>();
        root=root.getCanonicalFile();
        for(int i=0;i<files.size();i++){File f=files.get(i);String name=null;Map<String,String> kv=null;
            String prefix=resourcePrefix(root,f.getParentFile());
            List<String> lines=new ArrayList<>(Arrays.asList(texts.get(i).split("\\r?\\n")));lines.add("[]");
            for(String raw:lines){String l=raw.trim();if(l.isEmpty()||l.startsWith(";"))continue;
                if(l.startsWith("[")){
                    if(name!=null){String key="resource\\"+lower(namespaces.get(i))+"\\"+lower(name.substring(8));if(!out.containsKey(key))out.put(key,logicIdentity(root,prefix,kv,key));}
                    int e=l.indexOf(']');String n=(e<0?l.substring(1):l.substring(1,e)).trim();boolean res=lower(n).startsWith("resource")&&n.length()>8;name=res?n:null;kv=res?new LinkedHashMap<>():null;continue;}
                if(kv!=null){String[] a=kv(l);if(a!=null&&!kv.containsKey(a[0]))kv.put(a[0],a[1].trim());}}}
        return out;}
    private static final Pattern EFFECT_WRITE=Pattern.compile("(?im)^[ \\t]*(?:(?:pre|post)[ \\t]+)?ps-t(?:69|70)[ \\t]*=");
    private static Map<String,Resource> shaderAssets(Ini ini,File root,StringBuilder log)throws Exception{
        // Inspect original sources, including helper INIs. The packing view
        // may already have stripped the shader-only registers.
        List<File> files=new ArrayList<>();
        List<String> texts=new ArrayList<>(),namespaces=new ArrayList<>();
        for(File raw:logicSet(ini,root)){
            File placed=placed(ini,root,raw);
            String body=ModConfig.source(raw);
            files.add(placed);texts.add(body);namespaces.add(lower(logicNamespace(root,placed,body)));
        }
        if(texts.stream().noneMatch(text->EFFECT_WRITE.matcher(text).find()))return Collections.emptyMap();
        Map<String,String> resources=logicResources(root,files,namespaces,texts);
        Map<String,Set<String>> aliases=new LinkedHashMap<>();
        Map<String,Set<String>> requested=new LinkedHashMap<>();
        requested.put("69",new LinkedHashSet<>());requested.put("70",new LinkedHashSet<>());
        Set<Integer> slotReads=new LinkedHashSet<>();
        for(int i=0;i<texts.size();i++)for(String raw:texts.get(i).split("\\R")){
            String[] a=kv(clean(raw));
            if(a==null)continue;
            String key=a[0].replaceFirst("^(?:pre|post)\\s+","");
            if(!key.startsWith("resource")&&!shaderView(key))continue;
            String source=bindingSource(a[1]);
            if(shaderView(source)){slotReads.add(i);continue;}
            String value=effectResource(source,namespaces.get(i),resources);
            if(value==null)continue;
            if(key.equals("ps-t69")||key.equals("ps-t70"))requested.get(key.substring(4)).add(value);
            else if(key.startsWith("resource")){
                String alias=effectResource(key,namespaces.get(i),resources);
                if(alias!=null)aliases.computeIfAbsent(alias,k->new LinkedHashSet<>()).add(value);
            }
        }
        // A resource reference may take its value from an intermediate SRV.
        // Never merge unrelated callers just because they use the same register.
        int[] remaining={MAX_PROJECTION_LINES};
        for(int i:slotReads){
            Map<String,Section> sections=new LinkedHashMap<>();
            Ini.readSections(texts.get(i),sections,new LinkedHashSet<>());
            collectEffectViews(sections,namespaces.get(i),resources,aliases,requested,remaining);
            if(remaining[0]<0){log.append("特效贴图引用分析超过命令展开上限，未确认的资源保留原版绘制\n");break;}
        }
        Map<String,Resource> result=new LinkedHashMap<>();
        for(Map.Entry<String,Set<String>> slot:requested.entrySet()){
            List<String> pending=new ArrayList<>(slot.getValue());
            for(int i=0;i<pending.size()&&result.size()<64;i++){
                String resource=pending.get(i);
                for(String source:aliases.getOrDefault(resource,Collections.emptySet())){
                    if(slot.getValue().add(source))pending.add(source);
                }
                String id=resources.get(resource);
                if(id==null||!id.startsWith("file:"))continue;
                String path=id.substring(5).replaceFirst(",(?:type|stride|format|width|height|depth|mips|array|byte_width)=.*$","");
                if(!ConversionTextures.supported(path))continue;
                try{
                    File file=inside(root,path);
                    if(!file.isFile())continue;
                    Resource asset=new Resource(file,0,"");
                    if(slot.getKey().equals("69"))asset.colorSpace=DDS_COLOR_LINEAR;
                    result.put(slot.getKey()+":"+resource,asset);
                }catch(Exception ex){log.append("ShaderRegex 资源 ").append(path).append("：").append(ex.getMessage()).append('\n');}
            }
        }
        return result;
    }
    private static final Pattern SHADER_VIEW=Pattern.compile("(?:ps|vs)-t[0-9]+");
    private static boolean shaderView(String key){return SHADER_VIEW.matcher(key).matches();}
    private static void collectEffectViews(Map<String,Section> sections,String ns,Map<String,String> resources,
            Map<String,Set<String>> aliases,Map<String,Set<String>> requested,int[] remaining){
        for(Map.Entry<String,Section> entry:sections.entrySet()){
            if(entry.getKey().startsWith("resource"))continue;
            List<String> lines=new ArrayList<>();
            if(!geometryLines(sections,entry.getValue(),lines,new HashSet<>(),remaining)){
                if(remaining[0]<0)return;
                continue;
            }
            SlotSources views=new SlotSources();
            for(String line:lines){
                String low=lower(line);
                if(low.startsWith("if ")){views.begin();continue;}
                if(low.equals("endif")){views.end();continue;}
                if(low.equals("else")||elseIfOffset(low)>0){
                    views.alternative(low.equals("else"));continue;
                }
                String[] pair=kv(line);if(pair==null)continue;
                String key=pair[0];
                if(!key.startsWith("resource")&&!shaderView(key))continue;
                String src=bindingSource(pair[1]);
                Set<String> candidates=views.bind(key,src,retainNull(pair[1]));
                if(!shaderView(src))continue;
                Set<String> target;
                if(key.equals("ps-t69")||key.equals("ps-t70"))target=requested.get(key.substring(4));
                else{
                    String alias=effectResource(key,ns,resources);
                    if(alias==null)continue;
                    target=aliases.computeIfAbsent(alias,k->new LinkedHashSet<>());
                }
                for(String candidate:candidates){
                    String file=effectResource(candidate,ns,resources);
                    if(file!=null)target.add(file);
                }
            }
        }
    }
    private static String effectResource(String name,String namespace,Map<String,String> resources){
        if(!name.startsWith("resource"))return null;
        if(resources.containsKey(name))return name;
        String local="resource\\"+namespace+"\\"+name.substring(8);
        return resources.containsKey(local)?local:null;
    }
    private static Map<String,Resource> presentAssets(Ini ini,File root)throws Exception{
        List<File> files=new ArrayList<>();
        List<String> texts=new ArrayList<>(),namespaces=new ArrayList<>();
        Map<String,List<String[]>> calls=new LinkedHashMap<>();
        List<String[]> pending=new ArrayList<>();
        for(File source:logicSet(ini,root)){
            File file=placed(ini,root,source);
            String body=ModConfig.source(source),ns=lower(logicNamespace(root,file,body));
            files.add(file);texts.add(body);namespaces.add(ns);
            List<String[]> current=null;
            for(String raw:body.split("\\R")){
                String line=clean(raw);
                if(line.startsWith("[")){
                    int end=line.indexOf(']');
                    String section=end<0?"":lower(line.substring(1,end).trim());
                    String key=presentCallable(section,ns);
                    current=section.equals("present")?pending:key==null||calls.containsKey(key)?null:new ArrayList<>();
                    if(key!=null&&current!=null)calls.put(key,current);
                    continue;
                }
                String[] pair=kv(line);
                if(current!=null&&pair!=null)current.add(new String[]{ns,pair[0],lower(pair[1])});
            }
        }
        if(pending.isEmpty())return Collections.emptyMap();
        Map<String,String> resources=logicResources(root,files,namespaces,texts);
        Map<String,Resource> assets=new LinkedHashMap<>();
        Set<String> entered=new HashSet<>();
        for(int i=0;i<pending.size();i++){
            String[] line=pending.get(i);
            if(line[1].replaceFirst("^(?:pre|post)\\s+","").equals("run")){
                String key=presentCallable(line[2],line[0]);
                if(key!=null&&entered.add(key)&&calls.containsKey(key))pending.addAll(calls.get(key));
                continue;
            }
            String source=effectResource(bindingSource(line[2]),line[0],resources);
            if(source==null||assets.containsKey(source))continue;
            String identity=resources.get(source);
            if(!identity.startsWith("file:"))continue;
            String path=identity.substring(5).replaceFirst(",(?:type|stride|format|width|height|depth|mips|array|byte_width)=.*$","");
            if(!ConversionTextures.supported(path))continue;
            File file=inside(root,path);
            if(file.isFile())assets.put(source,new Resource(file,0,""));
        }
        return assets;
    }
    private static String presentCallable(String name,String namespace){
        for(String prefix:new String[]{"commandlist","customshader","builtincustomshader"}){
            if(name.startsWith(prefix)){
                return name.indexOf('\\')>=0?name:prefix+"\\"+namespace+"\\"+name.substring(prefix.length());
            }
        }
        return null;
    }
    private static String logicIdentity(File root,String prefix,Map<String,String> kv,String key){String id;String file=kv.get("filename");
        if(file!=null){try{File r=inside(root,prefix+file.trim());
                id="file:"+lower(checkedRelative(root,r,file));}
            catch(Exception ex){id="outside:"+lower(file.trim());}}
        else if(kv.containsKey("data")){String d=lower(kv.get("data"));id="data:"+(d.length()<=128?d:Integer.toHexString(d.hashCode())+":"+d.length());}
        else id="empty:"+key;
        for(String k:new String[]{"type","stride","format","width","height","depth","mips","array","byte_width"})if(kv.containsKey(k))id+=","+k+"="+lower(kv.get(k));
        return id;}
    /** What the logic core gives a binding as: the identity of the [Resource] it names (looked up like the core does:
     *  the main INI's namespace first, then the global name), "null", or "-" when nothing is bound. Null: not known. */
    private static String logicRef(String v,Map<String,String> table,String mainNs){if(v==null)return "-";String n=lower(v.replaceFirst("(?i)^ref(?:erence)?\\s+","").trim());if(n.equals("null"))return "null";
        if(!n.startsWith("resource"))return null;String own="resource\\"+lower(mainNs)+"\\"+n.substring(8);String id=table.get(own);return id!=null?id:table.get(n);}
    /** A TextureOverride section as 3DMigoto matches and orders it: hash, match_first_index, match_priority, name. */
    static final class LogicSection {String name,hash="";Long first;int priority;}
    private static List<LogicSection> logicSections(Ini ini,StringBuilder why){List<LogicSection> out=new ArrayList<>();
        for(Section s:ini.sections.values())if(lower(s.name).startsWith("textureoverride")){LogicSection x=new LogicSection();x.name=s.name.substring(15);
            for(String l:s.lines){String[] a=kv(l);if(a==null)continue;
                try{if(a[0].equals("hash"))x.hash=lower(a[1].trim());if(a[0].equals("match_first_index"))x.first=Long.parseLong(a[1].trim());if(a[0].equals("match_priority"))x.priority=Integer.parseInt(a[1].trim());}
                catch(NumberFormatException ex){why.append(s.name).append(" 的 ").append(a[0]).append(" 不是数字");return null;}}
            out.add(x);}
        return out;}
    /** One part's signature for one assignment, in the form the game side computes from the logic core's selection:
     *  "hidden" (handling = skip, no draw of its own), "original" (the game draws it), or its draws in 3DMigoto's
     *  order (match_priority, section name, command order), each with its range and the identity of every field,
     *  "original|" first when the game's own draw is not skipped. Null with the reason when it cannot be stated. */
    private static List<Draw> logicOrder(List<Draw> draws,Map<String,LogicSection> byName){
        List<Draw> order=new ArrayList<>(draws);
        order.sort((x,y)->{LogicSection a=byName.get(x.issuer),b=byName.get(y.issuer);int pa=a==null?0:a.priority,pb=b==null?0:b.priority;return pa!=pb?Integer.compare(pa,pb):("TextureOverride"+x.issuer).compareTo("TextureOverride"+y.issuer);});
        return order;}
    private static String logicSignature(List<Draw> draws,boolean skip,Map<String,LogicSection> byName,Map<String,String> table,String mainNs,Set<String> fields,StringBuilder why){
        if(draws.isEmpty())return skip?"hidden":"original";
        List<Draw> order=logicOrder(draws,byName);
        StringBuilder out=new StringBuilder(skip?"":"original|");
        for(Draw d:order){for(String k:d.bindings.keySet())if(k.startsWith("compat:")){why.append(d.part).append(" 用了 TexFx Component 兼容转换");return null;}
            out.append("kind=drawindexed;count=").append(d.count<0?"auto":Integer.toString(d.count)).append(";start=").append(d.start).append(";base=").append(d.base).append(';');
            for(String f:fields){String v=f.equals("ib")||f.startsWith("ps-t")||MATERIAL_FIELDS.contains(f)?d.bindings.get(f):d.bindings.get(streamKey(f.equals("position")?0:f.equals("blend")?1:2));
                String id=logicRef(v,table,mainNs);if(id==null){why.append(d.part).append(" 的 ").append(f).append(" = ").append(v).append(" 不是本 MOD 的 [Resource]");return null;}
                out.append(f).append('=').append(id).append(';');}
            out.append('|');}
        return out.toString();}
    /** For the 3DMigoto logic core in the game (experiments.logicCore): the mod's INI files in logic/ with the
     *  identity of every [Resource]; the draws the runtime replays every frame, in the GIMI layout of a character (the
     *  Position and Blend buffers are matched in the skinning pass, the Texcoord buffer and the IB at each part's
     *  draw, vertex buffers checked before the IB); where each field of a part's draws is read; and per frame each
     *  part's signature (logicSignature), by which the runtime picks the prebuilt frame. Null, with the reason in the
     *  log, when that cannot be stated; the old frame loop plays the model then. */
    /** The logic data of a frame animation: each frame's signatures under "frames". */
    @SuppressWarnings("unchecked")
    private static Map<String,Object> logic(Ini ini,File src,Animation an,Map<String,String> mapping,File out,StringBuilder log)throws Exception{
        List<Map<String,Integer>> assignments=new ArrayList<>();for(int i=0;i<an.values.size();i++)assignments.add(an.vars(ini,i));
        Map<String,Object> data=logicData(ini,src,assignments,mapping,out,log,"帧",null);if(data==null)return null;List<Object> sigs=(List<Object>)data.remove("choices"),frames=new ArrayList<>();
        for(int i=0;i<sigs.size();i++)frames.add(Json.of("value",an.values.get(i),"draws",sigs.get(i)));data.put("frames",frames);return data;}
    /** The logic data of an outfit model: per converted assignment (one for each distinct drawn result) its values of
     *  the model's variant variables and its signatures, under "variants". */
    @SuppressWarnings("unchecked")
    static Map<String,Object> logicVariants(Ini ini,File src,List<Map<String,Integer>> kept,Collection<String> variables,Map<String,String> mapping,File out,StringBuilder log,Build build)throws Exception{
        Map<String,Object> data=logicData(ini,src,kept,mapping,out,log,"种款式",build);
        if(data==null)return null;
        List<Object> sigs=(List<Object>)data.remove("choices"),variants=new ArrayList<>();
        // Keep old small manifests unchanged. Large tables repeat the very same draw strings in
        // different orders. Intern their exact bytes, including separators, without parsing the INI again.
        Map<String,Integer> blocks=new LinkedHashMap<>();
        long expanded=0;
        for(int i=0;i<sigs.size();i++){
            Map<String,Object> values=new LinkedHashMap<>();
            for(String v:variables)values.put(v,kept.get(i).get(v));
            Map<String,Object> draws=Json.obj(sigs.get(i),"draws");
            if(sigs.size()>256)for(Map.Entry<String,Object> entry:draws.entrySet()){
                String signature=(String)entry.getValue();
                int bytes=text(signature).length;
                check(bytes>0&&bytes<=65536,"单个部件的实时绘制记录超过 64 KiB");
                expanded+=bytes;
                check(expanded<=32L<<20,"实时款式绘制记录展开后超过 32 MiB");
                List<Integer> refs=new ArrayList<>();
                for(int start=0;start<signature.length();){
                    int end=signature.indexOf('|',start);
                    end=end<0?signature.length():end+1;
                    String block=signature.substring(start,end);
                    refs.add(blocks.computeIfAbsent(block,k->blocks.size()));
                    start=end;
                }
                entry.setValue(refs);
            }
            variants.add(Json.of("assignment",values,"draws",draws));
        }
        if(!blocks.isEmpty()){
            data.put("drawBlocks",new ArrayList<>(blocks.keySet()));
            log.append("实时款式共用 ").append(blocks.size()).append(" 个绘制片段，保留 ").append(sigs.size()).append(" 种结果\n");
        }
        data.put("variants",variants);if(variables.isEmpty())data.put("static",true);return data;}
    /** What frames and outfits share: files, resources, the draws replayed, fields; per assignment the signatures
     *  ("choices", taken out by the callers). unit names the choices in the log. */
    /** The 3DMigoto backend: for each assignment (a static model's one, every outfit, every animation frame), the
     *  logic core runs the mod's INIs as XXMI loads them and replays
     *  the game's draws (layout's passes); what each part's draws bind and their ranges become the draws converted,
     *  in place of the converter's own evaluation, which stays as the comparison. Any difference is logged, and the
     *  core's draws are used. When the core cannot state them (a resource of another INI, a draw kind or base vertex
     *  this converter does not build), the converter's own are used and the log says why. */
    static void coreDraws(Ini ini,File src,List<Map<String,Integer>> assignments,Map<String,String> mapping,CoreDraws core,StringBuilder log)throws Exception{
        StringBuilder why=new StringBuilder();ini.coreDraws=null;LogicLayout L=layout(ini,src,assignments,mapping,why);
        if(L==null){log.append("3dm 后端未用于本次转换：").append(why).append("；按转换器自己的求值\n");return;}
        if(L.firstDraw.isEmpty()){log.append("3dm 后端未用于本次转换：INI 没有模型绘制（没有自己的 IB 和顶点缓冲），没有可运行的绘制\n");return;}
        Map<Map<String,Integer>,List<Draw>> out=new HashMap<>();List<String> differ=new ArrayList<>();int count=0;
        List<List<Draw>> all;try{all=coreDrawsOf(L,assignments,core,Collections.emptyList(),new LinkedHashSet<>());}catch(Exception ex){log.append("3dm 后端未用于本次转换：").append(ex.getMessage()).append("；按转换器自己的求值\n");return;}
        for(int i=0;i<assignments.size();i++){Map<String,Integer> vars=assignments.get(i);List<Draw> ds=all.get(i);
            Map<String,Resource> rs=resources(ini,src,vars);
            String incomplete=incompleteComponentReplay(L.drawn.get(i),ds,rs);
            if(incomplete!=null){
                log.append("3dm 后端未用于本次转换：").append(incomplete)
                    .append(" 的公共 Component 绘制未被逻辑核心完整回放；保留转换器的兼容绘制\n");
                return;
            }
            for(Draw d:ds)if(!"skip".equalsIgnoreCase(mapping.get(lower(d.part))))count++;
            List<String> mine=new ArrayList<>(),theirs=new ArrayList<>();
            for(Draw d:L.drawn.get(i))mine.add(drawText(d,rs));for(Draw d:ds)if(!"skip".equalsIgnoreCase(mapping.get(lower(d.part))))theirs.add(drawText(d,rs));
            if(!mine.equals(theirs)){List<String> a=new ArrayList<>(mine),b=new ArrayList<>(theirs);a.removeAll(theirs);b.removeAll(mine);
                for(String x:a)differ.add("旧求值有、3dm 后端没有："+x);for(String x:b)differ.add("3dm 后端有、旧求值没有："+x);if(a.isEmpty()&&b.isEmpty())differ.add("绘制顺序不同，共 "+theirs.size()+" 次绘制");}
            out.put(new LinkedHashMap<>(vars),ds);}
        ini.coreDraws=out;
        if(differ.isEmpty())log.append("3dm 后端：由逻辑核心按 XXMI 的方式运行 INI 决定绘制（").append(count).append(" 次），与转换器自己的求值一致\n");
        else{log.append("3dm 后端：由逻辑核心按 XXMI 的方式运行 INI 决定绘制（").append(count).append(" 次），与转换器自己的求值不同，按 3dm 后端转换：\n");for(int k=0;k<differ.size()&&k<2;k++)log.append("    ").append(differ.get(k)).append('\n');if(differ.size()>2)log.append("    …共 ").append(differ.size()).append(" 处\n");}}
    private static String incompleteComponentReplay(List<Draw> expected,List<Draw> replayed,Map<String,Resource> resources){
        Set<String> parts=new HashSet<>();
        for(Draw draw:expected)if(draw.bindings.containsKey("compat:texfx-component"))parts.add(draw.part);
        if(parts.isEmpty())return null;
        List<Draw> remaining=new ArrayList<>(replayed);
        for(Draw draw:expected){
            if(!parts.contains(draw.part))continue;
            int match=-1;
            for(int i=0;i<remaining.size();i++){
                Draw candidate=remaining.get(i);
                if(draw.part.equals(candidate.part)&&draw.hash.equals(candidate.hash)&&draw.count==candidate.count
                    &&draw.start==candidate.start&&draw.base==candidate.base
                    &&Objects.equals(resource(resources,draw.bindings.get("ib")),resource(resources,candidate.bindings.get("ib")))){
                    match=i;
                    break;
                }
            }
            if(match<0)return draw.part;
            remaining.remove(match);
        }
        return null;
    }
    private static boolean usesTexFxComponent(Ini ini,File src)throws Exception{
        for(File file:logicSet(ini,src))for(String raw:ModConfig.source(file).split("\\R")){
            String[] command=kv(clean(raw));
            if(command!=null&&command[0].matches("(?:(?:pre|post)\\s+)?run")&&texFxComponent(command[1]))return true;
        }
        return false;
    }
    /** One draw as the comparison sees it: the part, its range and the file of every field. */
    private static String drawText(Draw d,Map<String,Resource> rs){StringBuilder t=new StringBuilder(d.part).append(" count=").append(d.count<0?"auto":Integer.toString(d.count)).append(" start=").append(d.start);
        String[] names={"ib","position","blend","texcoord"};String[] keys={"ib",streamKey(0),streamKey(1),streamKey(2)};
        for(int k=0;k<4;k++){String v=d.bindings.get(keys[k]);t.append(' ').append(names[k]).append('=').append(unbound(v)?"-":resource(rs,v).file.getName());}
        for(int k=0;k<3;k++){String v=d.bindings.get("ps-t"+k);t.append(" ps-t").append(k).append('=').append(v==null?"-":unbound(v)?"null":resource(rs,v).file.getName());}
        for(String field:MATERIAL_FIELDS)if(d.bindings.containsKey(field))t.append(' ').append(field).append('=').append(d.bindings.get(field));
        return t.toString();}
    /** The core's draws for every assignment: one request per 512 assignments (the INIs sent once), each run on its own
     *  engine in the core. */
    private static List<List<Draw>> coreDrawsOf(LogicLayout L,List<Map<String,Integer>> assignments,CoreDraws core,
                                               List<Object> texFx,Set<String> diagnostics)throws Exception{
        return coreDrawsOf(L,assignments,core,texFx,diagnostics,null);
    }
    private static List<List<Draw>> coreDrawsOf(LogicLayout L,List<Map<String,Integer>> assignments,CoreDraws core,
                                               List<Object> texFx,Set<String> diagnostics,List<Set<String>> effectFrames)throws Exception{
        List<Object> files=new ArrayList<>();for(int i=0;i<L.files.size();i++)files.add(Json.of("namespace",L.namespaces.get(i),"text",L.texts.get(i)));
        Map<String,Object> arguments=TextureIni.indirectArguments(L.root,L.files,L.texts,L.namespaces);
        List<List<Draw>> out=new ArrayList<>();
        int chunk=texFx.isEmpty()?512:128;
        for(int from=0;from<assignments.size();from+=chunk){List<Object> batch=new ArrayList<>();
            for(Map<String,Integer> vars:assignments.subList(from,Math.min(assignments.size(),from+chunk))){Map<String,Object> v=new LinkedHashMap<>();for(Map.Entry<String,Integer> e:vars.entrySet())v.put(e.getKey(),(long)e.getValue());batch.add(v);}
            Map<String,Object> request=Json.of("main",L.mainNs,"files",files,"assignments",batch,"passes",L.passes,"materialCalls",L.materialCalls);
            if(!arguments.isEmpty())request.put("indirectBuffers",arguments);
            if(!texFx.isEmpty())request.put("texFx",texFx);
            Map<String,Object> reply=Json.obj(Json.parse(core.run(Json.write(request))),"3dm 后端结果");
            check(Boolean.TRUE.equals(reply.get("ok")),"逻辑核心无法运行此 INI："+reply.get("reason"));
            List<Object> results=Json.arr(reply.get("results"),"results",batch.size(),batch.size());
            for(Object r:results){
                Map<String,Object> frame=Json.obj(r,"3dm 后端结果");
                out.add(coreDrawsOf(L,frame,!texFx.isEmpty(),diagnostics));
                if(effectFrames!=null){
                    Set<String> used=new TreeSet<>();
                    for(Object p:Json.arr(frame.get("passes"),"passes",1,256)){
                        Object textures=Json.obj(p,"pass").get("texFxTextures");
                        if(textures!=null)for(Object name:Json.arr(textures,"TexFx textures",0,128))used.add(Json.str(name,"TexFx texture",1024));
                    }
                    effectFrames.add(used);
                }
            }}
        return out;}
    private static Map<String,Object> probeLayerFields(LogicLayout layout,String part,Map<String,Object> bindings,String prefix){
        String[] found=new String[3];
        for(Map.Entry<String,Object> binding:bindings.entrySet()){
            String slot=binding.getKey();
            if(!slot.matches("vb[0-9]+"))continue;
            String name=coreName(binding.getValue(),prefix);
            if(unbound(name))continue;
            Resource resource=layout.probeResources.get(lower(name));
            if(resource==null)continue;
            int kind=streamKind(resource,slot);
            if(kind<0||kind>=found.length)continue;
            check(found[kind]==null,part+" 的 "+streamName(kind)+" 顶点流有多个运行时绑定");
            found[kind]=slot;
        }
        Map<String,Object> fields=new LinkedHashMap<>();
        for(int k=0;k<LOGIC_FIELDS.length;k++){
            String field=LOGIC_FIELDS[k],from=part,slot=field;
            if(k>=1&&k<=3){
                int stream=k-1;
                slot=found[stream];
                if(slot==null){
                    slot=layout.providerSlots[stream];
                    if(stream<2)from="skin";
                }
                check(slot!=null,part+" 的 "+streamName(stream)+" 顶点流来源不明");
            }
            fields.put(field,Arrays.asList(from,slot));
        }
        return fields;
    }
    private static List<Draw> coreDrawsOf(LogicLayout L,Map<String,Object> reply,boolean transparency,Set<String> diagnostics)throws Exception{
        Map<String,Map<String,Object>> byName=new LinkedHashMap<>();for(Object x:Json.arr(reply.get("passes"),"passes",1,256)){Map<String,Object> p=Json.obj(x,"pass");byName.put((String)p.get("name"),p);}
        String prefix="resource\\"+lower(L.mainNs)+"\\";List<Draw> out=new ArrayList<>();
        for(Object raw:L.passes){Map<String,Object> pass=Json.obj(raw,"pass");String part=(String)pass.get("name");if(!Json.obj(pass.get("bindings"),"bindings").containsKey("ib"))continue;Map<String,Object> got=byName.get(part);check(got!=null,"缺少绘制结果："+part);
            boolean probe=transparency&&L.probes.contains(part);
            Map<String,Object> fixedFields=probe?null:Json.obj(L.fields.get(part),"fields");
            String list=transparency?"transparency":"draws";
            for(Object dx:Json.arr(got.get(list),list,0,64))try{
                Map<String,Object> d=Json.obj(dx,"draw");Map<String,Object> b=Json.obj(d.get("bindings"),"bindings");
                // These commands execute against the live draw and do not contribute a packed index range.
                if(Boolean.TRUE.equals(d.get("fromCaller"))||Boolean.TRUE.equals(d.get("scopedNonIndexed"))||"dispatch".equals(d.get("kind"))||
                    ("draw".equals(d.get("kind"))&&Boolean.TRUE.equals(d.get("auto"))))continue;
                boolean instanced="drawindexedinstanced".equals(d.get("kind"));
                check(instanced||"drawindexed".equals(d.get("kind")),part+" 的绘制是 "+d.get("kind")+"，转换器需要索引几何");
                boolean auto=Boolean.TRUE.equals(d.get("auto"));List<Object> args=Json.arr(d.get("args"),"args",0,8);
                int count=-1,start=0,base=0;
                if(!auto){
                    check(args.size()==(instanced?5:3),part+" 的索引绘制参数");
                    count=drawInt(args.get(0),0);start=drawInt(args.get(instanced?2:1),0);
                    base=drawInt(args.get(instanced?3:2),Integer.MIN_VALUE);
                    if(count==0)continue;
                }
                String ib=coreName(b.get("ib"),prefix);if("null".equals(ib)||(transparency&&ib==null))continue;
                check(ib!=null,part+" 的绘制没有用 MOD 的索引缓冲");
                Map<String,Object> fields=probe?probeLayerFields(L,part,b,prefix):fixedFields;
                Map<String,String> bindings=new LinkedHashMap<>();bindings.put("ib",ib);
                for(int k=0;k<3;k++){String t=coreName(b.get("ps-t"+k),prefix);if(t!=null)bindings.put("ps-t"+k,t);}
                for(String field:MATERIAL_FIELDS)if(b.containsKey(field))bindings.put(field,coreName(b.get(field),prefix));
                String[] f={"position","blend","texcoord"};
                for(int k=0;k<3;k++){List<Object> at=Json.arr(fields.get(f[k]),"field",2,2);String from=(String)at.get(0),slot=(String)at.get(1);Object ref;
                    if(from.equals(part))ref=b.get(slot);else{Map<String,Object> other=byName.get(from);check(other!=null,"缺少绘制结果："+from);List<Object> od=Json.arr(other.get("draws"),"draws",0,64);
                        ref=Json.obj(od.isEmpty()?other.get("bindings"):Json.obj(od.get(0),"draw").get("bindings"),"bindings").get(slot);}
                    String n=coreName(ref,prefix);check(n!=null&&!n.equals("null"),part+" 的 "+streamName(k)+" 顶点流不是 MOD 的资源（"+ref+"）");bindings.put(streamKey(k),n);}
                Draw x=new Draw(part,bindings,count,start);x.base=base;x.hash=String.valueOf(Json.obj(pass.get("bindings"),"bindings").get("ib"));
                x.issuer=part;if(probe)x.layerFields=fields;out.add(x);
            }catch(IllegalArgumentException ex){
                if(!transparency)throw ex;
                if(diagnostics.size()<16)diagnostics.add(part+"："+ex.getMessage());
            }
        }
        return out;}
    private static int drawInt(Object arg,int minimum){
        double n=((Number)arg).doubleValue();
        check(n>=minimum&&n<=Integer.MAX_VALUE&&n==Math.floor(n),"索引绘制参数超出整数范围："+arg);
        return (int)n;
    }
    /** A core ref as the converter names the resource: the main INI's [Resource] by section name, "null", or null for
     *  the game's own or nothing bound. A resource of another INI is not one this converter can read. */
    private static String coreName(Object ref,String prefix){if(!(ref instanceof String))return null;String r=(String)ref;if(r.equals("null"))return "null";if(!r.startsWith("mod:"))return null;
        String key=r.substring(4);check(key.startsWith(prefix),"用到另一个 INI 的资源 "+key);return "resource"+key.substring(prefix.length());}

    private static List<Object> installedTexFx(File root)throws Exception{
        for(String directory:new String[]{BundledLibraries.DIR,".vulkan-libraries"}){
            File library=new File(root,directory),manifest=new File(library,TextureMod.FILE);
            if(!manifest.isFile())continue;
            Map<String,Object> doc=Json.obj(Json.read(manifest,1L<<20),"公共组件清单");
            boolean relative=doc.get("gpuComponent") instanceof Number&&((Number)doc.get("gpuComponent")).intValue()==1;
            List<Object> files=new ArrayList<>();
            for(Object raw:Json.arr(doc.get("gpuIncludes"),"gpuIncludes",0,32)){
                Map<String,Object> row=Json.obj(raw,"公共组件 INI");
                String path=(String)row.get("path"),name=(String)row.get("file");
                if(relative)path="Libraries\\"+path;
                if(!lower(path).startsWith("libraries\\texfx\\"))continue;
                check(name.matches("source-[0-9]+\\.ini"),"TexFx 组件 INI 文件名无效");
                File file=inside(library,name);
                check(file.length()<=2L<<20,"TexFx 组件 INI 超出大小上限");
                files.add(Json.of("path",path,"text",ModConfig.source(file)));
            }
            if(!files.isEmpty())return files;
        }
        return Collections.emptyList();
    }

    private static List<Map<String,Integer>> transparencyAssignments(Variation variation){
        if(variation.groups.size()<=1)return variation.runs;
        return expandedStyles(variation.ini,Collections.singletonList(variation.ini.vars),variation.names);
    }

    private static void packTransparency(Ini ini,File src,Build b,List<Map<String,Integer>> kept,Variation variation,
                                         List<Bones> bones,Map<String,String> mapping,String fallback,
                                         CoreDraws core,StringBuilder log)throws Exception{
        if(!b.indexedVulkan)return;
        LayerReplay replay=replayTransparency(ini,src,kept,variation,mapping,core,log);
        if(replay!=null)packTransparency(ini,src,b,bones,mapping,fallback,replay,replay.frames,replay.resources,log);
    }
    private static final class LayerReplay {
        LogicLayout layout;
        List<List<Draw>> frames;
        Map<String,Resource> resources;
        final List<Set<String>> textures=new ArrayList<>();
        final Map<String,Set<String>> fields=new HashMap<>();
        final Set<String> unstableStreams=new HashSet<>();
    }
    private static LayerReplay replayTransparency(Ini ini,File src,List<Map<String,Integer>> kept,Variation variation,
                                                  Map<String,String> mapping,CoreDraws core,StringBuilder log)throws Exception{
        if(core==null||ini.shaderLibraryRoot==null)return null;
        boolean referenced=false;
        for(File file:logicSet(ini,src)){
            for(String raw:ModConfig.source(file).split("\\R")){
                String[] call=kv(clean(raw));
                if(call==null)continue;
                String command=call[0].replaceFirst("^(?:pre|post)\\s+","");
                if(command.equals("run")&&(texFxTransparency(call[1])||(variation==null&&texFxComponent(call[1])))){
                    referenced=true;break;
                }
                if(variation==null&&(command.equals("ps-t69")||command.equals("ps-t70"))){referenced=true;break;}
            }
            if(referenced)break;
        }
        if(!referenced)return null;
        LayerReplay replay=new LayerReplay();
        Set<String> diagnostics=new LinkedHashSet<>();
        try{
            List<Object> files=installedTexFx(ini.shaderLibraryRoot);
            check(!files.isEmpty(),"找不到公共 TexFx 组件");
            StringBuilder why=new StringBuilder();replay.layout=layout(ini,src,kept,mapping,why);
            check(replay.layout!=null,"缺少可匹配的模型绘制 "+why);
            replay.resources=resources(ini,src,variation==null?kept.get(0):variation.runs.get(0));
            probeTransparency(ini,replay.layout,replay.resources,mapping,diagnostics);
            if(replay.layout.firstDraw.isEmpty()&&replay.layout.probes.isEmpty())return null;
            replay.frames=coreDrawsOf(replay.layout,variation==null?kept:transparencyAssignments(variation),core,files,
                                     diagnostics,variation==null?replay.textures:null);
        }catch(StyleWarning warning){throw warning;}
        catch(Exception ex){
            log.append("TexFx 独立透明资源未打包：").append(ex.getMessage()).append('\n');return null;
        }
        Map<String,Map<String,Object>> streams=new HashMap<>();
        for(List<Draw> draws:replay.frames)for(Draw layer:draws){
            Set<String> fields=replay.fields.computeIfAbsent(layer.part,k->new TreeSet<>());
            for(String field:MATERIAL_FIELDS)if(layer.bindings.containsKey(field))fields.add(field);
            if(layer.layerFields!=null){
                Map<String,Object> prior=streams.putIfAbsent(layer.part,layer.layerFields);
                if(prior!=null&&!prior.equals(layer.layerFields))replay.unstableStreams.add(layer.part);
            }
        }
        for(String part:replay.unstableStreams)diagnostics.add(part+"：不同款式使用不同的顶点流绑定，无法共用透明绘制入口");
        for(String message:diagnostics)log.append("TexFx 透明资源：").append(message).append('\n');
        return replay;
    }

    private static void packTransparency(Ini ini,File src,Build b,List<Bones> bones,Map<String,String> mapping,String fallback,
                                         LayerReplay replay,List<List<Draw>> samples,Map<String,Resource> rs,StringBuilder log)throws Exception{
        LogicLayout layout=replay.layout;
        Set<String> diagnostics=new LinkedHashSet<>();
        Map<String,Group> sources=new HashMap<>(),byIb=new HashMap<>(),groups=new LinkedHashMap<>(b.groups);
        Set<String> ambiguous=new HashSet<>(),ambiguousIb=new HashSet<>();
        for(Group owner:b.groups.values())for(Map.Entry<String,Integer> entry:owner.sectionSlots.entrySet()){
            if(entry.getValue()<0)continue;
            if(sources.putIfAbsent(entry.getKey(),owner)!=null)ambiguous.add(entry.getKey());
            String hash=entry.getKey().substring(entry.getKey().lastIndexOf('|')+1);
            Group previous=byIb.putIfAbsent(hash,owner);
            if(previous!=null&&previous!=owner)ambiguousIb.add(hash);
        }
        Map<Group,Map<List<String>,Draw>> byPart=new LinkedHashMap<>();
        for(List<Draw> draws:samples)for(Draw layer:draws){
            String source=lower(layer.part)+"|"+layer.hash;
            if(ambiguous.contains(source)||replay.unstableStreams.contains(layer.part))continue;
            Group owner=sources.get(source);
            if(owner==null&&layer.layerFields!=null){
                Bones target=null;
                try{target=target(layer.part,bones,mapping);}
                catch(IllegalArgumentException ex){
                    if(mapping.containsKey(lower(layer.part))){diagnostics.add(layer.part+"："+ex.getMessage());continue;}
                }
                if(ambiguousIb.contains(layer.hash)){diagnostics.add(layer.part+"：原始 IB 对应多个渲染器");continue;}
                Group shared=byIb.get(layer.hash);
                if(target==null&&shared!=null)target=shared.bones;
                if(target==null&&fallback!=null)for(Bones candidate:bones)if(candidate.name.equalsIgnoreCase(fallback)){target=candidate;break;}
                if(target==null||(shared!=null&&shared.bones!=target)){
                    diagnostics.add(layer.part+"：无法确认透明绘制的渲染器");continue;
                }
                Bones resolved=target;
                owner=groups.computeIfAbsent(lower(target.name),k->new Group(resolved,"Part"+groups.size()));
                byIb.putIfAbsent(layer.hash,owner);sources.put(source,owner);
            }
            if(owner==null)continue;
            Set<String> names=new LinkedHashSet<>(Arrays.asList(LOGIC_FIELDS));
            Set<String> material=new TreeSet<>(layer.layerFields!=null?layer.layerFields.keySet():
                Json.obj(layout.fields.get(layer.part),"透明绘制字段").keySet());
            material.removeAll(names);material.addAll(replay.fields.get(layer.part));names.addAll(material);
            StringBuilder why=new StringBuilder();
            String key=logicSignature(Collections.singletonList(layer),true,layout.byName,layout.table,layout.mainNs,names,why);
            if(key==null){if(diagnostics.size()<16)diagnostics.add(why.toString());continue;}
            byPart.computeIfAbsent(owner,g->new LinkedHashMap<>()).putIfAbsent(Arrays.asList(source,key),layer);
        }
        int rows=0;
        // Resource definitions are resolved by the command interpreter; both ordinary and layer buffers
        // are packed with the same index rebasing and vertex format conversions.
        for(Map.Entry<Group,Map<List<String>,Draw>> item:byPart.entrySet()){
            Group owner=item.getKey(),extra=new Group(owner.bones,owner.name);
            extra.sourceSlots.putAll(owner.sourceSlots);extra.sectionSlots.putAll(owner.sectionSlots);extra.sourceDraws.addAll(owner.sourceDraws);
            Build materialRegistry=new Build();materialRegistry.materials.putAll(b.materials);
            List<Object> packed=new ArrayList<>();
            boolean onlyLayers=owner.vertices.size()==0;
            long before=ini.review==null?0:ini.review.links;
            try{
                check(item.getValue().size()<=1024,"透明绘制范围超过部件预算");
                for(Map.Entry<List<String>,Draw> entry:item.getValue().entrySet()){
                    Draw layer=entry.getValue();boolean rigid=rigid(owner.bones);
                    int sourceSlot=sourceDraw(ini,extra,layer);check(sourceSlot>=0,"缺少可匹配的透明绘制入口："+layer.part);
                    if(layer.layerFields!=null){
                        check(sourceSlot>=owner.sourceDraws.size(),"透明绘制入口与普通绘制重合："+layer.part);
                        Json.obj(extra.sourceDraws.get(sourceSlot),"透明绘制入口").put("texFxOnly",true);
                    }
                    Resource pos=stream(rs,layer.bindings,0),blend=rigid?new Resource(pos.file,32,""):stream(rs,layer.bindings,1);
                    Resource tex=stream(rs,layer.bindings,2),ib=resource(rs,layer.bindings.get("ib"));
                    check(ib!=null,"缺少透明绘制索引流");
                    Resource[] tx=textures(ini,layer,rs);boolean flip=rigid||tx[0]!=null;
                    int stride=indexStride(ib),count=indexCount(layer,ib.file.length(),stride);
                    int[] range=owner.ranges.get(indexRange(layer,vertexStreams(pos,blend,tex,rigid,flip),ib,stride,count));
                    boolean ownGeometry=range==null;
                    if(ownGeometry)range=packRange(extra,b,layer,pos,blend,tex,ib,rigid?owner.bones.count:512,flip,ini.review,reviewLimit(ini,extra,layer,src));
                    check(extra.vertices.requiredBones<=512,"透明绘制的独立蒙皮输入超出矩阵范围");
                    MaterialDef mat=packedMaterial(materialRegistry,tx,flip);
                    packed.add(Json.of("key",entry.getKey().get(1),"start",range[0],"count",range[1],"material",mat.name,
                        "extra",ownGeometry&&!onlyLayers,"sourceSlot",sourceSlot));
                }
                check((long)owner.vertices.size()+extra.vertices.size()<=500000&&
                    (long)owner.indices.size()+extra.indices.size()<=15000000&&materialRegistry.materials.size()<=256,
                    "透明几何或材质超过模型预算");
                fixUnweighted(extra);
                owner.sourceSlots.putAll(extra.sourceSlots);owner.sectionSlots.putAll(extra.sectionSlots);
                owner.sourceDraws.clear();owner.sourceDraws.addAll(extra.sourceDraws);
                if(onlyLayers){
                    owner.vertices=extra.vertices;owner.indices=extra.indices;
                    extra=new Group(owner.bones,owner.name);owner.vulkanOnly=true;
                    b.groups.put(lower(owner.bones.name),owner);
                }
                owner.transparency=extra;extra.draws=packed;b.materials.putAll(materialRegistry.materials);rows+=packed.size();
                for(Draw layer:item.getValue().values()){
                    ini.transparencyMaterialFields.put(layer.part,replay.fields.get(layer.part));
                    if(layer.layerFields!=null)ini.transparencyPasses.putIfAbsent(layer.part,layer);
                }
            }catch(IllegalArgumentException|IOException ex){
                if(ini.review!=null)ini.review.links=before;
                log.append("TexFx ").append(owner.bones.name).append(" 透明资源未打包：").append(ex.getMessage()).append('\n');}
        }
        for(String message:diagnostics)log.append("TexFx 透明资源：").append(message).append('\n');
        if(rows>0)log.append("TexFx 独立透明资源：").append(rows).append(" 个索引和材质快照\n");
    }
    /** What the logic core needs to replay an assignment's draws as the game issues them: the INIs XXMI loads with
     *  their namespaces, every [Resource] by identity, the draws (the skinning pass with the Position / Blend hashes,
     *  then each part's IB hash and first index) and where each field of a part is read; plus the converter's own
     *  draws per assignment. Null, with the reason in why, when that cannot be stated. */
    static final class LogicLayout {final List<File> files=new ArrayList<>();final List<String> namespaces=new ArrayList<>(),texts=new ArrayList<>();String mainNs;File root;Map<String,String> table;
        final Map<String,Map<String,String>> materialCalls=new LinkedHashMap<>();
        final Map<String,LogicSection> byName=new LinkedHashMap<>();final List<Object> passes=new ArrayList<>();final Map<String,Object> fields=new LinkedHashMap<>();
        final String[] providerHashes=new String[3],providerSlots=new String[3];
        final Set<String> probes=new HashSet<>();Map<String,Resource> probeResources;
        final Map<String,Draw> firstDraw=new LinkedHashMap<>();final List<List<Draw>> drawn=new ArrayList<>();}
    private static void addLogicPass(LogicLayout layout,String part,String ib,Long first,Long count){
        addLogicPass(layout,part,ib,first,count,layout.providerHashes,layout.providerSlots);
    }
    private static void addLogicPass(LogicLayout layout,String part,String ib,Long first,Long count,String[] hashes,String[] slots){
        Map<String,Object> bindings=new LinkedHashMap<>();bindings.put("ib",ib);
        if(hashes[2]!=null)bindings.put(slots[2],hashes[2]);
        Map<String,Object> call=Json.of("instance_count",1L,"first_instance",0L);
        if(first!=null)call.put("first_index",first);
        if(count!=null)call.put("index_count",count);
        layout.passes.add(Json.of("name",part,"bindings",bindings,"checks",Arrays.asList("vb0","vb1","vb2","ib"),"call",call));
    }
    private static void probeTransparency(Ini ini,LogicLayout layout,Map<String,Resource> resources,Map<String,String> mapping,
                                          Set<String> diagnostics){
        Map<String,Integer> rules=new HashMap<>();
        Set<String> split=new HashSet<>(),used=new HashSet<>();
        for(LogicSection section:layout.byName.values()){
            rules.merge(section.hash+"|"+section.first,1,Integer::sum);
            if(section.first!=null)split.add(section.hash);
            if(layout.firstDraw.containsKey(section.name))used.add(section.hash+"|"+section.first);
        }
        layout.probeResources=resources;
        for(LogicSection section:layout.byName.values()){
            String key=section.hash+"|"+section.first;
            if(!section.hash.matches("[0-9a-f]{8}")||used.contains(key)||rules.get(key)!=1||
               (section.first==null&&split.contains(section.hash))||"skip".equalsIgnoreCase(mapping.get(lower(section.name))))continue;
            Map<String,Object> rule;
            try{rule=sourceRule(ini,section.name,section.hash);}
            catch(IllegalArgumentException ex){diagnostics.add(section.name+"："+ex.getMessage());continue;}
            if(rule==null)continue;
            if(layout.passes.size()>=256){diagnostics.add("独立透明绘制的候选入口超过回放预算");break;}
            addLogicPass(layout,section.name,section.hash,section.first,(Long)rule.get("count"));
            layout.probes.add(section.name);
        }
    }
    private static String addSkinInput(Ini ini,LogicLayout layout,Map<Map<String,String>,String> passes,List<Object> inputs,
                                       String[] hashes,String[] slots){
        Map<String,String> bindings=new LinkedHashMap<>();
        for(int k=0;k<2;k++)if(hashes[k]!=null){
            check(bindings.put(slots[k],hashes[k])==null,"Position 和 Blend 在同一槽位");
        }
        if(bindings.isEmpty())return null;
        String name=passes.get(bindings);
        if(name!=null)return name;
        name=passes.isEmpty()?"skin":"skin"+passes.size();
        while(layout.firstDraw.containsKey(name)||passes.containsValue(name))name+="_";
        passes.put(bindings,name);
        if(hashes[0]!=null&&hashes[0].equals(hashes[1])&&ini.pairedTriggers.containsValue(hashes[0])){
            // The override never reads either original VB. Seed a single check
            // and let the command list write both views, exactly once.
            inputs.add(Json.of("name",name,"bindings",Json.of(slots[0],hashes[0]),
                "checks",Collections.singletonList(slots[0]),"pairedOutput",slots[1]));
        }else inputs.add(Json.of("name",name,"bindings",bindings,"checks",new ArrayList<>(bindings.keySet())));
        return name;
    }
    static LogicLayout layout(Ini ini,File src,List<Map<String,Integer>> assignments,Map<String,String> mapping,StringBuilder why)throws Exception{
        LogicLayout L=new LogicLayout();L.root=src;List<File> files=logicSet(ini,src);
        if(files.isEmpty()||files.size()>64){why.append("INI 文件数 ").append(files.size());return null;}
        long total=0;
        for(File f:files){String body=ini.source(f);total+=body.length();
            if(total>8L*1024*1024){why.append("INI 合计超过 8 MiB");return null;}
            String ns=logicNamespace(src,placed(ini,src,f),body);L.files.add(f);L.namespaces.add(ns);L.texts.add(body);if(f.getCanonicalFile().equals(ini.file.getCanonicalFile()))L.mainNs=ns;}
        if(L.mainNs==null){why.append("主 INI 不在 XXMI 会加载的文件里");return null;}
        List<File> seen=new ArrayList<>();for(File f:files)seen.add(placed(ini,src,f));L.table=logicResources(src,seen,L.namespaces,L.texts);
        List<LogicSection> sections=logicSections(ini,why);if(sections==null)return null;
        for(LogicSection x:sections)L.byName.put(x.name,x);
        Map<String,Integer> vars0=assignments.get(0);Map<String,Resource> rs0=resources(ini,src,vars0);
        // The vertex-buffer sections that serve every part (no draw, no IB): their hash and the slot they bind.
        String[] hash=L.providerHashes,slot=L.providerSlots;
        List<Evaluated> providers=new ArrayList<>();
        boolean multiple=false;
        for(Section s:ini.sections.values())if(lower(s.name).startsWith("textureoverride")){Evaluated e=new Evaluated(ini,s,vars0,rs0);
            if(e.declaresDraw||e.bindings.containsKey("ib")||e.hash.isEmpty())continue;
            providers.add(e);
            for(int k=0;k<3;k++){String v=e.bindings.get(streamKey(k));if(v==null)continue;String at=null;
                for(Map.Entry<String,String> b:e.bindings.entrySet())if(b.getKey().matches("vb[0-9]+")&&v.equals(b.getValue()))at=b.getKey();
                if(at==null)continue;
                if(hash[k]!=null&&!(hash[k].equals(e.hash)&&slot[k].equals(at)))multiple=true;
                hash[k]=e.hash;slot[k]=at;}}
        // Every assignment's draws; the parts are the sections that draw in any of them.
        // The draws converted: the 3DMigoto backend's once it ran (the logic data then records what the core in the game
        // will select), else the converter's own.
        boolean packed=false;
        for(Map<String,Integer> vars:assignments){
            List<Draw> ds=new ArrayList<>();
            List<Draw> core=ini.coreDraws==null?null:ini.coreDraws.get(vars);
            for(Draw d:core!=null?core:drawCalls(ini,vars,resources(ini,src,vars),mapping)){
                if("skip".equalsIgnoreCase(mapping.get(lower(d.part))))continue;
                packed|=d.bindings.containsKey(streamKey(3));
                ds.add(d);L.firstDraw.putIfAbsent(d.part,d);
            }
            L.drawn.add(ds);
        }
        for(Draw draw:ini.runtimeDraws){
            packed|=draw.bindings.containsKey(streamKey(3));
            L.firstDraw.putIfAbsent(draw.part,draw);
        }
        for(Map.Entry<String,Draw> pass:ini.transparencyPasses.entrySet()){
            packed|=pass.getValue().bindings.containsKey(streamKey(3));
            L.firstDraw.putIfAbsent(pass.getKey(),pass.getValue());
        }
        if(packed){why.append("合并静态顶点流使用内置转换器");return null;}
        Set<String> keys=new HashSet<>();
        // A model can contain independent skinned meshes. Resolve the provider
        // for each actual draw by its selected resource, never by INI order.
        if(multiple){Arrays.fill(hash,null);Arrays.fill(slot,null);}
        Map<Map<String,String>,String> skinPasses=new LinkedHashMap<>();
        List<Object> skinInputs=new ArrayList<>();
        // Layer-only packages discover their first IB during the transparency probe.
        String commonSkin=multiple?null:addSkinInput(ini,L,skinPasses,skinInputs,hash,slot);
        Map<String,Set<String>> captured=new HashMap<>();
        // A material snapshot may only exist on a non-default branch.
        List<List<Draw>> materialDraws=new ArrayList<>(L.drawn);
        materialDraws.add(ini.runtimeDraws);
        for(List<Draw> draws:materialDraws)for(Draw row:draws){
            Set<String> used=captured.computeIfAbsent(row.part,k->new TreeSet<>());
            for(String field:MATERIAL_FIELDS)if(row.bindings.containsKey(field))used.add(field);
        }
        for(Draw d:L.firstDraw.values()){LogicSection own=L.byName.get(d.part);Long first=own==null?null:own.first;
            if(!keys.add(d.hash+"|"+first)){why.append(d.part).append(" 和另一个部件的 hash / match_first_index 相同，无法分开");return null;}
            Long count=d.layerFields==null?null:(Long)sourceRule(ini,d.part,d.hash).get("count");
            if(multiple){
                hash=new String[3];slot=new String[3];
                for(int k=0;k<3;k++){
                    String target=d.bindings.get(streamKey(k));
                    if(unbound(target))continue;
                    for(Evaluated provider:streamProviders(ini,d,k,providers,rs0)){
                        String bound=provider.bindings.get(streamKey(k));
                        if(unbound(bound)||!identity(resource(rs0,target)).equals(identity(resource(rs0,bound))))continue;
                        for(Map.Entry<String,String> entry:provider.bindings.entrySet()){
                            String at=entry.getKey();
                            if(!at.matches("vb[0-9]+")||!bound.equals(entry.getValue()))continue;
                            if(hash[k]!=null&&(!hash[k].equals(provider.hash)||!slot[k].equals(at))){
                                why.append(d.part).append(" 的 ").append(streamName(k)).append(" 顶点流绑定有歧义");return null;
                            }
                            hash[k]=provider.hash;slot[k]=at;
                        }
                    }
                }
            }
            String skinPass=multiple?addSkinInput(ini,L,skinPasses,skinInputs,hash,slot):commonSkin;
            addLogicPass(L,d.part,d.hash,first,count,hash,slot);
            Map<String,Object> r=new LinkedHashMap<>();
            if(d.layerFields!=null)r.putAll(d.layerFields);
            else for(String f:LOGIC_FIELDS){String from=d.part,at=f;
                if(!f.equals("ib")&&!f.startsWith("ps-t")){int k=f.equals("position")?0:f.equals("blend")?1:2;String v=d.bindings.get(streamKey(k));at=null;
                    for(Map.Entry<String,String> x:d.bindings.entrySet())if(x.getKey().matches("vb[0-9]+")&&v!=null&&v.equals(x.getValue()))at=x.getKey();   // its own binding
                    if(at==null){if(hash[k]==null){why.append(d.part).append(" 的 ").append(streamName(k)).append(" 来源不明");return null;}at=slot[k];if(k<2)from=skinPass;}}
                r.put(f,Arrays.asList(from,at));}
            Set<String> material=captured.computeIfAbsent(d.part,k->new TreeSet<>());
            material.addAll(ini.transparencyMaterialFields.getOrDefault(d.part,Collections.emptySet()));
            for(String field:material)
                r.put(field,Arrays.asList(d.part,field));
            L.fields.put(d.part,r);}
        L.passes.addAll(0,skinInputs);
        for(String body:L.texts)for(String line:body.split("\\R")){
            String[] call=kv(clean(line));if(call==null||!call[0].replaceFirst("^(?:pre|post)\\s+","").equals("run"))continue;
            String name=lower(call[1]);if(MATERIAL_CALLS.containsKey(name))L.materialCalls.put(name,MATERIAL_CALLS.get(name));
        }
        return L;}
    private static void indexPackedDraws(Build build,LogicLayout layout,Ini ini){
        for(Group group:build.groups.values()){
            if(group.draws==null)continue;
            Map<String,LinkedHashSet<String>> identities=new HashMap<>();
            for(ComboRows combo:group.combos.values())for(int i=0;i<combo.authored.size();i++){
                Draw draw=combo.authored.get(i);String[] row=combo.rows.get(i);
                if(row[2].isEmpty()||!layout.fields.containsKey(draw.part))continue;
                Map<String,Object> fields=Json.obj(layout.fields.get(draw.part),"fields");
                if(group.runtimeDraws!=null){
                    // Each input stream must stay observable at the same native slot, even when its resource changes.
                    for(int stream=0;stream<3;stream++){
                        String logical=new String[]{"position","blend","texcoord"}[stream];
                        List<Object> entry=Json.arr(fields.get(logical),logical,2,2);
                        String slot=(String)entry.get(1),bound=draw.bindings.get(slot),target=draw.bindings.get(streamKey(stream));
                        String initial=layout.firstDraw.get(draw.part).bindings.get(streamKey(stream));
                        boolean alternative=alternatives(ini,draw,stream).containsValue(target);
                        check(Objects.equals(initial,target)||alternative||draw.part.equals(entry.get(0))&&Objects.equals(bound,target),
                            "动态顶点流的槽位或用途发生变化 "+draw.part+" "+slot);
                    }
                }
                int[] range=combo.subs.get(i);
                String key=range[0]+","+range[1]+","+row[0]+","+row[1]+","+row[2];
                LinkedHashSet<String> choices=identities.computeIfAbsent(key,k->new LinkedHashSet<>());
                if(group.runtimeDraws==null&&choices.size()>=32)continue;
                String identity=logicSignature(Collections.singletonList(draw),true,layout.byName,layout.table,layout.mainNs,
                    fields.keySet(),new StringBuilder());
                boolean valid=identity!=null&&identity.length()<=8192&&identity.indexOf('|')==identity.length()-1;
                if(group.runtimeDraws!=null){
                    check(valid,"运行时绘制缺少可识别的资源绑定："+draw.part);
                    check(choices.size()<32||choices.contains(identity),"运行时绘制的资源别名超过当前模型格式上限："+draw.part);
                }
                if(valid)choices.add(identity);
            }
            if(group.runtimeDraws!=null){
                for(Object item:group.runtimeDraws){Map<String,Object> row=Json.obj(item,"runtimeDraw");
                    Set<String> choices=identities.get(packedRowKey(row));
                    check(choices!=null&&!choices.isEmpty(),"运行时几何缺少资源身份记录");
                    check(!group.splitAttributes||choices.size()==1,"独立顶点属性存在多个资源别名，保留完整顶点流");
                    row.put("resourceKeys",new ArrayList<>(choices));
                }
            }else for(Object item:group.draws){Map<String,Object> row=Json.obj(item,"draw");
                Set<String> choices=identities.get(packedRowKey(row));
                if(choices!=null&&!choices.isEmpty())row.put("resourceKeys",new ArrayList<>(choices));
            }
        }
    }
    private static String packedRowKey(Map<String,Object> row){
        return row.get("start")+","+row.get("count")+","+row.get("material")+","+row.get("slot")+","+row.get("sourceSlot");
    }
    private static Map<String,Object> logicData(Ini ini,File src,List<Map<String,Integer>> assignments,Map<String,String> mapping,File out,StringBuilder log,String unit,Build build)throws Exception{
        StringBuilder why=new StringBuilder();LogicLayout L=layout(ini,src,assignments,mapping,why);if(L==null){log.append("逻辑核心数据：").append(why).append("，不写入\n");return null;}
        if(L.firstDraw.isEmpty())return null;
        File dir=new File(out,"logic");check(dir.mkdirs(),"无法创建 logic 目录");List<Object> list=new ArrayList<>();
        for(int i=0;i<L.files.size();i++){write(dir,i+".ini",text(L.texts.get(i)));list.add(Json.of("namespace",L.namespaces.get(i),"file","logic/"+i+".ini"));}
        List<File> files=L.files;String mainNs=L.mainNs;Map<String,String> table=L.table;Map<String,LogicSection> byName=L.byName;List<Object> passes=L.passes;Map<String,Object> fields=L.fields;
        Map<String,Draw> firstDraw=L.firstDraw;List<List<Draw>> drawn=L.drawn;List<String> texts=L.texts;
        // Whether a part's own draw is skipped: any section 3DMigoto matches for it (same hash, its first index or none) skips.
        List<Object> frames=new ArrayList<>();boolean ordered=true;
        for(int i=0;i<assignments.size();i++){Map<String,Integer> vars=assignments.get(i);Map<String,Resource> rs=resources(ini,src,vars);Map<String,Object> sig=new LinkedHashMap<>();
            for(Draw part:firstDraw.values()){LogicSection own=byName.get(part.part);Long first=own==null?null:own.first;boolean skip=false;
                for(Section s:ini.sections.values())if(lower(s.name).startsWith("textureoverride")){LogicSection x=byName.get(s.name.substring(15));
                    if(x==null||!x.hash.equals(part.hash)||(x.first!=null&&!x.first.equals(first)))continue;skip|="skip".equals(new Evaluated(ini,s,vars,rs).bindings.get("handling"));}
                List<Draw> mine=new ArrayList<>();for(Draw d:drawn.get(i))if(d.part.equals(part.part))mine.add(d);
                if(ordered&&!mine.equals(logicOrder(mine,byName)))ordered=false;
                String text=logicSignature(mine,skip,byName,table,mainNs,Json.obj(fields.get(part.part),"fields").keySet(),why);if(text==null){log.append("逻辑核心数据：").append(why).append("，不写入\n");return null;}
                sig.put(part.part,text);}
            frames.add(sig);}
        List<Object> keyList=logicKeys(texts);
        log.append("逻辑核心数据：").append(files.size()).append(" 个 INI、").append(table.size()).append(" 个资源、").append(passes.size()).append(" 次绘制、").append(frames.size()).append(" ").append(unit).append("的资源记录、").append(keyList.size()).append(" 个可在 App 里按的按键\n");
        Map<String,Object> result=Json.of("signature",L.materialCalls.isEmpty()?2:3,"ordered",ordered,"main",mainNs,"files",list,"resources",table,"passes",passes,"fields",fields,"choices",frames,"keys",keyList);if(!L.materialCalls.isEmpty())result.put("materialCalls",L.materialCalls);
        if(build!=null){
            indexPackedDraws(build,L,ini);
            if(ini.sampledSlots!=0)result.put("sampledSlots",ini.sampledSlots);
            if(!ini.liveTextures.isEmpty()){
                Map<String,Object> dynamic=new LinkedHashMap<>();
                Map<String,Resource> resources=resources(ini,src,ini.vars);
                Set<String> unclassified=new LinkedHashSet<>();
                for(Map.Entry<String,Integer> assignment:ini.liveTextures.entrySet()){
                    String resource=assignment.getKey(),key=logicRef(resource,table,mainNs);
                    check(key!=null,"实时材质缺少资源身份："+resource);
                    Resource image=resources.get(resource);
                    int slots=assignment.getValue();
                    int role=Integer.numberOfTrailingZeros(slots);
                    // Only used to recover symmetric filter tables when none of the
                    // original PC texture hashes exists on the device. Actual writes
                    // always select the destination view at draw time.
                    if(Integer.bitCount(slots)>1){
                        int evidence=ini.filterChannels.getOrDefault(resource,0);
                        role=Integer.bitCount(evidence)==1?Integer.numberOfTrailingZeros(evidence):-1;
                    }
                    if(role<0||(slots&(1<<role))==0){
                        unclassified.add(key);
                        role=Integer.numberOfTrailingZeros(slots);
                    }
                    // The same SRV may be moved between registers. Its format,
                    // transfer function and mip chain belong to the resource.
                    Resource[] channels=new Resource[3];channels[role]=image;
                    dynamic.put(key,packedMaterial(build,channels,false).name);
                }
                result.put("slotMaterials",dynamic);
                result.put("bindBySlot",true);
                if(!unclassified.isEmpty())result.put("unclassifiedSlots",new ArrayList<>(unclassified));
            }
        }
        TextureIni.writeModelStages(src,ini.shaderLibraryRoot,ini.managedShaderLibraryRoot,files,texts,L.namespaces,out,result,log,ini.bundleMeshes);return result;}
    /** The [Key] sections of the logic files, for the App's switch panel: every type (activate, toggle, hold, cycle; the
     *  first type= line counts, as in 3DMigoto), the file's index, the section as the file writes it, "back" for a cycle
     *  with back =, "bind" (its key= values, as labels) and "presets": what each preset assigns, split as 3DMigoto splits a
     *  cycle (KeyOverrideCycle::ParseIniSection: comma lists by position, a blank or non-numeric entry leaves the variable
     *  alone; one preset for the other types), with "special" when that preset has a condition or a run (then choosing
     *  it directly may not equal stepping to it, and the App only steps). A section without key= or back= is not a key. */
    static List<Object> logicKeys(List<String> texts){List<Object> out=new ArrayList<>();Set<String> seen=new HashSet<>();
        for(int i=0;i<texts.size();i++){
            // Only compare local variable names within the same INI.
            Map<String,Integer> readers=new HashMap<>();
            Map<String,List<Map<String,Object>>> writers=new HashMap<>();
            String section=null;Map<String,String> first=new LinkedHashMap<>();List<String> binds=new ArrayList<>();boolean back=false;
            for(String raw:(texts.get(i)+"\n[]").split("\r?\n")){String line=raw.trim();
                if(line.startsWith("[")&&line.endsWith("]")){
                    if(section!=null&&(!binds.isEmpty()||back)&&out.size()<256&&seen.add(i+"|"+lower(section))){
                        String t=first.getOrDefault("type","activate");if(!t.equals("cycle")&&!t.equals("toggle")&&!t.equals("hold"))t="activate";
                        Map<String,Object> k=Json.of("file",i,"section",section,"type",t);if(back&&t.equals("cycle"))k.put("back",true);
                        k.put("bind",new ArrayList<Object>(binds.subList(0,Math.min(binds.size(),8))));k.put("presets",keyPresets(first,t.equals("cycle")));
                        String guard=lower(first.getOrDefault("condition",""));
                        Matcher refs=CONDITION_VAR.matcher(guard);
                        Set<String> inputs=new HashSet<>();
                        while(refs.find())inputs.add(refs.group());
                        for(String v:inputs)readers.merge(v,1,Integer::sum);
                        // A common external guard is still evaluated by the engine on every selection.
                        if(t.equals("cycle")&&first.getOrDefault("run","").isEmpty()&&!inputs.isEmpty()
                                &&Collections.disjoint(inputs,first.keySet())
                                &&CONDITION_VAR.matcher(guard).replaceAll("0").matches("[\\s0-9.()!<>=&|+\\-]+"))k.put("guarded",true);
                        if(t.equals("cycle")||t.equals("toggle"))for(String v:first.keySet())
                            if(v.startsWith("$")&&!inputs.contains(v)&&(t.equals("toggle")||first.get(v).contains(",")))
                                writers.computeIfAbsent(v,ignored->new ArrayList<>()).add(k);
                        out.add(k);}
                    String n=line.substring(1,line.length()-1).trim();section=n.length()>3&&lower(n).startsWith("key")&&n.length()<=256&&!n.matches(".*[\\\\\\[\\]].*")?n:null;first=new LinkedHashMap<>();binds=new ArrayList<>();back=false;continue;}
                if(section==null||line.startsWith(";"))continue;int eq=line.indexOf('=');if(eq<0)continue;String k=lower(line.substring(0,eq).trim()),v=line.substring(eq+1).trim();
                if(k.equals("key")){if(!v.isEmpty()&&v.length()<=64)binds.add(v);}else if(k.equals("back"))back=true;else first.putIfAbsent(k,k.equals("type")?lower(v):v);}
            for(Map.Entry<String,List<Map<String,Object>>> e:writers.entrySet()){
                int count=readers.getOrDefault(e.getKey(),0);
                if(count>0)for(Map<String,Object> key:e.getValue())key.put("controlsGuards",true);
            }
        }
        return out;}
    // XXMI keeps the previous cell when a shorter column runs out, including an explicit blank.
    private static String cycleCell(List<String> column,int i){return column.get(Math.min(i,column.size()-1)).trim();}
    private static List<Object> keyPresets(Map<String,String> first,boolean cycle){List<Object> out=new ArrayList<>();
        Map<String,List<String>> vars=new LinkedHashMap<>();for(Map.Entry<String,String> e:first.entrySet())if(e.getKey().startsWith("$")&&e.getKey().length()>1&&e.getKey().length()<=64)vars.put(e.getKey(),cycle?Arrays.asList(e.getValue().split(",",-1)):Collections.singletonList(e.getValue()));
        List<String> cond=cycle?Arrays.asList(first.getOrDefault("condition","").split(",",-1)):Collections.singletonList(first.getOrDefault("condition","")),
            run=cycle?Arrays.asList(first.getOrDefault("run","").split(",",-1)):Collections.singletonList(first.getOrDefault("run",""));
        int n=1;if(cycle){n=0;for(List<String> c:vars.values())n=Math.max(n,c.size());n=Math.max(n,Math.max(first.containsKey("condition")?cond.size():0,first.containsKey("run")?run.size():0));}
        for(int i=0;i<Math.min(n,64);i++){Map<String,Object> values=new LinkedHashMap<>();boolean special=false;
            for(Map.Entry<String,List<String>> e:vars.entrySet()){if(values.size()>=16)break;String cell=cycleCell(e.getValue(),i);if(cell.isEmpty())continue;
                if(cell.length()<=32&&cell.matches("-?\\d+(?:\\.\\d+)?"))values.put(e.getKey(),cell);else if(!cycle)special=true;}   // a cycle skips what does not read as a number, like sscanf
            // A single condition has one key-wide marker for existing guarded controls.
            if(((i==0||cond.size()>1)&&!cycleCell(cond,i).isEmpty())||!cycleCell(run,i).isEmpty())special=true;
            out.add(Json.of("values",values,"special",special));}
        return out;}
    /** The same source slot identifies a game's draw even when one frame has no transparent layer for it. */
    private static void animationSourceSlots(List<Object> frames,List<Object> firstParts){
        for(int part=0;part<firstParts.size();part++){
            Map<Map<String,Object>,Integer> slots=new LinkedHashMap<>();
            List<Object> rules=new ArrayList<>();
            for(Object raw:frames){
                Map<String,Object> current=Json.obj(Json.arr(Json.obj(raw,"动画帧").get("parts"),"部件",1,64).get(part),"部件");
                Object existing=current.get("sourceDraws");
                Map<Integer,Integer> remap=new HashMap<>();
                if(existing!=null)for(Object item:Json.arr(existing,"原始绘制",1,64)){
                    Map<String,Object> rule=new LinkedHashMap<>(Json.obj(item,"原始绘制规则"));
                    int previous=((Number)rule.remove("slot")).intValue();
                    Integer slot=slots.get(rule);
                    if(slot==null){
                        slot=slots.size();
                        check(slot<64,"动画合并后的原始绘制入口超过 64");
                        slots.put(rule,slot);
                        Map<String,Object> canonical=new LinkedHashMap<>(rule);
                        canonical.put("slot",slot);rules.add(canonical);
                    }
                    remap.put(previous,slot);
                }
                current.put("sourceDraws",rules);
                List<Object> draws=new ArrayList<>(Json.arr(current.get("draws"),"普通绘制",1,64));
                if(current.containsKey("transparency")){
                    draws.addAll(Json.arr(Json.obj(current.get("transparency"),"透明绘制").get("draws"),"透明绘制",0,1024));
                }
                for(Object item:draws){
                    Map<String,Object> draw=Json.obj(item,"绘制范围");
                    Object slot=draw.get("sourceSlot");
                    if(slot!=null){
                        Integer next=remap.get(((Number)slot).intValue());
                        check(next!=null,"动画绘制找不到原始入口");
                        draw.put("sourceSlot",next);
                    }
                }
            }
            boolean hasIndependent=rules.stream().anyMatch(raw->Boolean.TRUE.equals(Json.obj(raw,"原始绘制规则").get("texFxOnly")));
            if(hasIndependent)for(Object raw:frames){
                Map<String,Object> current=Json.obj(Json.arr(Json.obj(raw,"动画帧").get("parts"),"部件",1,64).get(part),"部件");
                current.putIfAbsent("transparency",Json.of("draws",Collections.emptyList()));
            }
        }
    }
    private static final class IncompleteAnimationEffects extends IllegalArgumentException {
        IncompleteAnimationEffects(String message){super(message);}
    }
    private static File convertAnimation(Ini ini,File src,List<Bones> bones,Map<String,String> mapping,File dest,int id,
                                         Options o,TextureDecoder decoder,StringBuilder log,Animation animation)throws Exception {
        long before=o.review==null?0:o.review.links;
        try{
            return convertAnimation(ini,src,bones,mapping,dest,id,o,decoder,log,animation,o.indexedVulkan);
        }catch(IncompleteAnimationEffects ex){
            if(o.review!=null)o.review.links=before;
            ini.transparencyMaterialFields.clear();
            ini.transparencyPasses.clear();
            ini.coreDraws=null;
            animation.stableWeights=true;
            log.append("TexFx 动画：").append(ex.getMessage()).append("，使用普通逐帧转换\n");
            return convertAnimation(ini,src,bones,mapping,dest,id,o,decoder,log,animation,false);
        }
    }
    private static File convertAnimation(Ini ini,File src,List<Bones> bones,Map<String,String> mapping,File dest,int id,Options o,
                                         TextureDecoder decoder,StringBuilder log,Animation animation,boolean tryEffects)throws Exception {
        dest=dest.getCanonicalFile();File parent=dest.getParentFile();check(parent.isDirectory()||parent.mkdirs(),"无法创建输出根目录");check(o.replace||!dest.exists(),"输出目录已存在："+dest);
        File tmp=Files.createTempDirectory(parent.toPath(),".model-convert-").toFile();
        if(animation.sequence.isEmpty())log.append("模型动画：").append(animation.values.size()).append(" 帧，按 Present 次数推进；计数周期 ").append(animation.period).append("，完整转换，不合并为款式网格\n");
        else log.append("模型动画：").append(animation.values.size()).append(" 帧，由逻辑核心预演 Present 程序得出（不是固定的取余循环）；无按键时的顺序 ").append(animation.sequence.size()).append(" 步，从第 ").append(animation.loop).append(" 步起循环；").append(animation.rehearsal).append("\n");
        try{
            List<Map<String,Integer>> frameVars=new ArrayList<>();for(int fi=0;fi<animation.values.size();fi++)frameVars.add(animation.vars(ini,fi));
            if(o.core!=null)coreDraws(ini,src,frameVars,mapping,o.core,log);
            CoreDraws effectsCore=o.transparencyCore!=null?o.transparencyCore:o.core;
            LayerReplay replay=tryEffects?replayTransparency(ini,src,frameVars,null,mapping,effectsCore,log):null;
            if(replay!=null&&replay.layout.drawn.stream().flatMap(List::stream)
                .anyMatch(draw->draw.bindings.containsKey("compat:texfx-component"))){
                if(o.core==null)coreDraws(ini,src,frameVars,mapping,effectsCore,log);
                if(ini.coreDraws==null)throw new IncompleteAnimationEffects("Component 的实际绘制无法重放");
            }
            boolean liveEffects=replay!=null;
            Build registry=new Build();Map<String,WeightOrder> weights=new HashMap<>();List<Object> frames=new ArrayList<>(),firstParts=null;String layout=null;
            try(BlobWriter blob=new BlobWriter(new File(tmp,"model.bin"))){
                for(int fi=0;fi<animation.values.size();fi++){int frame=animation.values.get(fi);Map<String,Integer> vars=frameVars.get(fi);memoryBudget(ini,src,bones,mapping,Collections.singletonList(vars),o.fallback,log);
                    Build b=new Build();b.materials.putAll(registry.materials);
                    b.resourceOnly=o.resourceOnly;b.indexedVulkan=o.resourceOnly&&o.indexedVulkan;
                    collect(ini,src,bones,mapping,vars,0,b,log,o.fallback);
                    if(liveEffects)packTransparency(ini,src,b,bones,mapping,o.fallback,replay,Collections.singletonList(replay.frames.get(fi)),resources(ini,src,vars),log);
                    check(!b.groups.isEmpty(),"动画帧没有有效模型绘制："+frame);
                    Variation one=new Variation(ini,new ArrayList<>(),new ArrayList<>());for(Group g:b.groups.values()){
                        fixUnweighted(g);
                        if(!g.vulkanOnly){
                            WeightOrder order=weights.get(g.name);
                            if(order==null)weights.put(g.name,new WeightOrder(g.vertices));
                            else if(!order.align(g))animation.stableWeights=false;
                            g.draws=drawTable(g,one,new int[]{0},1,new HashSet<>());
                        }
                        g.compact.clear();g.ranges.clear();
                    }
                    b.cache.clear();
                    List<Object> parts=emitParts(b,blob);StringBuilder key=new StringBuilder();for(Object raw:parts){Map<String,Object> p=Json.obj(raw,"part");key.append(p.get("name")).append('|').append(p.get("renderer")).append('|').append(p.get("vertices")).append('|').append(p.get("bones")).append(Json.obj(p.get("data"),"data").keySet());
                        for(Object dr:Json.arr(p.get("draws"),"draws",1,64)){Map<String,Object> d=Json.obj(dr,"draw");key.append('|').append(d.get("material")).append('#').append(d.get("slot"));}}
                    if(layout==null){layout=key.toString();firstParts=parts;for(Group g:b.groups.values())log.append("动画骨骼要求：").append(g.name).append(" / ").append(g.bones.name).append(g.bones.synthetic?"，无骨骼名映射，按索引绑定至少 ":"，骨骼库 ").append(g.bones.synthetic?g.vertices.requiredBones:g.bones.count).append(" 根；转换成功不代表已通过游戏骨骼匹配\n");}
                    else if(!layout.equals(key.toString())){
                        if(liveEffects)throw new IncompleteAnimationEffects("帧 "+frame+" 的部件布局无法统一");
                        check(false,"动画各帧的顶点数、骨骼或材质槽布局不同；两个播放实验暂不支持此布局：帧 "+frame);
                    }
                    registry.materials.putAll(b.materials);b.groups.clear();
                    Map<String,Object> frameData=Json.of("value",frame,"parts",parts);
                    if(liveEffects){
                        frameData.put("state",animation.frameState(fi));
                        frameData.put("texFxTextures",new ArrayList<>(replay.textures.get(fi)));
                    }
                    frames.add(frameData);
                    check(blob.size<=256L*1024*1024,"动画几何数据超过 256 MiB 预算");log.append("动画帧 ").append(frame).append("：写出完成，累计几何 ").append(blob.size/1024/1024).append(" MiB\n");
                }
                if(liveEffects)animationSourceSlots(frames,firstParts);
                log.append("动画权重固定排列：").append(animation.stableWeights?"所有帧一致；动态模式不改写权重":"存在实际权重变化；请使用缓存帧网格模式").append('\n');
                Resource face=faceTexture(ini,src,frameVars,log);List<Object> swaps=face==null?null:faceSwap(face,registry);
                weights.clear();
                TextureTables tables=emitTextures(registry,decoder,blob,liveEffects?shaderAssets(ini,src,log):Collections.emptyMap(),presentAssets(ini,src),log);
                List<Object> materials=tables.materials;
                Map<String,Object> shaderTextures=tables.shader,presentTextures=tables.present;
                String generation;synchronized(ModelConverter.class){generation=System.currentTimeMillis()+"-"+(++generationCounter);}
                Map<String,Object> animationInfo=animation.json(frames);
                Map<String,Object> manifest=Json.of("format","gibox-model","version",liveEffects?6:4,"name",dest.getName(),"generation",generation,"character",o.character(id),"flags",Json.of("originalMaterials",false,"diffuseOnly",false),"animation",animationInfo,"parts",firstParts,"materials",materials,"blob",Json.of("file","model.bin","size",blob.size,"crc32",blob.checksum()));
                manifest.put("gpuTextureVersion",GpuTextures.MODEL_VERSION);
                if(swaps!=null)manifest.put("textures",swaps);
                if(!shaderTextures.isEmpty())manifest.put("shaderTextures",shaderTextures);
                if(!presentTextures.isEmpty())manifest.put("presentTextures",presentTextures);
                Map<String,Object> logic=logic(ini,src,animation,mapping,tmp,log);
                if(liveEffects&&logic==null)throw new IncompleteAnimationEffects("缺少实时 INI 绘制记录");
                if(logic!=null)manifest.put("logic",logic);
                if(o.sourcePath!=null)manifest.put("source",Json.of("path",o.sourcePath,"signature",o.sourceSignature==null?"":o.sourceSignature));
                write(tmp,"conversion.log",text(log.toString()));write(tmp,"model.json",text(Json.write(manifest)));
            }
            finishConversion(o,tmp,dest,log);return dest;
        }finally{if(tmp.exists())remove(tmp);}
    }
    public static final class Options {
        /** Set by convert when the same model's checked, embedded source skeleton was reused. */
        public boolean reusedSkeleton=false;
        /** The logic core's rehearsal of a Present program the frame-loop pattern does not cover (NativeBridge.rehearse in
         *  the App); null: such programs are refused as before. */
        public Rehearsal rehearsal=null;
        public Options rehearsal(Rehearsal r){rehearsal=r;return this;}
        /** The 3DMigoto backend (NativeBridge.draws in the App): the logic core decides what every outfit and frame
         *  draws; null: the converter's own evaluation, as before. */
        public CoreDraws core=null;
        CoreDraws transparencyCore;
        Rehearsal transparencyRehearsal;
        public Options core(CoreDraws c){core=c;return this;}
        public String mapping="",fallback=null,sourcePath=null,sourceSignature=null;public File ini=null;
        /** The INI scheme to convert when the mod folder holds several model INIs. */
        public Options ini(File f){ini=f;return this;}public boolean variants=false;public boolean replace=false;public List<String> names=new ArrayList<>();
        public Options mapping(String m){mapping=m==null?"":m;return this;}public Options variants(boolean v){variants=v;return this;}public Options replace(boolean r){replace=r;return this;}
        /** Renderer for draws whose names match no renderer and share no IB hash with one that does (one-click import uses "Body"). */
        public Options fallback(String r){fallback=r;return this;}
        /** Where the mod was converted from (model.json "source"): its folder and ModLibrary.signature(). */
        public Options source(String path,String signature){sourcePath=path;sourceSignature=signature;return this;}
        /** Character name tokens (model.json "character.names") for a conversion without skeleton library; the runtime finds the character by its skeleton names
         *  (with an ID: the character's model name, so it is also found on the party and detail pages before it was on the field). */
        public Options names(List<String> n){names=new ArrayList<>(n);return this;}
        /** The outfit (prefab, Outfits) the model is for: model.json character.outfit, so the game shows it only there. */
        public String outfit;public Options outfit(String prefab){outfit=prefab;return this;}
        /** IB hash -> the game renderer it is on, for this character (DeviceHashes: this device's hash map): a part whose
         *  hash is here goes to that renderer whatever its name says; a manual mapping still wins. */
        public Map<String,String> deviceRenderers=new HashMap<>();
        public Map<String,List<String[]>> pcTextures=new HashMap<>();
        /** pc-hashes.json's texture hashes, for "this =" texture replacements (DeviceHashes.pcTextures). */
        public Options pcTextures(Map<String,List<String[]>> m){pcTextures=m==null?new HashMap<>():m;return this;}
        public Options deviceRenderers(Map<String,String> m){deviceRenderers=new HashMap<>();if(m!=null)for(Map.Entry<String,String> e:m.entrySet())deviceRenderers.put(lower(e.getKey()),e.getValue());return this;}
        public List<Object> sceneTargets=new ArrayList<>();boolean gpuScene=false,indexedVulkan=false,resourceOnly=false,allTextureInis=false,sharedIni=false;
        Map<String,Integer> auxiliarySlots=Collections.emptyMap();
        Map<String,List<String>> materialLayouts=Collections.emptyMap();
        Map<String,String[]> pcSkin=Collections.emptyMap();
        Map<String,Integer> pcMatrixViews=Collections.emptyMap();
        Map<String,Integer> deviceBones=Collections.emptyMap();
        BoneReview review;
        List<Object> lodTargets=Collections.emptyList();
        Set<String> packedHashes=new TreeSet<>(),packedInputs=new TreeSet<>();
        final Set<File> bundleMeshes=new HashSet<>();
        Map<String,Object> character(int id){Map<String,Object> c=Json.of("id",id,"names",new ArrayList<Object>(names));if(outfit!=null&&!outfit.isEmpty())c.put("outfit",outfit);
            if(resourceOnly){
                c.put("resourceOnly",true);
                if(!lodTargets.isEmpty())c.put("lodTargets",lodTargets);
            }
            if(Characters.isScene(id)){c.put("targets",sceneTargets);if(gpuScene)c.put("gpuScene",true);}return c;}
        /** Where a texture-only mod's read-only diagnostic goes (GIBox/texture-diag, TextureDiag); null: none. */
        File shaderLibraryRoot,managedShaderLibraryRoot;
        public File textureDiag=null;
        public Options textureDiag(File dir){textureDiag=dir;return this;}
        /** A texture-only mod is imported as one (TextureMod: texture.json, no mesh) instead of being refused. */
        public boolean textureMods=false;
        public Options textureMods(boolean on){textureMods=on;return this;}
    }
    /** A texture-only mod: its read-only diagnostic written for the game side (phase 1, nothing is replaced); the
     *  sentence that says so, for the refusal. Called only when the refusal is certain. */
    private static String textureDiag(File src,Ini ini,int id,File dest,Options o,StringBuilder log){if(o.textureDiag==null)return "";
        try{Map<String,Object> doc=TextureDiag.analyze(src,ini,id,dest.getName(),log);File f=TextureDiag.write(o.textureDiag,dest.getName(),doc);log.append("纯贴图诊断已写出：").append(f.getPath()).append('\n');
            return "。已写出只读诊断 "+TextureDiag.DIR+"/"+f.getName()+"：进游戏让该角色出场，日志里的 texture-diag-* 记录 INI 规则和游戏渲染器、子网格、材质槽的对应情况；这一阶段不改变画面";}
        catch(Exception e){log.append("纯贴图诊断未写出：").append(e.getMessage()).append('\n');return "（只读诊断未写出："+e.getMessage()+"）";}}
    private static int generationCounter=0;
    // A namespace merger often gates a whole mesh INI with one equality.
    // Use the enabling value only to pack that branch. The shared INI engine
    // owns the real value, including the case where no branch is selected.
    private static final Pattern QUALIFIED_SELECTOR=Pattern.compile(
        "^if\\s+(\\$\\\\[a-z0-9_.]+(?:\\\\[a-z0-9_.]+)+)\\s*==\\s*(-?\\d+)\\s*$");
    private static void geometrySelector(Ini ini){
        String selector=null;int value=0;
        for(Section section:ini.sections.values()){
            if(!lower(section.name).startsWith("textureoverride"))continue;
            int depth=0;Matcher guard=null;
            for(String line:section.lines){
                String low=lower(line);
                if(low.startsWith("if ")){
                    if(depth++==0)guard=QUALIFIED_SELECTOR.matcher(low);
                    continue;
                }
                if(low.equals("endif")){if(--depth<0)return;continue;}
                if(low.equals("else")||elseIfOffset(low)>0){
                    if(depth<=1)guard=null;
                    continue;
                }
                String[] pair=kv(line);if(pair==null)continue;
                String key=pair[0].replaceFirst("^(?:pre|post)\\s+","");
                if(!key.equals("ib")&&!key.matches("vb[0-9]+")&&!key.startsWith("draw")&&!key.equals("handling"))continue;
                if(depth==0||guard==null||!guard.matches())return;
                String name=guard.group(1);int selected=Integer.parseInt(guard.group(2));
                if(Math.abs((long)selected)>1000000||(selector!=null&&(!selector.equals(name)||value!=selected)))return;
                selector=name;value=selected;
            }
            if(depth!=0)return;
        }
        if(selector!=null){
            ini.geometrySelector=selector;ini.geometryValue=value;
            ini.vars.put(selector,value);
        }
    }

    // Files gated by different values of the same namespaced variable are
    // parts of one running program. Picking a single file would drop its peers.
    static boolean sharedGeometrySelector(List<File> meshes){
        if(meshes.size()<2)return false;
        String selector=null;
        Set<Integer> values=new HashSet<>();
        try{
            for(File file:meshes){
                Ini part=new Ini(file.getParentFile(),file);
                geometrySelector(part);
                if(part.geometrySelector==null||selector!=null&&!selector.equals(part.geometrySelector))return false;
                selector=part.geometrySelector;
                values.add(part.geometryValue);
            }
        }catch(Exception unavailable){return false;}
        return values.size()>1;
    }

    private static final int MAX_RUNTIME_ROWS=1024; // model::maxPartDraws
    static final int MAX_PROJECTION_LINES=65536;
    // Normally merge identical bindings at joins. For two independent
    // providers, keep each leaf until its corresponding input is known.
    private static Collection<Map<String,String>> geometryViews(boolean ordered){
        return ordered?new ArrayList<>():new LinkedHashSet<>();
    }
    private static final class GeometryBranch {
        final Collection<Map<String,String>> entry,exit;
        boolean otherwise;
        GeometryBranch(Collection<Map<String,String>> entry,boolean ordered){
            this.entry=entry;exit=geometryViews(ordered);
        }
    }
    // Follow local run calls in the packing view only. The original INI, scopes, and
    // pre/post execution stay with the runtime engine. Bound expansion even for an
    // acyclic graph of repeated calls to empty lists.
    private static boolean geometryLines(Map<String,Section> sections,Section section,List<String> out,Set<Section> stack,int[] remaining){
        if(stack.size()>=16||!stack.add(section))return false;
        int depth=0;
        Set<Integer> skip=Ini.unmatchedLines(section);
        for(int index=0;index<section.lines.size();index++){
            if(--remaining[0]<0)return false;
            if(skip.contains(index))continue;
            String line=section.lines.get(index);
            String low=lower(line);
            if(low.startsWith("if "))depth++;
            if(low.equals("endif")){
                if(depth==0)return false;
                depth--;
            }
            if(depth==0&&(low.equals("else")||elseIfOffset(low)>0))return false;
            String[] pair=kv(line);
            // Explicit pre commands are part of the normal packing pass. Never
            // fold a post command into a draw that precedes it.
            if(pair!=null&&pair[0].startsWith("pre ")){
                line=line.substring(4).trim();pair=kv(line);
            }
            if(pair!=null&&pair[0].equals("run")){
                String name=lower(pair[1]);
                Section target=sections.get(name);
                if(target!=null&&name.startsWith("commandlist")){
                    if(name.contains("\\")||!geometryLines(sections,target,out,stack,remaining))return false;
                    continue;
                }
            }
            out.add(line);
        }
        stack.remove(section);
        return depth==0;
    }
    // The live pack needs the union of possible source files per binding, not
    // the Cartesian product of all independent conditional assignments.
    static final class SlotSources {
        private static final class Branch {
            final Map<String,Set<String>> entry,exit=new HashMap<>();
            boolean otherwise,hasExit;
            Branch(Map<String,Set<String>> entry){this.entry=entry;}
        }
        final Deque<Branch> stack=new ArrayDeque<>();
        Map<String,Set<String>> state=new HashMap<>();
        void begin(){stack.push(new Branch(state));state=new HashMap<>(state);}
        private void merge(Branch branch){
            if(!branch.hasExit){
                branch.exit.putAll(state);branch.hasExit=true;return;
            }
            // On a path without a write the original view is still live.
            Set<String> keys=new HashSet<>(branch.exit.keySet());keys.addAll(state.keySet());
            for(String key:keys){
                Set<String> before=branch.exit.getOrDefault(key,Collections.singleton(key));
                Set<String> after=state.getOrDefault(key,Collections.singleton(key));
                if(before.equals(after))continue;
                Set<String> union=new LinkedHashSet<>(before);
                union.addAll(after);branch.exit.put(key,union);
            }
        }
        void alternative(boolean otherwise){
            Branch branch=stack.peek();merge(branch);branch.otherwise=otherwise;
            state=new HashMap<>(branch.entry);
        }
        void end(){
            Branch branch=stack.pop();merge(branch);
            if(!branch.otherwise){state=branch.entry;merge(branch);}
            state=branch.exit;
        }
        Set<String> bind(String key,String src,boolean unless){
            Set<String> refs=state.get(src);
            if(refs==null)refs=Collections.singleton(src);
            if(unless&&refs.contains("null")){
                Set<String> possible=new LinkedHashSet<>(refs);
                possible.remove("null");
                possible.addAll(state.getOrDefault(key,Collections.singleton(key)));
                refs=possible;
            }
            state.put(key,refs);
            return refs;
        }
    }
    static final Pattern FILTER_TEST=Pattern.compile("(\\$\\w+|ps-t[012])\\s*==\\s*([+]?\\d+(?:\\.\\d*)?)");
    private static int channelBit(String channel){
        switch(lower(channel)){
            case "diffuse":return 1;
            case "lightmap":return 2;
            case "normal":case "normalmap":return 4;
            default:return 0;
        }
    }
    static int textureChannels(Ini ini,String hash){
        int mask=0;
        List<String[]> hits=ini.pcTextures.get(hash);
        if(hits!=null)for(String[] hit:hits)mask|=channelBit(hit[2]);
        return mask;
    }
    // Only for the runtime's symmetric filter-table fallback. A filter labels
    // the original sampled image, never the replacement's filename.
    static Map<Float,Integer> filterChannels(Ini ini){
        Map<Float,Integer> tags=new HashMap<>();
        for(Map.Entry<String,Section> entry:ini.sections.entrySet()){
            if(!entry.getKey().startsWith("textureoverride"))continue;
            String hash=null,tag=null;
            for(String line:entry.getValue().lines){
                String[] a=kv(line);if(a==null)continue;
                if(a[0].equals("hash"))hash=lower(a[1]);
                if(a[0].equals("filter_index"))tag=a[1];
            }
            if(hash==null||tag==null)continue;
            float index;
            try{index=Float.parseFloat(tag);}catch(NumberFormatException ignored){continue;}
            if(!(index>0)||!Float.isFinite(index))continue;
            int mask=textureChannels(ini,hash);
            if(mask==0){
                // Legacy filter-only declarations with no recorded PC texture.
                for(String role:new String[]{"diffuse","lightmap","normalmap"})
                    if(entry.getKey().endsWith("tag"+role))mask=channelBit(role);
            }
            tags.merge(index,mask,(left,right)->left.equals(right)?left:0);
        }
        return tags;
    }
    // A packing view for models whose conditions read live slots. Only file-backed
    // geometry belongs here. logicData still loads the untouched files from disk.
    private static Map<String,Section> liveSlotGeometry(Ini ini,File src,StringBuilder log)throws Exception{
        Map<String,Resource> files=resources(ini,src,ini.vars);
        Map<Float,Integer> filters=filterChannels(ini);
        Map<String,Section> view=new LinkedHashMap<>(ini.sections);
        List<Evaluated> providers=new ArrayList<>();
        Set<String> indexed=new LinkedHashSet<>();
        int[] remaining={MAX_PROJECTION_LINES};
        for(Map.Entry<String,Section> entry:ini.sections.entrySet()){
            if(!entry.getKey().startsWith("textureoverride"))continue;
            Section section=entry.getValue(),packed=new Section(section.name);
            List<String> lines=new ArrayList<>();
            if(!geometryLines(ini.sections,section,lines,new HashSet<>(),remaining))return null;
            boolean draws=lines.stream().map(ModelConverter::kv).anyMatch(a->a!=null&&a[0].startsWith("drawindexed"));
            Set<String> assigned=new HashSet<>();
            Map<String,Integer> destinations=new LinkedHashMap<>();
            Map<String,String> sampled=new HashMap<>();
            SlotSources sources=new SlotSources();
            int materialMask=0;
            Deque<String> path=new ArrayDeque<>();
            for(String line:lines){
                String low=lower(line);
                if(low.startsWith("if ")){sources.begin();path.push(low.substring(3).trim());continue;}
                if(elseIfOffset(low)>0){
                    sources.alternative(false);path.pop();path.push(condition(low).trim());continue;
                }
                if(low.equals("else")){sources.alternative(true);path.push("!("+path.pop()+")");continue;}
                if(low.equals("endif")){sources.end();path.pop();continue;}
                String[] a=kv(line);if(a==null)continue;
                String k=a[0],v=bindingSource(a[1]);
                if(k.startsWith("pre "))k=k.substring(4).trim();
                if(k.startsWith("local $")&&v.matches("ps-t[012]"))sampled.put(k.substring(6).trim(),v);
                if(k.equals("hash")||k.startsWith("match_")||k.equals("handling")||k.equals("filter_index")||k.startsWith("drawindexed")){
                    packed.lines.add(line);
                }else if(k.equals("ib")||k.matches("vb[0-9]+")){
                    // Keep the same point-in-time reference semantics for buffers
                    // as for sampled images. A later update must not retarget a
                    // saved view. A join with several files needs the branch packer.
                    Set<String> refs=sources.bind(k,v,retainNull(a[1]));
                    if(refs.size()!=1)return null;
                    v=refs.iterator().next();
                    if(k.equals("ib")){
                        if(!files.containsKey(v)||!assigned.add(k))return null;
                        packed.lines.add(k+" = "+v);
                        continue;
                    }
                    if(!files.containsKey(v)){
                        ini.compatibility.add("["+section.name+"] "+a[1]+" 由运行时生成，未确认几何身份时保留原版绘制");
                        continue;
                    }
                    if(assigned.add(k))packed.lines.add(k+" = "+v);
                    else if(draws||path.isEmpty())return null;
                    else{
                        int kind=streamKind(files.get(v),k);
                        Evaluated provider=new Evaluated(ini,packed,ini.vars,files);
                        String initial=provider.bindings.get(streamKey(kind));
                        if(initial==null||!initial.equals(provider.bindings.get(k)))return null;
                        String id=providerId(provider.name,kind);
                        Map<String,String> choices=ini.providerChoices.computeIfAbsent(id,x->new LinkedHashMap<>());
                        if(choices.putIfAbsent(String.join(" && ",path),v)!=null)return null;
                    }
                }else if(k.startsWith("resource")||k.matches("(?:ps|vs)-t[0-9]+")){
                    Set<String> refs=sources.bind(k,v,retainNull(a[1]));
                    if(!k.matches("ps-t[012]"))continue;
                    Set<String> choices=new LinkedHashSet<>();
                    for(String ref:refs)if(files.containsKey(ref))choices.add(ref);
                    if(choices.isEmpty())continue;
                    int bit=1<<(k.charAt(4)-'0');
                    for(String choice:choices)destinations.merge(choice,bit,(previous,slot)->previous|slot);
                    materialMask|=bit;
                    if(!path.isEmpty()&&!filters.isEmpty()){
                        // A tag test may wrap a second condition choosing between
                        // two views of the same channel. Conflicting tags stay ambiguous.
                        for(String guard:path){
                            Matcher eq=FILTER_TEST.matcher(guard);
                            if(!eq.matches()||!k.equals(sampled.getOrDefault(eq.group(1),eq.group(1))))continue;
                            int channels=filters.getOrDefault(Float.parseFloat(eq.group(2)),0);
                            for(String choice:choices)ini.filterChannels.merge(choice,channels,(left,right)->left|right);
                        }
                    }
                }else if(k.equals("run")&&MATERIAL_CALLS.containsKey(v))return null;
            }
            int[] layout=materialSlots(materialMask,false,ini.auxiliaryDraws.getOrDefault(entry.getKey(),0),ini.materialLayouts.get(entry.getKey()));
            for(Map.Entry<String,Integer> destination:destinations.entrySet()){
                int roles=0;
                for(int i=0;i<3;i++)if(layout[i]>=0&&(destination.getValue()&(1<<layout[i]))!=0)roles|=1<<i;
                if(roles==0)return null;
                ini.liveTextures.merge(destination.getKey(),roles,(previous,next)->previous|next);
            }
            view.put(entry.getKey(),packed);
            if(draws){
                if(assigned.contains("ib"))indexed.add(entry.getKey());
                else for(String line:packed.lines){
                    String[] a=kv(line);
                    if(a!=null&&a[0].startsWith("drawindexed")&&!a[1].equalsIgnoreCase("auto"))return null;
                }
            }else if(assigned.stream().anyMatch(k->k.startsWith("vb")))providers.add(new Evaluated(ini,packed,ini.vars,files));
        }
        // A separate original-VB draw (only a new IB) must never inherit an
        // unrelated skin from another part of a mixed package.
        for(String key:indexed){
            Section s=view.get(key);
            Evaluated e=new Evaluated(ini,s,ini.vars,files);
            if(e.draws.isEmpty())continue;
            Draw d=e.draws.get(0);d.hash=e.hash;
            if(localStream(files,d.bindings,0)==null&&streamProviders(ini,d,0,providers,files).stream()
                .map(p->identity(resource(files,p.bindings.get(streamKey(0))))).distinct().count()>1){
                log.append("[").append(s.name).append("] 仅匹配到 IB，无法确认配套蒙皮输入，保留游戏绘制\n");
                s.lines.removeIf(l->{String[] a=kv(l);return a!=null&&(a[0].startsWith("draw")||a[0].equals("ib"));});
            }
        }
        return view;
    }
    // Local references are values, not links. Once their final read has
    // passed, the file identities already captured in VB/IB/SRV slots survive.
    // Keep public resources: a material CommandList can read them implicitly.
    private static boolean scratchView(String key){
        return shaderView(key)&&!key.matches("ps-t[0-3]");
    }
    private static boolean scratchReference(String key){
        return scratchView(key)||key.startsWith("resource")&&key.indexOf('\\')<0;
    }
    private static Collection<Map<String,String>> joinedViews(GeometryBranch branch,Map<String,Integer> lastRead,int line){
        Set<Map<String,String>> result=new LinkedHashSet<>();
        for(Map<String,String> state:branch.exit){
            Map<String,String> live=state;
            for(String key:state.keySet()){
                if(!scratchReference(key)||lastRead.getOrDefault(key,-1)>line)continue;
                if(live==state)live=new LinkedHashMap<>(state);
                live.remove(key);
            }
            result.add(live);
        }
        return result;
    }
    // GIMI checks the Position and Blend overrides in one skin pass. Compare
    // their control flow without evaluating it or enumerating variable values.
    // Only pure tests on declared globals and one VB destination qualify.
    private static List<String> providerGuards(Ini ini,List<String> lines){
        List<String> guards=new ArrayList<>();
        String slot=null;
        int depth=0,leaves=1;
        boolean joined=false,drawn=false;
        for(String line:lines){
            String low=lower(line);
            if(low.startsWith("if ")||elseIfOffset(low)>0){
                boolean start=low.startsWith("if ");
                // No sequential branch products. At most one subtree per arm
                // keeps the number of ordered exits linear in the INI size.
                if(drawn||start&&joined||++leaves>MAX_RUNTIME_ROWS)return null;
                if(start)depth++;
                Expr test;
                try{test=ini.formula(condition(low));}
                catch(IllegalArgumentException unsupported){return null;}
                for(String input:test.inputs)if(!ini.numbers.containsKey(input))return null;
                String key=ConversionIO.expressionSelector(test.code);
                if(key==null)return null;
                guards.add((start?"if ":"elif ")+key);
                joined=false;
            }else if(low.equals("else")||low.equals("endif")){
                joined=low.equals("endif");
                if(joined)depth--;
                guards.add(low);
            }else{
                String[] pair=kv(low);
                if(pair==null)return null;
                if(pair[0].matches("vb[0-9]+")){
                    if(drawn||slot!=null&&!slot.equals(pair[0])||!bindingSource(pair[1]).startsWith("resource"))return null;
                    slot=pair[0];
                }else if(pair[0].equals("draw")){
                    if(drawn||depth!=0||!pair[1].matches("[0-9]+\\s*,\\s*0"))return null;
                    drawn=true;
                }else if(!pair[0].matches("hash|handling|match_priority|filter_index"))return null;
            }
        }
        return guards.isEmpty()||depth!=0?null:guards;
    }
    private static boolean pairedProvider(Ini ini,Section section,String hash,List<String> lines,
            Set<String> slots,Collection<Map<String,String>> exits,Map<String,Resource> assets,Section projection,
            Map<String,Map<String,String>> providers,Map<String,String> paired){
        if(!hash.matches("[0-9a-f]{8}")||paired.containsValue(hash))return false;
        boolean drawn=false;
        for(String line:lines){
            String low=lower(line);
            // An inherited register cannot be reconstructed from one trigger.
            // Explicit references to an already written slot are validated by
            // snapshotSource before the provider exits are collected.
            if(low.startsWith("if ")||elseIfOffset(low)>0){
                if(low.matches(".*\\b(?:this|vb[0-9]+)\\b.*"))return false;
                continue;
            }
            if(low.equals("else")||low.equals("endif"))continue;
            String[] pair=kv(line);if(pair==null)return false;
            String key=pair[0];
            if(key.equals("draw")){
                if(drawn)return false;
                drawn=true;
            }else if(slots.contains(key)||scratchReference(key)){
                if(drawn)return false;
            }else if(!key.matches("hash|handling|match_priority|filter_index"))return false;
        }
        Map<String,String> initial=new Evaluated(ini,section,ini.vars,assets).bindings;
        String[] at=new String[2];
        for(String slot:slots){
            if(!slot.matches("vb(?:[0-9]|[12][0-9]|3[01])"))return false;
            Resource asset=assets.get(initial.get(slot));
            if(asset==null)return false;
            int kind=streamKind(asset,slot);
            if(kind<0||kind>1||at[kind]!=null)return false;
            at[kind]=slot;
        }
        String first=initial.get(at[0]),second=initial.get(at[1]);
        Set<List<String>> tuples=new LinkedHashSet<>();
        for(Map<String,String> state:exits){
            String a=state.get(at[0]),b=state.get(at[1]);
            if(unbound(a)||unbound(b)||!assets.containsKey(a)||!assets.containsKey(b)||
               streamKind(assets.get(a),at[0])!=0||streamKind(assets.get(b),at[1])!=1)return false;
            tuples.add(Arrays.asList(a,b));
        }
        if(!tuples.remove(Arrays.asList(first,second)))return false;
        for(int kind=0;kind<2;kind++){
            String id=providerId(section.name.substring(15),kind);
            Map<String,String> choices=new LinkedHashMap<>();
            int index=0;
            for(List<String> tuple:tuples)choices.put(Integer.toString(index++),tuple.get(kind));
            providers.put(id,choices);paired.put(id,hash);
        }
        projection.lines.add(at[0]+" = "+first);
        projection.lines.add(at[1]+" = "+second);
        return true;
    }
    /** Collect explicit draw snapshots along branches without evaluating their conditions. */
    static Map<String,Section> runtimeGeometrySections(Ini ini,File src)throws Exception{
        Map<String,Section> projected=new LinkedHashMap<>(ini.sections);
        Map<String,String> unboundAuto=new HashMap<>();
        Set<String> explicitGeometry=new HashSet<>(),inheritedAuto=new HashSet<>();
        Map<String,Resource> assets=null;
        boolean conditionalGeometry=false;
        Map<String,Map<String,String>> providerViews=new LinkedHashMap<>();
        Map<String,String> paired=new HashMap<>();
        Set<String> triggerHashes=new HashSet<>(),duplicates=new HashSet<>();
        Map<String,List<String>> guards=new HashMap<>();
        Map<String,String> guardHashes=new HashMap<>();
        int[] remaining={MAX_PROJECTION_LINES};
        for(Map.Entry<String,Section> entry:ini.sections.entrySet()){
            String name=entry.getKey();Section section=entry.getValue();
            if(name.startsWith("resource")){
                if(section.lines.stream().map(ModelConverter::lower).anyMatch(l->l.startsWith("if ")))return null;
                continue;
            }
            if(!name.startsWith("textureoverride"))continue;
            List<String> lines=new ArrayList<>();
            if(!geometryLines(ini.sections,section,lines,new HashSet<>(),remaining))return null;
            List<String[]> commands=new ArrayList<>();
            for(String line:lines){String[] pair=kv(line);if(pair!=null)commands.add(pair);}
            for(String[] field:commands)if(field[0].equals("hash")&&!triggerHashes.add(lower(field[1])))duplicates.add(lower(field[1]));
            boolean indexed=commands.stream().anyMatch(pair->pair[0].equals("ib")||pair[0].contains("drawindexed"));
            // A single override may bind both skin streams unconditionally.
            // It must pass the same layout and trigger checks even when only
            // the UV provider (or no provider) changes between draws.
            long outputs=indexed?0:commands.stream().map(a->a[0])
                .filter(key->key.matches("vb[0-9]+")).distinct().limit(3).count();
            if(!indexed&&outputs==0)continue;
            boolean provider=outputs==2||outputs!=0&&lines.stream().anyMatch(l->lower(l).startsWith("if "));
            boolean explicitDraw=commands.stream().anyMatch(pair->indexedCommand(pair[0]));
            String hash=commands.stream().filter(pair->pair[0].equals("hash")).findFirst().map(pair->lower(pair[1])).orElse("");
            if(explicitDraw&&!hash.isEmpty()){
                if(commands.stream().anyMatch(pair->pair[0].equals("ib")))explicitGeometry.add(hash);
                else if(commands.stream().anyMatch(pair->indexedCommand(pair[0])&&pair[1].equalsIgnoreCase("auto"))){
                    // Only a simple, unconditional hash-wide caller can borrow child bindings.
                    if(lines.size()!=commands.size()||commands.stream().anyMatch(pair->
                        !indexedCommand(pair[0])&&!pair[0].matches("hash|match_priority|handling|filter_index")))return null;
                    if(unboundAuto.put(hash,section.name.substring(15))!=null)return null;
                }
            }
            // GIMI often issues auto from a hash-wide override after the child
            // selected its IB. Only the packing view needs an explicit draw here.
            if(!explicitDraw&&!hash.isEmpty()&&commands.stream().anyMatch(pair->pair[0].equals("ib"))
                &&commands.stream().anyMatch(pair->pair[0].equals("match_first_index"))){
                inheritedAuto.add(section.name.substring(15));
                explicitDraw=true;
                lines.add("drawindexed = auto");
            }
            Section projection=new Section(section.name);
            Deque<GeometryBranch> branches=new ArrayDeque<>();
            List<String> selector=provider&&hash.matches("[0-9a-f]{8}")?providerGuards(ini,lines):null;
            Collection<Map<String,String>> bindings=Collections.singleton(Collections.emptyMap());
            Map<String,String> emitted=new LinkedHashMap<>();
            Map<String,Integer> vertexKinds=new HashMap<>();
            Map<String,Integer> lastRead=new HashMap<>();
            for(int i=0;i<lines.size();i++){
                String[] pair=kv(lines.get(i));
                if(pair!=null){
                    String source=bindingSource(pair[1]);
                    if(scratchReference(source))lastRead.put(source,i);
                }
            }
            for(int i=0;i<lines.size();i++){
                String line=lines.get(i),low=lower(line);
                if(low.startsWith("if ")){branches.push(new GeometryBranch(bindings,selector!=null));continue;}
                if(low.equals("endif")){
                    GeometryBranch branch=branches.poll();if(branch==null)return null;
                    branch.exit.addAll(bindings);if(!branch.otherwise)branch.exit.addAll(branch.entry);
                    bindings=selector!=null?branch.exit:joinedViews(branch,lastRead,i);
                    if(bindings.size()>MAX_RUNTIME_ROWS)return null;
                    continue;
                }
                if(low.equals("else")||elseIfOffset(low)>0){
                    GeometryBranch branch=branches.peek();if(branch==null||branch.otherwise)return null;
                    branch.otherwise=low.equals("else");branch.exit.addAll(bindings);
                    if(branch.exit.size()>MAX_RUNTIME_ROWS)return null;
                    bindings=branch.entry;continue;
                }
                String[] pair=kv(line);if(pair==null)return null;
                String command=pair[0];
                boolean conditional=!branches.isEmpty();
                boolean draw=indexedCommand(command);
                if(draw||command.equals("run")){
                    if(draw){
                        if(command.equals("drawindexed")&&pair[1].equals("0"))continue;
                        if(!fixedIndexRange(ini,command,pair[1]))return null;
                    }else{
                        String target=lower(pair[1]);
                        if(ini.sections.containsKey(target))return null;
                        Map<String,String> call=MATERIAL_CALLS.get(target);
                        if(call!=null){
                            // Capture by value at the call, independently for every
                            // incoming branch. SetTextures consumes its public refs.
                            Set<Map<String,String>> next=new LinkedHashSet<>();
                            for(Map<String,String> state:bindings){
                                Map<String,String> snapshot=new LinkedHashMap<>(state);
                                applyMaterial(snapshot,call);
                                next.add(snapshot);
                            }
                            bindings=next;
                            continue;
                        }
                        if(conditional||bindings.size()!=1||!texFxTransparency(target))return null;
                    }
                    for(Map<String,String> state:bindings){
                        if(draw&&state.containsKey("ib")&&unbound(state.get("ib")))continue;
                        if(!state.keySet().containsAll(emitted.keySet()))return null;
                        for(Map.Entry<String,String> bind:state.entrySet()){
                            String slot=bind.getKey(),value=bind.getValue();
                            // The file bound at the draw is authoritative. Local
                            // aliases and temporary views are resolved before packing.
                            if(scratchReference(slot)||MATERIAL_FIELDS.contains(slot)||slot.startsWith("resource"))continue;
                            if(value.equals(emitted.get(slot)))continue;
                            if(slot.startsWith("vb")||slot.equals("ib")){
                                if(assets==null)assets=resources(ini,src,ini.vars);
                                Resource file=assets.get(value);
                                if(file==null)return null;
                                if(!slot.equals("ib")){
                                    int kind=streamKind(file,slot);
                                    if(kind<0||kind>2||vertexKinds.getOrDefault(slot,kind)!=kind)return null;
                                    vertexKinds.put(slot,kind);
                                }
                            }
                            projection.lines.add(slot+" = "+value);
                            emitted.put(slot,value);
                        }
                        if(draw){
                            if(projection.materialSnapshots==null)projection.materialSnapshots=new ArrayList<>();
                            Map<String,String> snapshot=new LinkedHashMap<>();
                            for(String key:MATERIAL_FIELDS)if(state.containsKey(key))snapshot.put(key,state.get(key));
                            projection.materialSnapshots.add(snapshot);
                        }
                        projection.lines.add(line);
                        if(projection.lines.size()>MAX_PROJECTION_LINES)return null;
                    }
                    conditionalGeometry|=conditional;
                    continue;
                }else if((provider&&(command.startsWith("resource")||command.matches("vb[0-9]+")))||
                         explicitDraw&&(command.equals("ib")||command.startsWith("resource")||shaderView(command)||command.matches("vb[0-9]+"))){
                    // The runtime owns auxiliary shader views. Only retain a
                    // snapshot when another command reads the slot later.
                    if(scratchView(command)&&lastRead.getOrDefault(command,-1)<=i)continue;
                    String source=bindingSource(pair[1]);
                    if(!shaderView(source)&&!source.matches("resource[^\\s]+|null|vb[0-9]+|ib"))return null;
                    conditionalGeometry|=conditional;
                    Collection<Map<String,String>> next=geometryViews(selector!=null);
                    for(Map<String,String> state:bindings){
                        Map<String,String> updated=new LinkedHashMap<>(state);
                        String resolved=snapshotSource(state,pair[1]);
                        if(resolved==null)return null;
                        if(!unbound(resolved)||!retainNull(pair[1]))updated.put(command,resolved);
                        next.add(updated);
                    }
                    bindings=next;
                    continue;
                }else if(command.startsWith("draw")&&(!command.equals("draw")||indexed||conditional)
                         ||command.startsWith("pre ")||command.startsWith("post ")||
                         (conditional&&(binding(command)||command.startsWith("resource")||command.equals("hash")||command.startsWith("match_"))))return null;
                projection.lines.add(line);
            }
            if(!branches.isEmpty())return null;
            if(provider){
                // Every exit must identify the file-backed input(s).
                if(assets==null)assets=resources(ini,src,ini.vars);
                Set<String> slots=new LinkedHashSet<>();
                for(Map<String,String> state:bindings)for(String key:state.keySet())if(key.matches("vb[0-9]+"))slots.add(key);
                if(slots.size()==2){
                    if(!pairedProvider(ini,section,hash,lines,slots,bindings,assets,projection,providerViews,paired))return null;
                    projected.put(name,projection);
                    continue;
                }
                if(slots.size()!=1)return null;
                String slot=slots.iterator().next();
                Set<String> files=new LinkedHashSet<>();
                int kind=-1;
                for(Map<String,String> state:bindings){
                    String file=state.get(slot);
                    if(unbound(file)||!assets.containsKey(file))return null;
                    int next=streamKind(assets.get(file),slot);
                    if(next<0||next>2||kind>=0&&kind!=next)return null;
                    kind=next;files.add(file);
                }
                String first=new Evaluated(ini,section,ini.vars,assets).bindings.get(slot);
                if(unbound(first)||!files.contains(lower(first)))return null;
                first=lower(first);
                String id=providerId(section.name.substring(15),kind);
                projection.lines.add(slot+" = "+first);
                Map<String,String> choices=new LinkedHashMap<>();
                if(selector!=null&&kind<2&&files.size()>1){
                    guards.put(id,selector);guardHashes.put(id,hash);
                    for(Map<String,String> leaf:bindings)choices.put(Integer.toString(choices.size()),leaf.get(slot));
                }else{
                    files.remove(first);
                    for(String file:files)choices.put(file,file);
                }
                Map<String,String> prior=providerViews.putIfAbsent(id,choices);
                if(prior!=null&&!prior.equals(choices))return null;
            }
            projected.put(name,projection);
        }
        if((!conditionalGeometry&&paired.isEmpty())||!Collections.disjoint(unboundAuto.keySet(),explicitGeometry)||
            !Collections.disjoint(duplicates,paired.values()))return null;
        if(!inheritedAuto.isEmpty()){
            List<LogicSection> sections=logicSections(ini,new StringBuilder());
            if(sections==null)return null;
            Map<String,LogicSection> byName=new HashMap<>();
            for(LogicSection section:sections)byName.put(section.name,section);
            for(String child:inheritedAuto){
                LogicSection part=byName.get(child),caller=byName.get(unboundAuto.get(part.hash));
                if(caller==null||part.priority>caller.priority||
                    part.priority==caller.priority&&part.name.compareTo(caller.name)>=0)return null;
            }
        }
        if(!providerViews.isEmpty()){
            // Keep the dedicated frame cache and per-frame matrix views of
            // recognised Present loops. Other programs can still use live slots.
            try{if(Animation.parse(ini)!=null)return null;}
            catch(IllegalArgumentException ignored){/* not a fixed-frame loop */}
            guards.keySet().removeIf(id->duplicates.contains(guardHashes.get(id)));
            ini.providerGuards.putAll(guards);
            ini.pairedTriggers.putAll(paired);
            ini.providerChoices.putAll(providerViews);ini.independentProviders=true;
            // Keep the complete rows for shaders/layers which address a packed
            // vertex ID themselves. Ordinary indexed consumers can rebase VB1.
            boolean uv=false;
            for(Map<String,String> choices:providerViews.values()){
                if(!choices.isEmpty()&&texcoordStride(assets.get(choices.values().iterator().next()).stride)){uv=true;break;}
            }
            ini.splitAttributes=uv&&ini.rigidHashes.isEmpty()&&!usesCompute(ini)&&!callsShader(ini)&&ini.external.isEmpty()&&
                ini.sections.values().stream().flatMap(section->section.lines.stream()).map(ModelConverter::kv)
                    .noneMatch(a->a!=null&&a[0].endsWith("run")&&(texFxComponent(a[1])||texFxTransparency(a[1])));
        }
        return projected;
    }
    private static void collectRuntimeDraws(Ini ini, Map<String,Section> projected,File src,List<Bones> bones,
                                            Map<String,String> mapping,Build build,int combo,String fallback,StringBuilder log)throws Exception{
        Map<String,Section> original=new LinkedHashMap<>(ini.sections);
        try{
            ini.sections.clear();ini.sections.putAll(projected);ini.packingAlternates=true;
            memoryBudget(ini,src,bones,mapping,Collections.singletonList(ini.vars),fallback,log);
            collect(ini,src,bones,mapping,ini.vars,combo,build,log,fallback);
        }finally{ini.packingAlternates=false;ini.sections.clear();ini.sections.putAll(original);}
        for(Group group:build.groups.values()){
            ComboRows rows=group.combos.get(combo);
            check(rows!=null&&group.combos.containsKey(0),"运行时几何缺少初始部件");
            Map<String,Object> unique=new LinkedHashMap<>();
            for(int i=0;i<rows.subs.size();i++){
                int[] range=rows.subs.get(i);String[] fields=rows.rows.get(i);
                check(!fields[2].isEmpty(),"运行时几何缺少原始 INI 绘制入口");
                Map<String,Object> row=Json.of("start",range[0],"count",range[1],"material",fields[0],
                    "slot",Integer.parseInt(fields[1]),"sourceSlot",Integer.parseInt(fields[2]));
                unique.putIfAbsent(packedRowKey(row),row);
            }
            check(!unique.isEmpty()&&unique.size()<=MAX_RUNTIME_ROWS,"运行时几何绘制段数量超限");
            // The union is indexed by live draws, never submitted as a single variant.
            rows.runtimeCatalog=true;
            group.runtimeDraws=new ArrayList<>(unique.values());ini.runtimeDraws.addAll(rows.authored);
            check(!ini.splitAttributes||!group.bones.rigid,"静态几何保留完整的顶点视图");
            group.splitAttributes=ini.splitAttributes;
        }
        check(!ini.runtimeDraws.isEmpty(),"运行时几何没有可打包的源索引范围");
    }
    /** Converts one PC mod into one GIBox model folder. Variant combinations share the vertices; each has its own draws. */
    public static File convert(File src,File boneDir,File dest,int id,Options o,TextureDecoder decoder,StringBuilder log)throws Exception {
        ConversionProgress.at("正在解析 INI",15);
        synchronized(insideCache){insideCache.clear();}
        // Resolve the MOD root and the selected INI in the same path space before computing resource-relative paths.
        src=src.getCanonicalFile();
        File chosen=o.ini==null?null:new File(src,checkedRelative(src,o.ini.getCanonicalFile(),o.ini.getPath()));
        Ini ini=new Ini(src,chosen,o.pcSkin);ini.bundleMeshes=o.bundleMeshes;ini.resourceOnly=o.resourceOnly;ini.runtimeTextureOverrides=o.resourceOnly&&o.indexedVulkan&&o.sharedIni&&ModConfig.standaloneTextures(ini);ini.pcSkin=o.pcSkin;ini.pcMatrixViews=o.pcMatrixViews;ini.review=o.review;ini.deviceBones=o.deviceBones;ini.pcTextures=o.pcTextures;ini.shaderLibraryRoot=o.shaderLibraryRoot;
        ini.managedShaderLibraryRoot=o.managedShaderLibraryRoot;List<Bones> bones;
        // A mod that converts (or fails for another reason) leaves no texture-only diagnostic of an earlier import behind.
        if(o.textureDiag!=null&&(!textureOnly(ini)||o.textureMods))TextureDiag.remove(o.textureDiag,dest.getName());
        if(o.textureMods&&(textureOnly(ini)||independentGeometry(ini)||standaloneShader(ini)))return TextureMod.install(src,ini,id,dest,o,decoder,log);
        check(!Characters.isScene(id)||!o.sceneTargets.isEmpty()||o.gpuScene,"场景网格 MOD 需要先按 hash 匹配目标和内置骨骼");
        log.append("模型主 INI：").append(ini.file.getName()).append('\n');
        if(!o.resourceOnly)for(File sibling:ModConfig.allInis(src))if(!sibling.getCanonicalFile().equals(ini.file.getCanonicalFile()))log.append("未导入辅助 INI：").append(src.toPath().relativize(sibling.toPath())).append("（帮助、菜单或独立贴图配置；不包含在本次模型转换中）\n");
        if(o.variants)for(Map.Entry<String,TreeSet<Integer>> e:ini.excludedChoices.entrySet())
            log.append("款式 ").append(e.getKey()).append(" 按按键列出的值和初始值取 ").append(ini.choices.get(e.getKey())).append("；仅在条件中出现的值不作为可选款式：").append(e.getValue()).append('\n');
        check(o.names.size()<=16,"角色名过多");for(String n:o.names)check(n.matches("[a-z0-9]{3,40}"),"角色名格式："+n);
        ConversionProgress.at("正在匹配骨骼和资源哈希",22);
        o.reusedSkeleton=false;List<Bones> saved=null;if(boneDir==null&&o.replace&&!o.gpuScene&&!o.resourceOnly)try{saved=previousBones(dest,id,o.outfit);}catch(Exception ex){log.append("未复用已有骨骼记录：").append(ex.getMessage()).append('\n');}
        if(o.resourceOnly){bones=Collections.emptyList();}
        else if(saved!=null){bones=saved;o.reusedSkeleton=true;log.append("骨骼复用：独立骨骼库不可用，保留本 MOD 已有转换中的完整骨骼和目标网格记录\n");}
        else if(boneDir==null){check(o.gpuScene||(id==0&&!o.names.isEmpty())||(id>=10000000&&id<=10001999),"没有骨骼目录时需要角色 ID 或角色名");bones=new ArrayList<>();for(String r:DEFAULT_RENDERERS)bones.add(new Bones(r));if(o.fallback==null)o.fallback="Body";}
        else{check(Characters.isScene(id)||(id>=10000000&&id<=10001999),"角色 ID 越界");bones=bones(boneDir,id);}Map<String,String> map=new LinkedHashMap<>();
        if(!o.mapping.trim().isEmpty())for(String row:o.mapping.split(";")){String[] a=row.trim().split("=",-1);check(a.length==2&&!a[0].trim().isEmpty()&&!a[1].trim().isEmpty(),"映射格式：部件=渲染器;部件=skip");check(map.put(lower(a[0].trim()),a[1].trim())==null,"重复映射");}
        indexMaterialLayouts(ini,o);
        if(o.resourceOnly&&o.indexedVulkan)geometrySelector(ini);
        deviceParts(ini,bones,map,o,log);
        if(ini.localConditions&&o.resourceOnly&&o.indexedVulkan&&o.variants&&!o.gpuScene){
            Map<String,Section> view=liveSlotGeometry(ini,src,log);
            if(view!=null){
                ini.sections.clear();ini.sections.putAll(view);
                return convertGeometry(ini,src,dest,id,o,decoder,log,bones,map,view);
            }
            ini.liveTextures.clear();ini.filterChannels.clear();ini.providerChoices.clear();
        }
        Map<String,Section> projected=null;
        if(o.indexedVulkan&&o.variants&&!o.gpuScene)try{projected=runtimeGeometrySections(ini,src);}
        catch(IllegalArgumentException ex){log.append("运行时几何保留原有转换方式：").append(ex.getMessage()).append('\n');}
        if(projected!=null){
            long before=o.review==null?0:o.review.links;
            try{return convertGeometry(ini,src,dest,id,o,decoder,log,bones,map,projected);}
            catch(IllegalArgumentException ex){
                if(o.review!=null)o.review.links=before;
                ini.runtimeDraws.clear();ini.coreDraws=null;ini.providerChoices.clear();ini.pairedTriggers.clear();ini.providerGuards.clear();ini.independentProviders=false;ini.splitAttributes=false;
                log.append("运行时几何保留原有转换方式：").append(ex.getMessage()).append('\n');}
        }
        return convertGeometry(ini,src,dest,id,o,decoder,log,bones,map,null);
    }
    private static File convertGeometry(Ini ini,File src,File dest,int id,Options o,TextureDecoder decoder,StringBuilder log,
                                        List<Bones> bones,Map<String,String> map,Map<String,Section> projected)throws Exception{
        boolean componentReplay=o.indexedVulkan&&o.core==null&&o.transparencyCore!=null&&usesTexFxComponent(ini,src);
        Rehearsal rehearsal=o.rehearsal;
        if(rehearsal==null&&componentReplay){rehearsal=o.transparencyRehearsal;}
        Animation animation=null;String driven=null;
        if(projected==null&&ini.geometrySelector==null)try{animation=Animation.parse(ini,src,rehearsal);}catch(Driven d){driven=d.getMessage();}
        if(animation!=null){check(!o.gpuScene,"场景逐帧网格仍需要内置目标");return convertAnimation(ini,src,bones,map,dest,id,o,decoder,log,animation);}
        // Variants: every assignment of the variables that an if of a drawing section reads (not the ones only key or
        // Present sections use), one signature each; the distinct signatures are built, and each draw keeps the values of
        // the variables it depends on.
        ConversionProgress.at("正在分析款式条件",28);
        List<String> condVars=o.variants&&projected==null?conditionVars(ini):new ArrayList<>();
        List<List<String>> named=new ArrayList<>();for(List<Integer> gr:groupVars(ini,condVars)){List<String> n=new ArrayList<>();for(int v:gr)n.add(condVars.get(v));named.add(n);}
        Map<Map<String,Integer>,String> sigCache=new HashMap<>();final Map<String,String> fmap=map;final List<Bones> fbones=bones;
        Map<String,Map<Integer,Integer>> aliases=equivalentChoices(ini,condVars);
        Sig sigOf0=a->{
            Map<String,Integer> key=a;
            for(Map.Entry<String,Map<Integer,Integer>> rule:aliases.entrySet()){
                Integer other=rule.getValue().get(a.get(rule.getKey()));
                if(other==null)continue;
                if(key==a)key=new LinkedHashMap<>(a);
                key.put(rule.getKey(),other);
            }
            String x=sigCache.get(key);
            if(x==null){
                x=signature(ini,src,fbones,fmap,a,o.fallback);
                sigCache.put(key==a?new LinkedHashMap<>(a):key,x);
            }
            return x;
        };
        Variation var;String[] sig;Random rnd=new Random(1);
        // Groups that turn out to affect each other (two of them changed together draw something else than each changed
        // alone predicts) are merged and checked again, including the size of the merged group.
        while(true){
            List<String> names=new ArrayList<>();List<List<Integer>> groups=new ArrayList<>();
            long runs=1;
            for(List<String> gr:named){
                long count=1;
                for(String v:gr)count=multiplyChoices(count,ini.choices.get(v).size());
                runs+=count-1;
                List<Integer> idx=new ArrayList<>();for(String v:gr){idx.add(names.size());names.add(v);}groups.add(idx);}
            styleCount(ini,runs);
            // Every retained run needs a variable map, signature and lookup entries.
            check(runs<=Runtime.getRuntime().maxMemory()/(128L+32L*ini.vars.size()),"当前可用内存不足以展开 "+runs+" 种款式组合");
            var=new Variation(ini,names,groups);sig=new String[var.runs.size()];for(int i=0;i<sig.length;i++)sig[i]=sigOf0.of(var.runs.get(i));
            if(groups.size()<2)break;
            int[] bad=null;int pairs=0;
            for(int a=0;a<groups.size()&&bad==null&&pairs<300;a++)for(int b=a+1;b<groups.size()&&bad==null&&pairs<300;b++,pairs++)
                {// small pairs: every combination; larger ones: 8 samples
                 int na=var.size(a),nb=var.size(b);boolean all=(long)na*nb<=16;
                 for(int t=0;t<(all?na*nb:8)&&bad==null;t++){Map<Integer,Integer> set=new LinkedHashMap<>();set.put(a,all?t/nb:rnd.nextInt(na));set.put(b,all?t%nb:rnd.nextInt(nb));if(!consistent(ini,var,sig,set,sigOf0))bad=new int[]{a,b};}}
            if(bad!=null){List<String> merged=new ArrayList<>(named.get(bad[0]));merged.addAll(named.get(bad[1]));named.remove(bad[1]);named.set(bad[0],merged);continue;}
            boolean ok=true;for(int t=0;t<16&&ok;t++){Map<Integer,Integer> set=new LinkedHashMap<>();for(int g=0;g<groups.size();g++)if(rnd.nextBoolean())set.put(g,rnd.nextInt(var.size(g)));ok=consistent(ini,var,sig,set,sigOf0);}
            if(!ok){log.append("款式变量之间相互影响（同时修改多组时的绘制结果与分别修改时不一致），无法分组处理，仅转换默认款式\n");named.clear();continue;}
            break;}
        List<Map<String,Integer>> kept=new ArrayList<>();Map<String,Integer> sigIndex=new LinkedHashMap<>();int[] sigOf=new int[var.runs.size()];
        for(int i=0;i<var.runs.size();i++){Integer c=sigIndex.get(sig[i]);if(c==null){c=kept.size();sigIndex.put(sig[i],c);kept.add(var.runs.get(i));}sigOf[i]=c;}
        dest=dest.getCanonicalFile();File parent=dest.getParentFile();check(parent.isDirectory()||parent.mkdirs(),"无法创建输出根目录");check(o.replace||!dest.exists(),"输出目录已存在："+dest);
        check(!dest.getName().isEmpty()&&dest.getName().getBytes(StandardCharsets.UTF_8).length<=255,"模型名过长："+dest.getName());
        File tmp=Files.createTempDirectory(parent.toPath(),".model-convert-").toFile();
        try{
            if(projected==null&&ini.geometrySelector==null){
                if(o.core!=null)coreDraws(ini,src,kept,map,o.core,log);
                else if(componentReplay){coreDraws(ini,src,kept,map,o.transparencyCore,log);}
            }
            memoryBudget(ini,src,bones,map,kept,o.fallback,log);Build b=new Build();b.indexedVulkan=o.indexedVulkan&&(driven==null||o.resourceOnly);b.resourceOnly=o.resourceOnly;
            for(int c=0;c<kept.size();c++)collect(ini,src,bones,map,kept.get(c),c,b,log,o.fallback);
            if(projected!=null)collectRuntimeDraws(ini,projected,src,bones,map,b,kept.size(),o.fallback,log);
            packTransparency(ini,src,b,kept,var,bones,map,o.fallback,o.transparencyCore!=null?o.transparencyCore:o.core,log);
            if(b.indexedVulkan&&(ini.splitAttributes||usesCompute(ini)))for(Group group:b.groups.values())sourceOrder(group);
            if(b.groups.isEmpty()&&textureOnly(ini))check(false,"所选 INI "+ini.file.getName()+" 是纯贴图 MOD：只把贴图换到游戏自己的模型上，没有自己的网格（IB 和顶点缓冲）。GIBox 还不支持纯贴图 MOD；脸部贴图（FaceHeadDiffuse）目前只在带网格的 MOD 里随网格一起替换"+textureDiag(src,ini,id,dest,o,log));
            check(!b.groups.isEmpty(),"所选 INI "+ini.file.getName()+" 没有可转换的模型绘制："+(o.variants?"已开启款式枚举；请检查是否为纯贴图配置、部件全部跳过或依赖未支持的外部绘制命令":"当前只转换默认款式；可在手动转换中开启‘转换全部款式’，并检查部件映射及外部绘制命令"));
            if(o.gpuScene||o.resourceOnly)for(Group g:b.groups.values()){
                check(!g.sourceDraws.isEmpty()&&g.combos.values().stream().allMatch(c->c.rows.stream().allMatch(row->row.length>2&&!row[2].isEmpty())),
                    "场景网格缺少可直接匹配的 INI 索引规则");
            }
            for(Group g:b.groups.values())if(!g.bones.synthetic&&g.vertices.requiredBones>g.bones.count)
                log.append(g.name).append("：保留 MOD 原始骨骼索引，Vulkan 将按实时矩阵范围检查\n");
            Set<String> shown=new LinkedHashSet<>();
            Object replaceWhen=null;
            boolean independentLayers=!ini.transparencyPasses.isEmpty();
            try{for(Group g:b.groups.values())if(!g.vulkanOnly)g.draws=drawTable(g,var,sigOf,kept.size(),shown);
                Group gate=new Group(null,"replacement");
                for(int r=0;r<sig.length;r++)if(sig[r].startsWith("replace\n")&&!gate.combos.containsKey(sigOf[r])){ComboRows row=new ComboRows();row.subs.add(new int[]{0,0});row.rows.add(new String[]{"enabled","0"});gate.combos.put(sigOf[r],row);}
                if(!gate.combos.isEmpty())replaceWhen=Json.obj(drawTable(gate,var,sigOf,kept.size(),shown).get(0),"replacement").get("when");}
            catch(Entangled e){log.append("款式变量之间相互影响（有绘制段同时取决于几组变量），无法分组处理，只转换默认款式\n");shown.clear();
                check(sig[0].startsWith("replace\n"),"初始款式关闭替换，且其关联款式无法分组；不能把关闭状态转换成空模型");
                Variation none=new Variation(ini,new ArrayList<>(),new ArrayList<>());int[] only={0};for(Group g:b.groups.values()){Map<Integer,ComboRows> c=new HashMap<>();if(g.combos.containsKey(sigOf[0]))c.put(0,g.combos.get(sigOf[0]));g.combos.clear();g.combos.putAll(c);}
                for(Group g:b.groups.values())g.draws=g.combos.isEmpty()?null:drawTable(g,none,only,1,shown);}
            for(Group g:b.groups.values()){int trimmed=g.vertices.trimmed;if(trimmed>0)log.append(g.bones.name).append("：已清理 ").append(trimmed).append(" 个顶点中占比不超过 ").append(WEIGHT_EPSILON).append(" 的微小权重，并重新归一化\n");int fixed=fixUnweighted(g);if(fixed>0)log.append(g.bones.name).append("：").append(fixed).append(" 个顶点没有权重（MOD 本身的问题，PC 上这些点会被拉到原点），已沿用最近顶点的权重\n");}
            for(Group g:b.groups.values())log.append(g.bones.name).append(": ").append(g.vertices.size()).append(" 顶点，").append(g.indices.size()).append(" 索引").append(rigid(g.bones)?"（静态网格）":g.bones.synthetic?(SceneModels.loginDoor(g.bones.target)?"（使用登录场景天空门的原骨骼索引）":"（骨骼取自游戏内角色）"):g.bones.target==null?"（骨骼库没有网格特征，首次在场景中出现时识别）":"").append('\n');
            for(String x:ini.external){
                String call=lower(x);
                if(nnFix(x))log.append("已按 NNFix 识别贴图：ps-t0 为颜色图，ps-t1 为材质遮罩，不使用法线图\n");
                else if(call.equals("commandlist\\global\\orfix\\orfix"))log.append("已按 ORFix 调用时的资源引用打包材质\n");
                else if(MATERIAL_CALLS.containsKey(call))log.append("已按 GIMI 命名空间识别贴图：Resource\\GIMI\\Diffuse / LightMap / NormalMap / NatlanGlow / NatlanTattoo 按材质用途绑定（").append(x).append(" 由 GIMI 提供）\n");
                else if(texFxComponent(x)||texFxTransparency(x))
                    log.append("TexFx 命令由 Vulkan 实时 INI 处理：").append(x).append('\n');
                else if(call.contains("\\")&&!texFxComponent(x))log.append("外部命令由实时 INI 查找公共组件：").append(x).append('\n');
                else if(!texFxComponent(x))log.append("已忽略外部 CommandList：").append(x).append('\n');
            }
            boolean localShaderCalls=callsShader(ini);
            boolean shaderLogic=localShaderCalls||ini.external.stream().anyMatch(call->call.contains("\\")&&!MATERIAL_CALLS.containsKey(lower(call)))
                ||ini.sections.values().stream().flatMap(section->section.lines.stream()).map(ModelConverter::kv)
                    .anyMatch(field->field!=null&&field[0].matches("(?:(?:pre|post)\\s+)?run")&&(texFxComponent(field[1])||texFxTransparency(field[1])));
            shaderLogic|=b.groups.values().stream().anyMatch(group->group.transparency!=null);
            ini.external.clear();
            for(String note:ini.compatibility)log.append(note).append('\n');
            // Every assignment, not only the kept ones: a value that only changes the face draws the same geometry.
            Resource face=faceTexture(ini,src,var.runs,log);List<Object> swaps=face==null?null:faceSwap(face,b);
            Map<String,Resource> effectAssets=shaderAssets(ini,src,log);
            String generation;synchronized(ModelConverter.class){generation=System.currentTimeMillis()+"-"+(++generationCounter);}
            Map<String,Object> manifest=Json.of("format","gibox-model","version",independentLayers?5:2,"name",dest.getName(),"generation",generation,
                "character",o.character(id),"flags",Json.of("originalMaterials",false,"diffuseOnly",false));
            if(!shown.isEmpty()){
                List<Object> vars=new ArrayList<>();Map<String,Object> defaults=new LinkedHashMap<>();long product=1;
                for(String k:var.names){if(!shown.contains(k))continue;List<Integer> values=var.values.get(var.names.indexOf(k));for(int x:values)check(Math.abs(x)<=1000000,"款式变量值过大："+k);vars.add(Json.of("name",k,"values",new ArrayList<Object>(values)));defaults.put(k,ini.vars.get(k));product*=values.size();}
                check(vars.size()<=16,"款式变量过多");manifest.put("variants",Json.of("vars",vars,"default",defaults));
                log.append("款式变量：").append(shown).append("，").append(product).append(" 种取值组合（游戏内切换，无需重新转换）\n");}
            // A program that follows the game: every outfit its draws can show is converted, and the logic core picks
            // among them in the game (real clock, the App's keys). Without outfits to pick it would show only the start.
            if(driven!=null){check(!shown.isEmpty(),driven+"；也没有可在游戏里选择的款式变量，只能显示初始状态，所以不转换");
                log.append("Present 程序跟随游戏（时钟、游戏的绘制等），无法预演播放顺序：按款式变量的全部取值转换。")
                    .append("有实时 INI 记录时，Vulkan 自动按游戏时序和按键选择款式。原因：")
                    .append(driven).append('\n');}
            boolean runtimeDraw=ini.sections.values().stream().flatMap(section->section.lines.stream()).map(ModelConverter::kv)
                .anyMatch(field->field!=null&&(field[0].matches("(?:(?:pre|post)\\s+)?drawindexedinstanced")||
                    field[0].matches("(?:(?:pre|post)\\s+)?draw")&&field[1].equalsIgnoreCase("from_caller")));
            if(o.resourceOnly||projected!=null||!shown.isEmpty()||!effectAssets.isEmpty()||shaderLogic||runtimeDraw){Map<String,Object> logic=logicVariants(ini,src,kept,shown,map,tmp,log,b);if(logic!=null){
                    if(driven!=null)logic.put("driven",true);
                    if(ini.geometrySelector!=null)logic.put("geometrySelector",Json.of("variable",ini.geometrySelector,"value",ini.geometryValue));
                    manifest.put("logic",logic);
                }
                else if(ini.geometrySelector!=null||(o.sharedIni&&!staticBundlePart(ini,b)))throw new IllegalArgumentException("多 INI 蒙皮部件缺少可对应的实时绘制记录，见转换日志");
                else if(independentLayers)throw new IllegalArgumentException("TexFx 透明部件缺少可对应原始 INI 的绘制入口，见转换日志");
                else if(localShaderCalls)throw new IllegalArgumentException("模型 CustomShader 缺少可对应原始 INI 的绘制记录，见转换日志");
                else if(runtimeDraw)throw new IllegalArgumentException("模型绘制缺少可对应原始 INI 的实时记录，见转换日志");
                else if(driven!=null)log.append("逻辑核心数据未写入 原因如上 此 MOD 只能按款式表手动切换\n");}
            if(projected!=null){
                check(manifest.containsKey("logic"),"运行时几何缺少实时 INI");
                log.append("运行时几何：按原始 INI 执行 ").append(ini.runtimeDraws.size()).append(" 条已打包的绘制，无需枚举款式或预演动画帧\n");
            }
            Map<String,Object> data=emit(tmp,b,kept.size(),decoder,effectAssets,presentAssets(ini,src),log);if(swaps!=null)data.put("textures",swaps);
            manifest.putAll(data);
            if(replaceWhen!=null){if(!independentLayers)manifest.put("version",3);manifest.put("replaceWhen",replaceWhen);log.append("未启用几何替换的款式保留游戏原模型和材质\n");}
            if(o.sourcePath!=null)manifest.put("source",Json.of("path",o.sourcePath,"signature",o.sourceSignature==null?"":o.sourceSignature));
            write(tmp,"conversion.log",text(log.toString()));
            // Written last: the runtime reloads a folder when model.json changes.
            byte[] manifestBytes=text(Json.write(manifest));
            check(manifestBytes.length<=4L<<20,"model.json 超过运行时可读取的 4 MiB，未覆盖旧模型");
            write(tmp,"model.json",manifestBytes);
            finishConversion(o,tmp,dest,log);return dest;
        }finally{if(tmp.exists())remove(tmp);}
    }
    /** Old entry point kept for callers that still pass the mapping and variant flag. */
    public static List<File> convert(File src,File boneDir,File dest,int id,String mapping,boolean variants,TextureDecoder decoder,StringBuilder log)throws Exception {
        return Collections.singletonList(convert(src,boneDir,dest,id,new Options().mapping(mapping).variants(variants),decoder,log));}
    /** Swap the finished folder in: readers see either the old or the new folder, never a half-written one. */
    static void commit(File tmp,File dest,boolean replace)throws Exception{
        if(!dest.exists()){Files.move(tmp.toPath(),dest.toPath(),StandardCopyOption.ATOMIC_MOVE);return;}check(replace,"输出目录已存在："+dest);
        File old=new File(dest.getParentFile(),".old-"+dest.getName()+"-"+System.nanoTime());Files.move(dest.toPath(),old.toPath(),StandardCopyOption.ATOMIC_MOVE);
        try{Files.move(tmp.toPath(),dest.toPath(),StandardCopyOption.ATOMIC_MOVE);}catch(Exception e){Files.move(old.toPath(),dest.toPath(),StandardCopyOption.ATOMIC_MOVE);throw e;}
        // Keep what the runtime wrote (learned.json, bonemap-*.tsv), unless the folder now belongs to another character
        // (it was learned from the old one).
        File[] leftovers=sameCharacter(old,dest)?old.listFiles():null;
        if(leftovers!=null)for(File f:leftovers){String n=f.getName();if((n.equals("learned.json")||(n.startsWith("bonemap-")&&n.endsWith(".tsv")))&&!new File(dest,n).exists())try{Files.copy(f.toPath(),new File(dest,n).toPath());}catch(Exception ignored){}}
        remove(old);
    }
    /** Same character before and after a re-conversion: same ID and names in model.json. */
    static boolean sameCharacter(File before,File after){
        try{ModelManifest a=ModelManifest.read(before),b=ModelManifest.read(after);return a.id==b.id&&(a.id!=0||a.names.equals(b.names));}catch(Exception e){return false;}
    }
    static void remove(File f)throws IOException {if(f.isDirectory()){File[] a=f.listFiles();if(a!=null)for(File c:a)remove(c);}Files.deleteIfExists(f.toPath());}
}
