package com.gibox.tool;

import java.io.File;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.*;

/** Resource evidence for library labels. Never used to select a render target. */
public final class ModTargets {
    static final String FILE = ".gibox-targets.json";

    public static final class Target {
        public final int id;
        public final String outfit, kind;
        Target(int id, String outfit, String kind) { this.id=id; this.outfit=outfit; this.kind=kind; }
        @Override public boolean equals(Object other) {
            if(!(other instanceof Target))return false;
            Target t=(Target)other;return id==t.id&&outfit.equals(t.outfit)&&kind.equals(t.kind);
        }
        @Override public int hashCode() { return Objects.hash(id,outfit,kind); }
    }
    public static final class Labels {
        boolean needsRefresh=true;
        public final Set<Target> automatic=new LinkedHashSet<>(), candidates=new LinkedHashSet<>();
        public final Set<String> kinds=new LinkedHashSet<>();
        public Target manual;
        public Collection<Target> display() {
            if(manual!=null)return Collections.singleton(manual);
            // A character pack may also override equipment. Keep all evidence
            // on disk, but don't list the same pack again as a standalone item.
            if(automatic.size()>1){
                Set<Target> characters=new LinkedHashSet<>();
                for(Target t:automatic)if(t.id>=10000000&&"角色".equals(t.kind))characters.add(t);
                if(!characters.isEmpty())return Collections.unmodifiableSet(characters);
            }
            return Collections.unmodifiableSet(automatic);
        }
    }
    private static final class Evidence {
        final Target target;
        final String resource, mesh;
        final Map<Long,Long> ranges;
        Evidence(Target target,String resource,String mesh,Map<Long,Long> ranges) {
            this.target=target;this.resource=resource;this.mesh=mesh;this.ranges=ranges;
        }
    }
    static final class Rule {
        String hash="", resource="";
        boolean thisTexture;
        long first=-1,count=-1;
        final Set<String> alternate=new LinkedHashSet<>();
    }
    static final class Index {
        final Map<String,List<Evidence>> byHash=new HashMap<>();
        final Map<String,String[]> skin=new HashMap<>();
        final Set<String> ambiguousSkin=new HashSet<>();
        final Map<String,Integer> pcMatrixViews=new HashMap<>();
        // Only non-conflicting PC draw layouts with auxiliary textures after
        // Diffuse/LightMap. Extra registers need not imply a leading normal.
        final Map<String,Integer> auxiliarySlots=new HashMap<>();
        final Map<String,List<String>> materialLayouts=new HashMap<>();
        // A recorded Android palette is a candidate for opt-in repair only, never proof of PC zero reads.
        final Map<String,Integer> deviceBones=new HashMap<>();

        void add(String h,Target t,String resource,String mesh,Map<Long,Long> ranges) {
            if(h.isEmpty())return;
            byHash.computeIfAbsent(h,k->new ArrayList<>()).add(new Evidence(t,resource,mesh,ranges));
        }
        Set<Target> match(Rule rule) {
            Set<Target> hits=new LinkedHashSet<>();
            List<String> hashes=new ArrayList<>();
            hashes.add(rule.hash);
            hashes.addAll(rule.alternate);
            Set<Evidence> verified=new LinkedHashSet<>();
            for(String h:hashes)for(Evidence row:byHash.getOrDefault(h,Collections.emptyList())){
                if(!rule.resource.isEmpty()&&!rule.resource.equals(row.resource))continue;
                if(rule.first>=0&&!row.ranges.isEmpty()&&!row.ranges.containsKey(rule.first))continue;
                Long count=row.ranges.get(rule.first);
                if(rule.count>0&&count!=null&&count>0&&count!=rule.count)continue;
                verified.add(row);
            }
            boolean exact=rule.first>=0&&verified.stream().anyMatch(row->row.ranges.containsKey(rule.first));
            boolean knownCount=rule.count>0&&verified.stream().anyMatch(row->Objects.equals(row.ranges.get(rule.first),rule.count));
            for(Evidence row:verified){
                if(exact&&!row.ranges.containsKey(rule.first))continue;
                if(knownCount&&!Objects.equals(row.ranges.get(rule.first),rule.count))continue;
                hits.add(row.target);
            }
            return hits;
        }
        private void pc(File shared) throws Exception {
            for(Object ch:array(object(Json.read(new File(shared,"pc-hashes.json"),8L<<20)).get("characters"))){
                Map<?,?> character=object(ch);
                String name=str(character.get("name"));int id=(int)num(character.get("avatar"),0);
                Outfits.Outfit outfit=Outfits.current().byPc(name);
                Target target=new Target(id,outfit!=null&&outfit.character==id?outfit.prefab:"","角色");
                for(Object comp:array(character.get("components"))){
                    Map<?,?> part=object(comp);
                    String ib=hash(part.get("ib")), mesh=str(part.get("name"));
                    add(ib,target,"ib",mesh,ranges(array(part.get("indexes")),array(part.get("counts"))));
                    for(String key:new String[]{"position_vb","blend_vb","draw_vb","texcoord_vb"}) {
                        add(hash(part.get(key)),target,"vb",mesh,Collections.emptyMap());
                    }
                    String pos=hash(part.get("position_vb")), blend=hash(part.get("blend_vb"));
                    if(!ib.isEmpty()&&(pos.isEmpty()||blend.isEmpty()))pcMatrixViews.put(ib,0);
                    if(!ib.isEmpty()&&!pos.isEmpty()&&!blend.isEmpty()){
                        // Only a verified stock PC direct-index view is evidence for a zero read.
                        // Mesh bone counts and the maximum index in the stock Blend are not view lengths.
                        Map<?,?> view=object(part.get("verifiedDirectMatrixView"));
                        Object elements=view.get("elements");
                        int count=elements instanceof Number?((Number)elements).intValue():0;
                        if(!(elements instanceof Number)||((Number)elements).doubleValue()!=count||count<1||count>512||
                            !(view.get("stride") instanceof Number)||((Number)view.get("stride")).doubleValue()!=64)count=0;
                        pcMatrixViews.merge(ib,count,(a,b)->a.equals(b)?a:0);
                        String[] streams={pos,blend,hash(part.get("texcoord_vb"))};
                        String[] old=skin.putIfAbsent(ib,streams);
                        if(old!=null){
                            if(!old[0].equals(pos)||!old[1].equals(blend))ambiguousSkin.add(ib);
                            // A conflicting UV provider does not invalidate the skin or matrix view.
                            if(!old[2].equals(streams[2]))old[2]="";
                        }
                    }
                    List<?> indexes=array(part.get("indexes")),layouts=array(part.get("textures"));
                    for(int row=0;!ib.isEmpty()&&row<Math.min(indexes.size(),layouts.size());row++){
                        long first=num(indexes.get(row),-1);
                        if(first<0)continue;
                        List<?> slots=array(layouts.get(row));
                        // A PC capture records the register order per IB segment.
                        // Never transfer this to another range or an ambiguous entry.
                        List<String> order=new ArrayList<>();
                        for(Object slot:slots){
                            List<?> pair=array(slot);
                            if(pair.size()!=2)break;
                            String role=lower(str(pair.get(0)));
                            if(role.equals("normalmap"))role="normal";
                            if(order.contains(role)||!role.matches("diffuse|lightmap|normal"))break;
                            order.add(role);
                        }
                        if(order.size()!=slots.size()||!order.contains("diffuse")||!order.contains("lightmap"))order.clear();
                        materialLayouts.merge(ib+"#"+first,order,(a,b)->a.equals(b)?a:Collections.emptyList());
                        int mask=0;
                        for(int n=0;n<Math.min(4,slots.size());n++){
                            List<?> entry=array(slots.get(n));
                            if(entry.size()!=2)break;
                            String role=str(entry.get(0)).toLowerCase(Locale.ROOT);
                            if(n==0?!role.equals("diffuse"):n==1?!role.equals("lightmap"):
                                    !role.equals("shadowramp")&&!role.equals("metalmap"))break;
                            mask|=1<<n;
                        }
                        auxiliarySlots.merge(ib+"#"+first,mask,(old,next)->old&next);
                    }
                    for(Object slots:array(part.get("textures")))for(Object texture:array(slots)){
                        List<?> pair=array(texture);
                        if(pair.size()==2)add(hash(pair.get(1)),target,"texture",mesh,Collections.emptyMap());
                    }
                }
            }
            auxiliarySlots.values().removeIf(mask->mask<7);
            materialLayouts.values().removeIf(List::isEmpty);
            for(String ib:ambiguousSkin){skin.remove(ib);pcMatrixViews.remove(ib);}
            pcMatrixViews.values().removeIf(n->n==0);
        }
        private void device(File shared, String file, OfflineSkeletons skeletons, Map<String,Target> prefabs) throws Exception {
            DeviceHashes.meshRows(new File(shared,file),row->{
                String ib=hash(row.get("ib"));
                if(ib.isEmpty())return;
                long bones=num(row.get("bones"),0);
                if(bones>0&&bones<=512&&((Number)row.get("bones")).doubleValue()==bones)
                    deviceBones.merge(ib,(int)bones,(a,b)->a.equals(b)?a:0);
                Map<Long,Long> ranges=new LinkedHashMap<>();
                for(Object s:array(row.get("submeshes"))){
                    List<?> pair=array(s);
                    if(pair.size()==2&&pair.get(0) instanceof Number)ranges.put(num(pair.get(0),-1),num(pair.get(1),-1));
                }
                String avatar=lower(str(row.get("avatar"))),owner=lower(str(row.get("owner"))),mesh=str(row.get("mesh"));
                Set<String> owners=new LinkedHashSet<>();
                if(!avatar.isEmpty())owners.add(avatar);
                for(Object alias:array(row.get("avatarAliases")))owners.add(lower(str(alias)));
                if(owners.isEmpty()&&!owner.isEmpty())owners.add(owner);
                String kind=kind(owner,mesh,skeletons);
                if(owners.isEmpty()&&!kind.isEmpty())add(ib,new Target(0,"",kind),"ib",mesh,ranges);
                for(String key:owners){
                    if(key.isEmpty())continue;
                    Target target=prefabs.computeIfAbsent(key,k->{
                        int id=DeviceHashes.character(k);
                        Outfits.Outfit outfit=Outfits.current().byPrefab(k);
                        if(id>0)return new Target(id,outfit==null?"":outfit.prefab,"角色");
                        String type=kind(k,"",skeletons);
                        return type.isEmpty()?null:new Target(0,"",type);
                    });
                    if(target!=null)add(ib,target,"ib",mesh,ranges);
                }
            });
        }
    }
    private static String kind(String owner,String mesh,OfflineSkeletons skeletons) {
        String known=skeletons==null?"":skeletons.kind(owner);
        if(known.equals("npc")||owner.startsWith("npc_"))return "NPC";
        if(known.equals("monster")||owner.startsWith("monster"))return "怪物";
        if(known.equals("glider")||owner.startsWith("flycloak_")||lower(mesh).startsWith("flycloak_"))return "风之翼";
        if(known.equals("weapon")||owner.startsWith("equip_")||lower(mesh).startsWith("equip_"))return "武器";
        if(owner.startsWith("avatar_"))return "角色";
        return "";
    }
    private static String cacheKey="";
    private static Index cached;
    static synchronized Index index(File shared) {
        StringBuilder stamp=new StringBuilder(shared.getAbsolutePath());
        for(String file:new String[]{"pc-hashes.json","device-hashes.json","hash-map.json","outfits.json","offline-skeletons.json"}){
            File f=new File(shared,file);stamp.append('|').append(f.lastModified()).append(':').append(f.length());
        }
        if(cached!=null&&cacheKey.equals(stamp.toString()))return cached;
        Index out=new Index();
        try {out.pc(shared);} catch(Exception ignored) {}
        Map<String,Target> prefabs=new HashMap<>();
        OfflineSkeletons skeletons=OfflineSkeletons.load(shared);
        for(String f:new String[]{"device-hashes.json","hash-map.json"}) {
            try {out.device(shared,f,skeletons,prefabs);} catch(Exception ignored) {}
        }
        cacheKey=stamp.toString();return cached=out;
    }
    static List<Rule> rules(File file){
        List<Rule> rules=new ArrayList<>();Rule rule=null;
        for(String raw:ModConfig.source(file).split("\\R")){
            String line=raw.split(";",2)[0].trim();
            if(line.startsWith("[")&&line.endsWith("]")){
                String name=lower(line.substring(1,line.length()-1));
                rule=name.startsWith("textureoverride")||name.startsWith("shaderoverride")?new Rule():null;
                if(rule!=null){if(name.startsWith("shaderoverride"))rule.resource="shader";rules.add(rule);}
                continue;
            }
            if(rule==null)continue;
            int at=line.indexOf('=');if(at<0)continue;
            String key=lower(line.substring(0,at).trim()), value=line.substring(at+1).trim();
            if(key.equals("hash"))rule.hash=hash(value);
            else if(key.equals("this")&&!lower(value).equals("null"))rule.thisTexture=true;
            else if(key.equals("match_first_index")){rule.first=number(value);rule.resource="ib";}
            else if(key.equals("match_index_count")){rule.count=number(value);rule.resource="ib";}
            else if(key.equals("match_vulkan"))for(String term:value.split("[, ]+")){
                String[] fields=term.split("[:=]",2);
                if(fields.length==2&&(fields[0].equalsIgnoreCase("ib")||fields[0].startsWith("vb")||fields[0].startsWith("tex"))){
                    String h=hash(fields[1]);if(!h.isEmpty())rule.alternate.add(h);
                }
            }
        }
        return rules;
    }
    static List<Object> lodTargets(File ini, Index index){
        Map<Integer,Set<String>> confirmed=new TreeMap<>();
        for(Rule rule:rules(ini)){
            if(rule.first<0||!rule.resource.equals("ib"))continue;
            Set<Target> hits=index.match(rule);
            if(hits.size()!=1)continue;
            Target t=hits.iterator().next();
            if(t.id<10000000||t.id>10001999)continue;
            if(t.outfit.isEmpty()&&!Outfits.current().of(t.id).isEmpty())continue;
            confirmed.computeIfAbsent(t.id,id->new TreeSet<>()).add(t.outfit);
        }
        List<Object> out=new ArrayList<>();
        confirmed.forEach((id,outfits)->outfits.forEach(outfit->out.add(Json.of("id",id,"outfit",outfit))));
        return out;
    }

    static Labels identify(File mod, File shared) {
        Labels labels=new Labels();
        Index index=index(shared);
        List<Set<Target>> evidence=new ArrayList<>();
        Set<Target> hints=new LinkedHashSet<>();
        for(File ini:ModConfig.activeInis(mod)){
            if(ModConfig.geometry(ini))labels.kinds.add("模型");
            else if(ModConfig.executable(ini))labels.kinds.add("贴图 / UI");
            List<Rule> parsed=rules(ini);
            // Labels only. An exact texture INI stem is never rendering evidence.
            if(parsed.stream().anyMatch(r->r.thisTexture&&!r.hash.isEmpty())&&!ModConfig.geometry(ini)){
                String stem=lower(ini.getName().substring(0,ini.getName().length()-4));
                for(Characters.Avatar a:Characters.all())if(a.name.equals(stem)||a.aliases.contains(stem))
                    hints.add(new Target(a.id,"","角色"));
            }
            for(Rule rule:parsed){
                if(!"shader".equals(rule.resource)&&SceneModels.otherHash(rule.hash)){
                    labels.automatic.add(new Target(0,"","其他"));
                    continue;
                }
                Set<Target> matches=index.match(rule);
                if(!matches.isEmpty())evidence.add(matches);
            }
        }
        // Classification is per character. Only the renderer needs prefab evidence (e.g. LOD pinning).
        for(Set<Target> choices:evidence){
            Set<Target> owners=new LinkedHashSet<>();
            for(Target target:choices)owners.add(category(target));
            if(owners.size()==1)labels.automatic.addAll(owners);
            else labels.candidates.addAll(owners);
        }
        labels.candidates.removeAll(labels.automatic);
        if(LoadingImages.ini(mod)!=null||LoadingImages.Profile.ini(mod)!=null)labels.automatic.add(new Target(0,"","其他"));
        if(GliderMod.ini(mod)!=null)labels.automatic.add(new Target(0,"","风之翼"));
        if(hints.size()==1&&labels.automatic.isEmpty()&&labels.candidates.isEmpty())labels.automatic.addAll(hints);
        return labels;
    }
    private static Target category(Target t) {
        return t.id>0&&!t.outfit.isEmpty()?new Target(t.id,"",t.kind):t;
    }
    static Labels read(File mod) {
        Labels out=new Labels();
        try {
            Map<?,?> data=object(Json.read(new File(mod,FILE),512L<<10));
            out.needsRefresh=num(data.get("version"),0)<2&&array(data.get("automatic")).isEmpty();
            for(Object tag:array(data.get("automatic")))out.automatic.add(category(readTarget(tag)));
            for(Object tag:array(data.get("candidates")))out.candidates.add(category(readTarget(tag)));
            out.candidates.removeAll(out.automatic);
            for(Object kind:array(data.get("types")))if(kind instanceof String)out.kinds.add((String)kind);
            if(data.get("manual") instanceof Map)out.manual=readTarget(data.get("manual"));
        } catch(Exception ignored) {}
        return out;
    }
    static boolean classified(File mod) { return new File(mod,FILE).isFile(); }
    static void refresh(File mod,File shared) throws Exception {
        Labels next=identify(mod,shared);next.manual=read(mod).manual;save(mod,next);
    }
    static void setManual(File mod,int id,String outfit) throws Exception {
        Labels next=read(mod);
        next.manual=id==0?null:new Target(id,outfit,id>=10000000?"角色":Characters.isLoading(id)?"其他":"场景");
        save(mod,next);
    }
    private static void save(File mod,Labels labels) throws Exception {
        List<Object> automatic=new ArrayList<>(),candidates=new ArrayList<>();
        for(Target tag:labels.automatic)automatic.add(json(tag));
        for(Target tag:labels.candidates)candidates.add(json(tag));
        File tmp=Files.createTempFile(mod.toPath(),".gibox-targets-",".tmp").toFile();
        try {
            Files.write(tmp.toPath(),Json.write(Json.of("version",2,"automatic",automatic,"candidates",candidates,"types",new ArrayList<>(labels.kinds),"manual",labels.manual==null?null:json(labels.manual))).getBytes(java.nio.charset.StandardCharsets.UTF_8));
            Files.move(tmp.toPath(),new File(mod,FILE).toPath(),StandardCopyOption.ATOMIC_MOVE,StandardCopyOption.REPLACE_EXISTING);
        } finally {Files.deleteIfExists(tmp.toPath());}
    }
    private static Map<String,Object> json(Target t){return Json.of("id",t.id,"outfit",t.outfit,"kind",t.kind);}
    private static Target readTarget(Object raw){
        Map<?,?> t=object(raw);return new Target((int)num(t.get("id"),0),str(t.get("outfit")),str(t.get("kind")));
    }
    private static Map<Long,Long> ranges(List<?> indexes,List<?> counts) {
        Map<Long,Long> map=new LinkedHashMap<>();
        for(int i=0;i<indexes.size();i++)map.put(num(indexes.get(i),-1),i<counts.size()?num(counts.get(i),-1):-1L);
        return map;
    }
    private static String str(Object x){return x instanceof String?(String)x:"";}
    private static String lower(String x){return x.toLowerCase(Locale.ROOT);}
    private static String hash(Object x){String s=lower(str(x));return s.matches("[0-9a-f]{8}")?s:"";}
    private static List<?> array(Object x){return x instanceof List?(List<?>)x:Collections.emptyList();}
    private static Map<?,?> object(Object x){return x instanceof Map?(Map<?,?>)x:Collections.emptyMap();}
    private static long num(Object x,long fallback){return x instanceof Number?((Number)x).longValue():fallback;}
    private static long number(String x){try{return Long.decode(x);}catch(NumberFormatException ex){return -1;}}
}
