package com.gibox.tool;

import java.io.File;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.*;

/**
 * Manual import, in the app (never in the game): a PC mod folder or .zip is copied into the Mods folder (GIBox's own
 * private storage, mods/<游戏包名>/<名称>), the user picks its character (the guessed one is offered first), and it is
 * converted into the game's media folder, GIBox/models/<名称> (model.json + model.bin). The game only loads finished
 * model folders and reloads them when they change.
 *
 * With the character's skeleton in the skeleton library (recorded by the game once the character was on the field) the
 * conversion maps bones by name and knows the character's meshes, so it shows up everywhere at once. Without it the
 * model keeps the game's own bone order (GIMI mods do) and its meshes are identified the first time the character
 * appears: on the field, or by its model name on the party and detail pages.
 */
public final class Importer {
    private Importer() {}

    /** One entry of the Mods list: a mod folder and/or the model converted from it. */
    public static final class Mod {
        public String name = ""; public File source, model; public int id; public boolean converted; public String sourceName = "";
        /** Needs converting again: for another character than the one chosen now, unreadable, or against a lower level of detail. */
        public boolean outdated;
        /** Small hints from the library scan. Never keep the full manifest or preset arrays alive here. */
        public boolean classified;
        private int gpuTextureVersion = -1;
        public boolean needsTextureUpgrade() {
            if (model == null || gpuTextureVersion < 0) return false;
            int version = new File(model, "model.json").isFile() ? GpuTextures.MODEL_VERSION : GpuTextures.VERSION;
            return gpuTextureVersion < version;
        }
        /** Why, when it is not the character: shown on the detail page. */
        public String reason = "";
        /** The outfit (prefab, Outfits) the model was converted for, else the one chosen for it; "" for none. */
        public String outfit = "";
        public ModTargets.Labels targets = new ModTargets.Labels();
    }

    public static String suggestName(File source) { return suggestName(source.getName()); }
    /** Mods entry name for a picked folder or archive name. */
    public static String suggestName(String picked) { return ModLibrary.modelName(stripZip(picked)); }
    static boolean inside(File f, File dir) throws Exception { String a = f.getCanonicalPath(), b = dir.getCanonicalPath(); return a.equals(b) || a.startsWith(b + File.separator); }
    /** A free name in the Mods folder: "名称", "名称 (2)", ... */
    public static String freeName(File modsRoot, File modelsRoot, String name) {
        if (!new File(modsRoot, name).exists() && !new File(modelsRoot, name).exists()) return name;
        for (int i = 2; ; i++) { String n = ModLibrary.modelName(name + " (" + i + ")"); if (!new File(modsRoot, n).exists() && !new File(modelsRoot, n).exists()) return n; }
    }

    /** Where a mod comes from: a folder or .zip on disk, or a document the system file picker returned (SafSource). */
    public interface Source {
        /** The name it was picked under (folder or archive name), used for the Mods entry and the character guess. */
        String name();
        /** Copies or unpacks the mod into an empty folder. */
        void copyTo(File dir, StringBuilder log) throws Exception;
    }
    /** A folder (copied) or .zip (unpacked) on disk. */
    public static Source file(final File source) {
        return new Source() {
            @Override public String name() { return source.getName(); }
            @Override public void copyTo(File dir, StringBuilder log) throws Exception {
                if (!source.exists()) throw new IllegalArgumentException("找不到：" + source);
                if (source.isFile() && source.getName().toLowerCase(Locale.ROOT).endsWith(".zip")) { ModLibrary.unzip(source, dir); log.append("已解压：").append(source.getName()).append('\n'); }
                else if (source.isDirectory()) { copy(source, dir, 0); log.append("已复制：").append(source).append('\n'); }
                else throw new IllegalArgumentException("请选择 MOD 的 .zip 压缩包（rar / 7z 请先重新压缩成 .zip）");
            }
        };
    }
    static File pendingRoot(File modsRoot) { return new File(modsRoot, ".pending"); }
    /**
     * Copies a picked mod into Mods/.pending/<name> and checks it holds exactly one mod. It shows up in the Mods list only
     * after commit(), i.e. once a character was chosen and confirmed; discard() drops it.
     */
    public static File prepare(Source source, File modsRoot, StringBuilder log) throws Exception {
        File root = pendingRoot(modsRoot); if (!root.isDirectory() && !root.mkdirs()) throw new IllegalStateException("无法创建：" + root);
        File dir = new File(root, ModLibrary.modelName(stripZip(source.name()))); ModelConverter.remove(dir);
        if (!dir.mkdirs()) throw new IllegalStateException("无法创建：" + dir);
        try { source.copyTo(dir, log); ModLibrary.check(dir); return dir; }
        catch (Exception e) { ModelConverter.remove(dir); throw e; }
    }
    /** Moves a prepared mod to Mods/<name>, replacing a previous copy of that name; the old copy's modelswap.txt is kept. */
    public static File commit(File pending, File modsRoot, String name) throws Exception {
        File dest = new File(modsRoot, ModLibrary.modelName(name));
        Map<String, String> keep = dest.isDirectory() ? ModLibrary.overrides(dest) : new LinkedHashMap<>();
        ModelConverter.remove(dest); Files.move(pending.toPath(), dest.toPath(), StandardCopyOption.ATOMIC_MOVE);
        // The previous copy's choices (character, mapping, name) carry over unless this import made its own; a stored
        // INI scheme only while that INI still exists in the new files.
        Map<String, String> now = ModLibrary.overrides(dest);
        for (Map.Entry<String, String> e : keep.entrySet()) if (!now.containsKey(e.getKey()) && (!e.getKey().equals("ini") || ModConfig.scheme(dest, e.getValue()) != null)) ModLibrary.setOverride(dest, e.getKey(), e.getValue());
        return dest;
    }
    public static void discard(File pending) { try { if (pending != null) ModelConverter.remove(pending); } catch (Exception ignored) {} }
    /** Leftovers of imports that were never confirmed (app closed on the character page). */
    public static void discardAll(File modsRoot) { discard(pendingRoot(modsRoot)); }
    static String stripZip(String n) { return n.toLowerCase(Locale.ROOT).endsWith(".zip") ? n.substring(0, n.length() - 4) : n; }

    /**
     * Copies a mod folder, or unpacks a .zip, into modsRoot/name in one step (prepare + commit). A folder that already
     * is in the Mods folder is used where it is.
     */
    public static File stage(File source, File modsRoot, String name, StringBuilder log) throws Exception {
        if (!modsRoot.isDirectory() && !modsRoot.mkdirs()) throw new IllegalStateException("无法创建 Mods 文件夹：" + modsRoot);
        if (source.isDirectory() && inside(source, modsRoot)) { ModLibrary.check(source); log.append("使用 Mods 文件夹中的：").append(source).append('\n'); return source; }
        if (source.isDirectory() && inside(modsRoot, source)) throw new IllegalArgumentException("不能导入包含 Mods 文件夹的目录：" + source);
        File pending = prepare(file(source), modsRoot, log);
        try { return commit(pending, modsRoot, name); } finally { discard(pending); }
    }
    static void copy(File from, File to, int depth) throws Exception {
        if (depth > 8) throw new IllegalArgumentException("目录层级过深：" + from);
        if (from.isDirectory()) { if (!to.isDirectory() && !to.mkdirs()) throw new IllegalStateException("无法创建：" + to); File[] a = from.listFiles(); if (a != null) for (File f : a) copy(f, new File(to, f.getName()), depth + 1); }
        else Files.copy(from.toPath(), to.toPath(), StandardCopyOption.REPLACE_EXISTING);
    }

    /** The character the mod most likely belongs to, from the name it was imported under and its INI. */
    public static Characters.Guess guess(File mod, String importedAs, File boneRoot) {
        if(GliderMod.ini(mod)!=null){Characters.Guess g=new Characters.Guess();g.recommended.add(Characters.SCENE_AVATAR);g.evidence="按角色切换的风之翼贴图";return g;}
        String other=LoadingImages.ini(mod)!=null?"加载图片列表":LoadingImages.Profile.ini(mod)!=null?"头像和名片规则":"";
        if(!other.isEmpty()){Characters.Guess g=new Characters.Guess();g.recommended.add(Characters.LOADING_AVATAR);g.evidence=other;return g;}
        try { File ini = ModLibrary.mainIni(mod);
            if(SceneModels.otherHashes(ModelConverter.overrideHashes(ini.getParentFile(),ini))){Characters.Guess g=new Characters.Guess();g.recommended.add(Characters.LOADING_AVATAR);g.evidence="天空门或浪船的网格哈希";return g;}
            Characters.Guess g = Characters.guess(ini.getParentFile(), ini, importedAs, ModLibrary.library(boneRoot));
            // The INI's hashes, where this device's hash map or the PC database names their character, weigh more than names.
            try { Characters.hashEvidence(g, DeviceHashes.load(boneRoot.getAbsoluteFile().getParentFile()).characters(ModelConverter.overrideHashes(ini.getParentFile(), ini))); }
            catch (Exception ignored) {}
            return g; }
        catch (Exception e) { return new Characters.Guess(); }
    }

    public static final class Result {
        public File model; public int id; public boolean library; public String summary = "";
        public String component;
        public List<String> notes=Collections.emptyList();
    }
    /**
     * Converts a staged mod for character `id` into modelsRoot/<name> (replacing the previous conversion) and records
     * the choice in the mod's modelswap.txt, so a re-import or re-conversion keeps it.
     */
    /** The model INIs to choose from (relative paths); fewer than two: nothing to choose. */
    public static List<String> schemes(File mod) { try { File glider=GliderMod.ini(mod);if(glider!=null)return Collections.singletonList(ModConfig.relative(mod,glider));File other=ModLibrary.otherImageIni(mod);if(other!=null)return Collections.singletonList(ModConfig.relative(mod,other));return ModLibrary.schemes(mod); } catch (Exception e) { return new ArrayList<>(); } }
    /** Empty means use the recursive PC load set, without a geometry filter. */
    public static String iniOverride(File mod) {
        String selected=ModLibrary.overrides(mod).get("ini");
        return ModConfig.scheme(mod,selected)==null?"":selected;
    }
    public static String scheme(File mod) {
        String selected=iniOverride(mod);
        if(!selected.isEmpty())return selected;
        File glider=GliderMod.ini(mod);if(glider!=null)return ModConfig.relative(mod,glider);
        File other=ModLibrary.otherImageIni(mod);if(other!=null)return ModConfig.relative(mod,other);
        List<File> on=ModConfig.geometryInis(mod);
        return on.size()==1?ModConfig.relative(mod,on.get(0)):"";
    }
    public static void setScheme(File mod, String rel) throws Exception {
        if("".equals(rel)){ModLibrary.setOverride(mod,"ini",null);return;}
        File glider=GliderMod.ini(mod);if(glider!=null&&ModConfig.relative(mod,glider).equals(rel)){ModLibrary.setOverride(mod,"ini",rel);return;}
        File other=ModLibrary.otherImageIni(mod);if(other!=null&&ModConfig.relative(mod,other).equals(rel)){ModLibrary.setOverride(mod,"ini",rel);return;}
        if (ModConfig.scheme(mod, rel) == null) throw new IllegalArgumentException("不是此 MOD 中的模型 INI：" + rel);
        ModLibrary.setOverride(mod, "ini", rel);
    }
    /** The outfit chosen for the mod (modelswap.txt "outfit", a prefab of Outfits); null: no outfit selected. */
    public static String outfit(File mod) { return ModLibrary.overrides(mod).get("outfit"); }
    public static void setOutfit(File mod, String prefab) throws Exception { ModLibrary.setOverride(mod, "outfit", prefab == null || prefab.isEmpty() ? null : prefab); }

    /** The ordinary import route. The library labels never supply conversion inputs. */
    public static Result convertAuto(File mod, File modelsRoot, File boneRoot, ModelConverter.TextureDecoder decoder,
                                     StringBuilder log, boolean use3dm) throws Exception {
        return convertAuto(mod,modelsRoot,boneRoot,decoder,log,use3dm,null);
    }
    public static Result convertAuto(File mod,File modelsRoot,File boneRoot,ModelConverter.TextureDecoder decoder,
                                     StringBuilder log,boolean use3dm,ModelConverter.BoneReview review)throws Exception{
        File shared=boneRoot.getAbsoluteFile().getParentFile();
        TextureMod.prepareComponents(shared,decoder,log);
        String name=ModLibrary.modelName(ModLibrary.overrides(mod).getOrDefault("name",mod.getName()));
        File dest=new File(modelsRoot,name);
        List<File> entries=new ArrayList<>();
        List<File> active=ModConfig.activeInis(mod);
        for(File ini:active)if(ModConfig.executable(ini))entries.add(ini);
        File glider=GliderMod.ini(mod), loading=LoadingImages.ini(mod), profile=LoadingImages.Profile.ini(mod);
        int dedicated=(glider!=null?1:0)+(loading!=null?1:0)+(profile!=null?1:0);
        Set<File> dedicatedInis=new HashSet<>(Arrays.asList(glider,loading,profile));
        dedicatedInis.remove(null);
        // The glider installer consumes all matching entries in a single package.
        if(glider!=null)for(File entry:entries)if(GliderMod.member(entry))dedicatedInis.add(entry);
        if(dedicated==1&&entries.stream().allMatch(ini->dedicatedInis.contains(ini)&&!ModConfig.geometry(ini))){
            if(glider!=null)return GliderMod.install(mod,dest,decoder,log);
            if(loading!=null)return LoadingImages.install(mod,dest,decoder,log);
            return LoadingImages.Profile.install(mod,profile,dest,decoder,log);
        }
        Json.check(!entries.isEmpty()||dedicated!=0,"未找到可执行的 MOD INI");
        List<File> meshes=new ArrayList<>(),textureOwners=new ArrayList<>();
        for(File ini:entries){
            if(!ModConfig.geometry(ini))continue;
            ModelConverter.Ini parsed=new ModelConverter.Ini(ini.getParentFile(),ini);
            if(!ModelConverter.independentGeometry(parsed)){
                meshes.add(ini);
                if(ModConfig.standaloneTextures(parsed))textureOwners.add(ini);
            }
        }
        if(meshes.size()>1){
            String range=ModConfig.sharedRange(meshes);
            if(range!=null&&!range.isEmpty()&&!ModelConverter.sharedGeometrySelector(meshes))
                log.append("多个 INI 匹配同一 IB 分段 ").append(range)
                   .append("，已全部加载。若为互斥版本，可在详情页的 INI 冲突管理中单选。\n");
        }
        File main=meshes.isEmpty()?(entries.isEmpty()?null:entries.get(0)):meshes.get(0);
        if(meshes.isEmpty()&&dedicated==0){
            ModelConverter.Options options=directOptions(mod,main,shared,use3dm,active.size()>1);
            options.allTextureInis=true;
            File src=ModConfig.switchedOn(mod,main);
            Result result=new Result();
            result.model=TextureMod.install(src,new ModelConverter.Ini(src,main),0,dest,options,decoder,log);
            result.summary="已安装 MOD，按 INI 匹配资源";
            return result;
        }
        if(meshes.size()==1&&entries.size()==1&&dedicated==0&&textureOwners.isEmpty()){
            File src=ModConfig.switchedOn(mod,main);
            if(SceneModels.otherHashes(ModelConverter.overrideHashes(src,main))){
                return SceneModels.convert(mod,src,main,dest,shared,decoder,log,review);
            }
            Result result=new Result();
            ModelConverter.Options options=directOptions(mod,main,shared,use3dm,false);
            options.review=review;
            result.model=ModelConverter.convert(mod,null,dest,0,options,decoder,log);
            result.summary="已安装模型，蒙皮使用游戏实时矩阵";
            return result;
        }

        Json.check(entries.size()<=32,"可执行 INI 数量超过 32");
        Files.createDirectories(modelsRoot.toPath());
        File staging=Files.createTempDirectory(modelsRoot.toPath(),".mod-bundle-").toFile();
        try{
            List<Object> parts=new ArrayList<>();
            for(File ini:meshes){
                String path=Integer.toString(parts.size());
                File output=new File(staging,path);
                ModelConverter.Options options=directOptions(mod,ini,shared,use3dm,true);
                options.review=review;
                for(File mesh:meshes)options.bundleMeshes.add(mesh.getCanonicalFile());
                ModelConverter.convert(mod,null,output,0,options,decoder,log);
                parts.add(path);
            }
            for(File ini:entries){
                if(dedicatedInis.contains(ini)||meshes.contains(ini))continue;
                main=ini;
                break;
            }
            File companion=main!=null&&!dedicatedInis.contains(main)&&!meshes.contains(main)?main:
                textureOwners.stream().findFirst().orElse(null);
            if(companion!=null){
                String path=Integer.toString(parts.size());
                File src=ModConfig.switchedOn(mod,companion);
                ModelConverter.Options options=directOptions(mod,companion,shared,use3dm,true);
                options.allTextureInis=true;
                for(Object part:parts){
                    File file=new File(staging,part+"/model.json");
                    Map<String,Object> model=Json.obj(Json.read(file,4L<<20),"model");
                    // Skin input hashes are consumed by the same packed model as its IB.
                    Object logic=model.get("logic");
                    Object passes=logic instanceof Map?((Map<?,?>)logic).get("passes"):null;
                    if(passes instanceof List)for(Object pass:(List<?>)passes){
                        Object bindings=Json.obj(pass,"pass").get("bindings");
                        if(bindings instanceof Map)for(Object hash:((Map<?,?>)bindings).values())
                            if(hash instanceof String)options.packedInputs.add((String)hash);
                    }
                    for(Object member:Json.arr(model.get("parts"),"parts",1,64)){
                        Object draws=Json.obj(member,"part").get("sourceDraws");
                        if(!(draws instanceof List))continue;
                        for(Object draw:(List<?>)draws){
                            Map<String,Object> rule=Json.obj(draw,"draw");
                            for(String key:new String[]{"ib","logicIb"}){
                                Object hash=rule.get(key);
                                if(hash instanceof String)options.packedHashes.add((String)hash);
                            }
                        }
                    }
                }
                for(File entry:dedicatedInis){
                    for(ModTargets.Rule rule:ModTargets.rules(entry)){
                        if(!rule.hash.isEmpty())options.packedHashes.add(rule.hash);
                    }
                }
                TextureMod.install(src,new ModelConverter.Ini(src,companion),0,new File(staging,path),options,decoder,log);
                parts.add(path);
            }
            if(glider!=null){
                String path=Integer.toString(parts.size());
                GliderMod.install(mod,new File(staging,path),decoder,log);parts.add(path);
            }
            if(loading!=null){
                String path=Integer.toString(parts.size());
                LoadingImages.install(mod,new File(staging,path),decoder,log);parts.add(path);
            }
            if(profile!=null){
                String path=Integer.toString(parts.size());
                LoadingImages.Profile.install(mod,profile,new File(staging,path),decoder,log);parts.add(path);
            }
            Json.check(!parts.isEmpty()&&parts.size()<=32,"合集转换产物数量无效");
            poolAssets(staging,parts,log);
            Map<String,Object> manifest=Json.of("format","gibox-mod-bundle","version",1,"name",name,
                "generation",UUID.randomUUID().toString(),"parts",parts);
            Files.write(new File(staging,ModelManifest.BUNDLE).toPath(),Json.write(manifest).getBytes(java.nio.charset.StandardCharsets.UTF_8));
            if(review!=null)review.finish(staging,dest,true);
            else ModelConverter.commit(staging,dest,true);
        }finally{ModelConverter.remove(staging);}
        Result result=new Result();result.model=dest;
        result.summary="已安装 MOD，包含原始模型等配置";
        return result;
    }

    // Shared storage is immutable. Keep all logical resource definitions and
    // independent writable instances. Android media storage cannot rely on hardlinks.
    static void poolAssets(File bundle,List<Object> parts,StringBuilder log)throws Exception{
        Map<String,File> first=new HashMap<>();
        File storage=new File(bundle,"assets");
        int count=0,duplicates=0;long saved=0;
        for(Object part:parts)for(String path:new String[]{"gpu","buffers","shaders","textures"}){
            File dir=new File(new File(bundle,part.toString()),path);
            File[] files=dir.listFiles(File::isFile);
            if(files==null)continue;
            for(File file:files){
                if(file.length()<=128||file.getName().endsWith(".shared"))continue;
                ++count;
                String hash=TextureIni.digest(file);
                File previous=first.putIfAbsent(hash,file);
                if(previous==null)continue;
                byte[] pointer=hash.getBytes(java.nio.charset.StandardCharsets.US_ASCII);
                File object=new File(storage,hash);
                if(!object.isFile()){
                    Files.createDirectories(storage.toPath());
                    Files.move(previous.toPath(),object.toPath());
                    Files.write(new File(previous.getPath()+".shared").toPath(),pointer);
                    saved-=pointer.length;
                }
                saved+=file.length()-pointer.length;
                Files.write(new File(file.getPath()+".shared").toPath(),pointer);
                Files.delete(file.toPath());++duplicates;
            }
        }
        log.append("组合包独立资源：").append(count).append(" 个，重复 ").append(duplicates)
            .append(" 个，共节省 ").append(saved).append(" 字节\n");
    }

    private static ModelConverter.Options directOptions(File mod,File ini,File shared,boolean use3dm,boolean multiple) throws Exception {
        ModelConverter.Options options=new ModelConverter.Options().variants(true).replace(true).ini(ini).textureMods(true);
        options.indexedVulkan=true;options.resourceOnly=true;options.sharedIni=multiple;
        ModTargets.Index resourceIndex=ModTargets.index(shared);
        options.deviceBones=resourceIndex.deviceBones;
        options.auxiliarySlots=resourceIndex.auxiliarySlots;
        options.materialLayouts=resourceIndex.materialLayouts;
        options.pcSkin=resourceIndex.skin;options.pcMatrixViews=resourceIndex.pcMatrixViews;
        options.lodTargets=ModTargets.lodTargets(ini,resourceIndex);
        options.pcTextures(DeviceHashes.pcTextures(shared));
        options.source(mod.getAbsolutePath(),ModLibrary.signature(mod));
        options.shaderLibraryRoot=shared;
        File library=mod.getAbsoluteFile().getParentFile();
        if(library!=null&&library.getParentFile()!=null&&Control.mods(library.getParentFile()).equals(library)){
            options.managedShaderLibraryRoot=new ExternalLibraries(library.getParentFile()).sources();
        }
        options.transparencyCore=NativeBridge::draws;
        options.transparencyRehearsal=NativeBridge::rehearse;
        if(use3dm){options.core(options.transparencyCore);options.rehearsal(options.transparencyRehearsal);}
        return options;
    }

    public static Result reconvert(Mod mod,File modelsRoot,File boneRoot,ModelConverter.TextureDecoder decoder,
                                   StringBuilder log,boolean use3dm) throws Exception {
        return reconvert(mod,modelsRoot,boneRoot,decoder,log,use3dm,null);
    }
    public static Result reconvert(Mod mod,File modelsRoot,File boneRoot,ModelConverter.TextureDecoder decoder,
                                   StringBuilder log,boolean use3dm,ModelConverter.BoneReview review)throws Exception{
        if(ModLibrary.overrides(mod.source).containsKey("id")&&mod.id!=0)
            return convert(mod.source,mod.id,modelsRoot,boneRoot,decoder,log,use3dm,true,review);
        return convertAuto(mod.source,modelsRoot,boneRoot,decoder,log,use3dm,review);
    }

    public static Result convert(File mod, int id, File modelsRoot, File boneRoot, ModelConverter.TextureDecoder decoder, StringBuilder log) throws Exception {
        return convert(mod, id, modelsRoot, boneRoot, decoder, log, true);
    }
    public static Result convert(File mod, int id, File modelsRoot, File boneRoot, ModelConverter.TextureDecoder decoder,
                                 StringBuilder log, boolean use3dm) throws Exception {
        return convert(mod,id,modelsRoot,boneRoot,decoder,log,use3dm,true,null);
    }
    private static Result convert(File mod,int id,File modelsRoot,File boneRoot,ModelConverter.TextureDecoder decoder,
                                  StringBuilder log,boolean use3dm,boolean saveSelection,ModelConverter.BoneReview review) throws Exception {
        if (!Characters.isScene(id) && !Characters.isLoading(id) && (id < 10000000 || id > 10001999)) throw new IllegalArgumentException("角色 ID 无效：" + id);
        // Old imports may still carry an avatar id. It is not an INI selector.
        if(ModConfig.activeInis(mod).stream().filter(ModConfig::executable).limit(2).count()>1){
            Result result=convertAuto(mod,modelsRoot,boneRoot,decoder,log,use3dm,review);
            result.id=id;
            return result;
        }
        if(saveSelection)TextureMod.prepareComponents(boneRoot.getAbsoluteFile().getParentFile(),decoder,log);
        if(GliderMod.ini(mod)!=null){Json.check(Characters.isScene(id),"此风之翼包请导入到场景 MOD");Map<String,String> o=ModLibrary.overrides(mod);String name=ModLibrary.modelName(o.getOrDefault("name",mod.getName()));if(saveSelection)ModLibrary.setOverride(mod,"id",Integer.toString(id));return GliderMod.install(mod,new File(modelsRoot,name),decoder,log);}
        File ini = ModLibrary.mainIni(mod), src = ModConfig.switchedOn(mod, ini);
        Map<String, String> o = ModLibrary.overrides(mod); String name = ModLibrary.modelName(o.containsKey("name") ? o.get("name") : mod.getName());
        if (Characters.isLoading(id)||Characters.isScene(id)) {
            File dest=new File(modelsRoot,name);Result result;
            if(ini.equals(LoadingImages.ini(mod)))result=LoadingImages.install(mod,dest,decoder,log);
            else if(ini.equals(LoadingImages.Profile.ini(mod)))result=LoadingImages.Profile.install(mod,ini,dest,decoder,log);
            else {
                Json.check(Characters.isScene(id)||SceneModels.otherHashes(ModelConverter.overrideHashes(src,ini)),"「其他」支持加载图片、头像和名片、天空门及浪船");
                result=SceneModels.convert(mod,src,ini,dest,boneRoot.getAbsoluteFile().getParentFile(),decoder,log,review);
            }
            if(saveSelection)ModLibrary.setOverride(mod,"id",Integer.toString(result.id));return result;
        }
        if(saveSelection)ModLibrary.setOverride(mod,"id",Integer.toString(id));
        // Validate an explicit legacy selection but never guess a costume or
        // borrow the default rig when more than one outfit exists.
        Outfits table = Outfits.current();
        Outfits.Outfit outfit = table.byPrefab(o.get("outfit"));
        if (outfit != null && outfit.character != id) outfit = null;
        boolean unknownOutfit = outfit == null && !table.of(id).isEmpty();
        if (outfit != null) {
            Outfits.Guess g = table.guess(id, ModelConverter.overrideHashes(src, ini), boneRoot.getAbsoluteFile().getParentFile());
            if (g.outfit != null && g.outfit != outfit)
                throw new IllegalArgumentException("此 MOD 适用于「" + g.outfit.name + "」（INI 哈希 " + g.how + "），但所选外观为「" + outfit.name + "」：两套外观的骨骼不同，转换后会错位。请改选「" + g.outfit.name + "」");
        }
        // The skeleton: the table made from the game's files first (1.0.4: equal, bit for bit, to what the game records),
        // then the library the game recorded on this device.
        File sharedDir = boneRoot.getAbsoluteFile().getParentFile(); ModLibrary.Character recorded = null; String boneSource = "";
        OfflineSkeletons offline = OfflineSkeletons.load(sharedDir);
        String offlinePrefab = unknownOutfit || offline == null ? null : offline.prefabFor(id, outfit != null ? outfit.prefab : null);
        if (offlinePrefab != null) try { recorded = offline.library(offlinePrefab, id, new File(sharedDir, "skeletons-offline")); boneSource = "离线骨骼表（" + offlinePrefab + "）"; }
            catch (Exception e) { log.append("离线骨骼表不可用：").append(e.getMessage()).append("，改用本机记录的骨骼库\n"); }
        if (!unknownOutfit && recorded == null) { recorded = outfit != null ? ModLibrary.recorded(boneRoot, id, outfit.prefab) : ModLibrary.recorded(boneRoot, id); if (recorded != null) boneSource = "本机记录的骨骼库"; }
        Characters.Avatar avatar = Characters.byId(id);
        // A record of a lower level of detail (made right after loading, before 0.6.5) has a shorter bone list than the
        // full model the mod is made for: it is not used. The game records the full model the next time the character appears.
        String lodLibrary = recorded != null ? recorded.lodMesh : ""; if (!lodLibrary.isEmpty()) recorded = null;
        ModelConverter.Options opt = new ModelConverter.Options().mapping(o.containsKey("map") ? o.get("map") : "").variants(true).replace(true).fallback("Body").ini(ini);
        opt.indexedVulkan=true;
        opt.review=review;
        ModTargets.Index resourceIndex=ModTargets.index(sharedDir);
        if(review!=null)opt.deviceBones=resourceIndex.deviceBones;
        opt.materialLayouts=resourceIndex.materialLayouts;
        opt.auxiliarySlots=resourceIndex.auxiliarySlots;
        opt.shaderLibraryRoot=sharedDir;
        File modLibrary=mod.getAbsoluteFile().getParentFile();
        if(modLibrary!=null&&modLibrary.getParentFile()!=null&&Control.mods(modLibrary.getParentFile()).equals(modLibrary)){
            opt.managedShaderLibraryRoot=new ExternalLibraries(modLibrary.getParentFile()).sources();
        }
        opt.transparencyCore=request -> {try{return NativeBridge.draws(request);}catch(UnsatisfiedLinkError e){throw new IllegalStateException("3dm 后端不可用："+e.getMessage());}};
        opt.transparencyRehearsal=request -> {try{return NativeBridge.rehearse(request);}catch(UnsatisfiedLinkError e){throw new IllegalStateException("逻辑核心预演不可用："+e.getMessage());}};
        opt.deviceRenderers(DeviceHashes.load(boneRoot.getAbsoluteFile().getParentFile()).renderers(id, outfit != null ? outfit.prefab : null));
        opt.pcTextures(DeviceHashes.pcTextures(boneRoot.getAbsoluteFile().getParentFile()));
        opt.textureDiag(textureDiagDir(modelsRoot)).textureMods(true);
        if (use3dm) {
            opt.core(opt.transparencyCore);
            opt.rehearsal(opt.transparencyRehearsal);
        }
        if (o.containsKey("ini") && !iniOverride(mod).isEmpty()) log.append("手动指定模型 INI：").append(o.get("ini")).append('\n');
        opt.source(mod.getAbsolutePath(), ModLibrary.signature(mod));
        if (outfit != null) { opt.outfit(outfit.prefab); log.append("手动衣装：").append(outfit.name).append('\n'); }
        Result r = new Result(); r.id = id; r.library = recorded != null;
        if (!boneSource.isEmpty()) log.append("骨骼来源：").append(boneSource).append('\n');
        log.append("角色：").append(Characters.nameOf(id)).append("（").append(id).append("）").append(r.library ? "，使用骨骼库：" + recorded.bones : lodLibrary.isEmpty() ? (outfit != null ? "，骨骼库中尚无此外观" : "，骨骼库中尚无此角色") + "：按游戏原骨骼顺序转换" : "，骨骼库中此角色的记录为低精度模型 " + lodLibrary + "，不使用：按游戏原骨骼顺序转换").append('\n');
        if (!r.library && avatar != null && !avatar.model.isEmpty()) opt.names(avatar.model);
        r.model = ModelConverter.convert(src, r.library ? recorded.bones : null, new File(modelsRoot, name), id, opt, decoder, log);
        File converted=review==null?r.model:review.output(r.model);
        if (TextureMod.is(converted)) {
            r.summary = Characters.nameOf(id) + "（" + id + "）：" + (TextureMod.hasGeometry(converted)
                ? "Vulkan 原始 INI 绘制，按 hash 匹配独立几何资源"
                : "纯贴图 MOD，Vulkan 优先按原始 INI 的 hash 匹配 GPU 资源");
            return r;
        }
        String who = Characters.nameOf(id) + (outfit != null ? "·" + outfit.name : "");
        r.summary = who + "（" + id + "）" + (r.library ? "：骨骼库已有" + (outfit != null ? "此外观" : "该角色") + "，进入游戏即可替换" : opt.reusedSkeleton ? "：复用本 MOD 已有骨骼记录，目标网格信息已保留"
            : outfit != null && !outfit.original() ? "：骨骼库中尚无此外观，请手动捕获"
            : "：骨骼库中尚无该角色，" + (opt.names.isEmpty() ? "需要该角色在大世界出场一次后生效" : "在大世界、队伍界面或角色详情页出现时识别部件"));
        if (unknownOutfit) r.summary = who + " · 未识别衣装，按原始骨骼顺序转换";
        else if (offlinePrefab == null) r.summary += "\n内置表暂无此角色/外观骨骼，请手动捕获";
        for (String l : log.toString().split("\n")) if (l.startsWith("款式变量") || l.startsWith("模型动画：") || l.contains("个顶点没有权重")) r.summary += "\n" + l;
        return r;
    }

    static File upgradeTexturePack(Mod mod,ModelManifest old,File staging,File boneRoot,ModelConverter.TextureDecoder decoder,
                                   StringBuilder log,boolean use3dm) throws Exception {
        Json.check(mod.source!=null,"缺少原始 MOD 文件");
        File built;
        if(old.textureMod)built=TextureMod.upgrade(mod,new File(staging,mod.name),decoder,log);
        else{
            String signature=ModLibrary.signature(mod.source);
            Json.check(old.sourceSignature==null||old.sourceSignature.isEmpty()||old.sourceSignature.equals(signature),
                       "原始 MOD 已变更，需手动重新转换");
            built=convert(mod.source,old.character(),staging,boneRoot,decoder,log,use3dm,false,null).model;
            Json.check(signature.equals(ModLibrary.signature(mod.source)),"升级期间原始 MOD 已变更");
            if(new File(mod.model,"model.json").isFile()){
                Map<String,Object> before=Json.obj(Json.read(new File(mod.model,"model.json"),16L<<20),"model.json");
                Map<String,Object> after=Json.obj(Json.read(new File(built,"model.json"),16L<<20),"model.json");
                Json.check(Objects.equals(before.get("parts"),after.get("parts"))&&
                           Objects.equals(before.get("animation"),after.get("animation"))&&
                           Objects.equals(before.get("logic"),after.get("logic")),"升级会改变模型绘制或 INI 状态，需手动重新转换");
            }
        }
        Json.check(built!=null&&built.getName().equals(mod.name)&&ModelConverter.sameCharacter(mod.model,built)&&
                   ModelManifest.read(built).gpuTextureVersion>=GpuTextures.VERSION,"升级结果与原 MOD 不一致");
        return built;
    }

    /** Check only source folders without a payload. Also rechecked after the confirmation dialog. */
    static boolean pendingConversion(Mod mod, File modelsRoot) {
        File source = mod.source;
        if (mod.converted || source == null || !source.isDirectory() || Files.isSymbolicLink(source.toPath())
                || source.getName().startsWith(".") || source.getName().toLowerCase(Locale.ROOT).startsWith("disabled")
                || ModelManifest.exists(new File(modelsRoot, mod.name))) return false;
        String name = ModLibrary.modelName(ModLibrary.overrides(source).getOrDefault("name", source.getName()));
        if (!mod.name.equals(name)) return false;
        try {
            if (ModConfig.activeInis(source).stream().anyMatch(ModConfig::executable) && !ModConfig.libraryOnly(source)) return true;
            return ModLibrary.otherImageIni(source) != null || GliderMod.ini(source) != null;
        } catch (IllegalArgumentException ignored) {
            // A file manager may still be copying this folder. Retry on the next library refresh.
            return false;
        }
    }

    /** Mods folder entries, plus converted models without a source (older imports and manual conversions), by name. */
    public static List<Mod> list(File modsRoot, File modelsRoot) {
        Map<String, Mod> byName = new TreeMap<>(String.CASE_INSENSITIVE_ORDER);
        File[] mods = modsRoot.listFiles(f -> f.isDirectory() && !f.getName().startsWith(".")); if (mods == null) mods = new File[0];
        for (File d : mods) {
            Map<String, String> o = ModLibrary.overrides(d); Mod m = new Mod(); m.source = d; m.targets = ModTargets.read(d); m.sourceName = d.getName();
            m.classified = m.targets.display().isEmpty() && ModTargets.classified(d); if (o.containsKey("outfit")) m.outfit = o.get("outfit");
            m.name = ModLibrary.modelName(o.containsKey("name") ? o.get("name") : d.getName());
            try { m.id = o.containsKey("id") ? Integer.parseInt(o.get("id").trim()) : 0; } catch (NumberFormatException e) { m.id = 0; }
            byName.put(m.name, m);
        }
        File[] models = modelsRoot.listFiles(f -> f.isDirectory() && !f.getName().startsWith(".")); if (models == null) models = new File[0];
        for (File d : models) {
            if (!ModelManifest.exists(d)) continue;
            // An unreadable model.json (damaged, or written by a newer GIBox) shows up as needing a re-conversion.
            Mod m = byName.get(d.getName()); if (m == null) { m = new Mod(); m.name = d.getName(); byName.put(m.name, m); }
            int built = 0; boolean broken = false; String lod = "", outfit = "";
            try {
                ModelManifest man = ModelManifest.read(d);
                built = man.character(); lod = man.lodMesh; outfit = man.outfit;
                m.gpuTextureVersion = man.gpuTextureVersion;
            } catch (Exception e) { broken = true; }
            m.model = d; m.converted = true; if (!outfit.isEmpty()) m.outfit = outfit; if (broken) { m.outdated = true; m.reason = "模型文件无法读取"; }
            if (!lod.isEmpty()) { m.outdated = true; m.reason = "转换时骨骼库记录的是低精度模型 " + lod + "，骨骼不匹配"; }
            // Older scene imports can have a populated manifest but an empty category cache.
            if (m.targets.automatic.isEmpty() && Characters.isLoading(built)) {
                m.targets.automatic.add(new ModTargets.Target(0, "", "其他"));
            }
            if (m.source == null) m.id = built;
            else {
                if (m.id != 0 && built != 0 && built != m.id) m.outdated = true;
                if (m.id == 0 && built != 0) m.id = built;
            }
        }
        return new ArrayList<>(byName.values());
    }
    /** One Mods entry the merge renamed because another game's Mods folder had a different mod of that name. */
    public static final class Renamed { public final String from, to; Renamed(String from, String to) { this.from = from; this.to = to; } }
    /**
     * Moves the entries of a pre-0.7.101 per-game Mods folder (`legacy`) into the shared one (`modsRoot`). An entry
     * the shared folder lacks is moved; one it holds with the same content (ModLibrary.contentKey) is dropped as a
     * duplicate; a different mod of the same name is moved under a free name, and that game's converted model (in
     * `modelsRoot`) is renamed with it. `legacy` is removed once empty. Returns the renames; `log` gets one line each.
     */
    public static List<Renamed> mergeMods(File modsRoot, File legacy, File modelsRoot, StringBuilder log) throws Exception {
        List<Renamed> renamed = new ArrayList<>();
        if (!legacy.isDirectory()) return renamed;
        if (!modsRoot.isDirectory() && !modsRoot.mkdirs()) throw new IllegalStateException("无法创建 Mods 文件夹：" + modsRoot);
        discard(pendingRoot(legacy));
        File[] entries = legacy.listFiles(f -> f.isDirectory() && !f.getName().startsWith(".")); if (entries == null) entries = new File[0];
        Arrays.sort(entries, Comparator.comparing(File::getName));
        for (File d : entries) {
            File dest = new File(modsRoot, d.getName());
            if (!dest.exists()) { Files.move(d.toPath(), dest.toPath()); log.append("迁移：").append(d.getName()).append('\n'); continue; }
            boolean duplicate = false, verified = true;
            if (dest.isDirectory()) {
                try {
                    duplicate = ModLibrary.contentKey(d).equals(ModLibrary.contentKey(dest));
                } catch (java.io.IOException | SecurityException | UnsupportedOperationException ex) {
                    verified = false;
                    log.append("无法核对内容，保留两份：").append(d.getName()).append("（").append(ex.getMessage()).append("）\n");
                }
            }
            if (duplicate) { ModelConverter.remove(d); log.append("重复，保留一份：").append(d.getName()).append('\n'); continue; }
            Map<String, String> o = ModLibrary.overrides(d); String model = ModLibrary.modelName(o.containsKey("name") ? o.get("name") : d.getName());
            String free = freeName(modsRoot, modelsRoot, d.getName());
            dest = new File(modsRoot, free); Files.move(d.toPath(), dest.toPath());
            if (o.containsKey("name")) ModLibrary.setOverride(dest, "name", free);
            File oldModel = new File(modelsRoot, model), newModel = new File(modelsRoot, free);
            if (oldModel.isDirectory() && !newModel.exists()) Files.move(oldModel.toPath(), newModel.toPath());
            renamed.add(new Renamed(model, free));
            log.append(verified ? "同名但内容不同，改名：" : "无法判重，改名：").append(d.getName()).append(" → ").append(free).append('\n');
        }
        File[] left = legacy.listFiles(); if (left == null || left.length == 0) legacy.delete();
        return renamed;
    }
    /** GIBox/texture-diag, next to the models folder: read-only diagnostics of texture-only mods (TextureDiag). */
    public static File textureDiagDir(File modelsRoot) { return new File(modelsRoot.getAbsoluteFile().getParentFile(), TextureDiag.DIR); }
    /** Removes the mod's copy in the Mods folder, its converted model and a texture-only diagnostic of that name. */
    public static void delete(Mod m) throws Exception { if (m.model != null) ModelConverter.remove(m.model); if (m.source != null) ModelConverter.remove(m.source); }
    public static void delete(Mod m, File modelsRoot) throws Exception { delete(m); TextureDiag.remove(textureDiagDir(modelsRoot), m.name); }
    /** Another game's converted model of a deleted mod, and its texture-only diagnostic. */
    public static void deleteModel(String name, File modelsRoot) throws Exception {
        File d = new File(modelsRoot, ModLibrary.modelName(name)); if (d.isDirectory() && inside(d, modelsRoot)) ModelConverter.remove(d);
        TextureDiag.remove(textureDiagDir(modelsRoot), name);
    }
}
