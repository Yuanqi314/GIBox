package com.gibox.tool;

import java.io.File;
import java.io.InputStream;
import java.io.DataInputStream;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;
import org.json.JSONArray;
import org.json.JSONObject;

public final class Control {
    private Control() {}
    private static volatile SharedMods common;
    private static String commonKey="";
    /** Called only by the App; injected game processes retain their local control/status paths. */
    public static synchronized SharedMods configureShared(File files, java.util.List<String> packages, String preferred) throws Exception {
        String key=files.getCanonicalPath()+packages.toString();
        if(common==null||!commonKey.equals(key)){java.util.Map<String,File> roots=new java.util.LinkedHashMap<>();for(String pkg:packages)if(supported(pkg))roots.put(pkg,shared(pkg));SharedMods next=new SharedMods(files,roots);next.initialize(preferred);common=next;commonKey=key;}else common.initialize(preferred);
        return common;
    }

    public static boolean supported(String pkg) { return "com.miHoYo.Yuanshen".equals(pkg) || "com.miHoYo.ys.bilibili".equals(pkg) || "com.miHoYo.GenshinImpact".equals(pkg); }
    /**
     * Everything the game reads or writes: the game's own media folder, since the game process cannot open GIBox's
     * private storage. models/ (converted models), skeletons/ (skeleton library), control.json, status.json, the log.
     */
    public static File shared(String pkg) { return new File("/storage/emulated/0/Android/media/" + pkg + "/GIBox"); }
    public static File models(String pkg) { return new File(shared(pkg), "models"); }
    public static File bones(String pkg) { return new File(shared(pkg), "skeletons"); }
    /** The Mods folder: imported PC mods, only ever read by the app, in GIBox's private storage. One copy for every
     *  game (filesDir/library, 0.7.101); one conversion is distributed to each game media folder. */
    public static File mods(File filesDir) { return new File(filesDir, "library"); }
    /** Before 0.7.101: one Mods folder per game (filesDir/mods/<pkg>), merged into mods() at the app's start. */
    public static File legacyMods(File filesDir, String pkg) { return new File(new File(filesDir, "mods"), pkg); }
    /** The games GIBox supports, official first. */
    public static final String[] GAMES = {"com.miHoYo.Yuanshen", "com.miHoYo.ys.bilibili", "com.miHoYo.GenshinImpact"};
    public static JSONObject load(String pkg) {
        try { return new JSONObject(common!=null?common.loadControl(pkg):new String(Files.readAllBytes(new File(shared(pkg), "control.json").toPath()), StandardCharsets.UTF_8)); }
        catch (Exception e) { JSONObject j = new JSONObject(); try { j.put("enabled", false); j.put("selected", new JSONArray()); j.put("exportBones", 0); j.put("logLevel", "info"); } catch (Exception ignored) {} return j; }
    }
    public static synchronized void save(String pkg, JSONObject j) throws Exception {
        if(common!=null){common.saveControl(pkg,j.toString());return;}
        File dir = shared(pkg); if (!dir.isDirectory() && !dir.mkdirs()) throw new IllegalStateException("无法创建控制目录：" + dir);
        File tmp = new File(dir, "control.json.tmp");
        try (FileOutputStream out = new FileOutputStream(tmp)) { out.write(j.toString().getBytes(StandardCharsets.UTF_8)); out.getFD().sync(); }
        Files.move(tmp.toPath(), new File(dir, "control.json").toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING, java.nio.file.StandardCopyOption.ATOMIC_MOVE);
    }
    /** A file GIBox ships for the game (pc-hashes.json): written to the shared folder when it is missing or differs. */
    public static synchronized boolean installShared(String pkg, String name, byte[] content) throws Exception {
        return installSharedStream(pkg, name, () -> new java.io.ByteArrayInputStream(content));
    }
    interface AssetSource { InputStream open() throws Exception; }
    static boolean sameAsset(File out, AssetSource source) throws Exception {
        if (!out.isFile()) return false;
        try (InputStream src = source.open(); DataInputStream old = new DataInputStream(Files.newInputStream(out.toPath()))) {
            byte[] a = new byte[65536], b = new byte[a.length];
            for (int n; (n = src.read(a)) != -1;) {
                try {old.readFully(b, 0, n);} catch (java.io.EOFException ex) {return false;}
                if (n == a.length) {if (!java.util.Arrays.equals(a,b)) return false;}
                else for (int i=0;i<n;i++) if (a[i]!=b[i]) return false;
            }
            return old.read() == -1;
        }
    }
    static synchronized boolean installSharedStream(String pkg, String name, AssetSource source) throws Exception {
        File dir = shared(pkg), out = new File(dir, name);
        if (sameAsset(out, source)) return false;
        Files.createDirectories(dir.toPath());
        File tmp = new File(dir, name + ".tmp");
        try {
            try (InputStream src=source.open(); FileOutputStream o=new FileOutputStream(tmp)) {
                byte[] block=new byte[65536];
                for(int n;(n=src.read(block))!=-1;)o.write(block,0,n);
                o.getFD().sync();
            }
            Files.move(tmp.toPath(), out.toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING, java.nio.file.StandardCopyOption.ATOMIC_MOVE);
            return true;
        } finally { Files.deleteIfExists(tmp.toPath()); }
    }
    /** A newly imported model is selected and replacement is switched on, so the import shows up without further steps. */
    public static synchronized void enable(String pkg, String model) throws Exception {
        JSONObject j = load(pkg); JSONArray a = j.optJSONArray("selected"); if (a == null) a = new JSONArray(); boolean listed = false;
        for (int i = 0; i < a.length(); i++) if (model.equals(a.optString(i))) listed = true;
        if (!listed) a.put(model); j.put("selected", a); j.put("enabled", true); save(pkg, j);
    }
    public static synchronized void disable(String pkg, String model) throws Exception {
        JSONObject j = load(pkg); JSONArray a = j.optJSONArray("selected"), keep = new JSONArray();
        if (a != null) for (int i = 0; i < a.length(); i++) if (!model.equals(a.optString(i))) keep.put(a.optString(i));
        j.put("selected", keep); save(pkg, j);
    }
    /** A selected model renamed (the Mods merge of 0.7.101); the master switch is left as it is. */
    public static synchronized void rename(String pkg, String from, String to) throws Exception {
        JSONObject j = load(pkg); JSONArray a = j.optJSONArray("selected"), out = new JSONArray(); boolean hit = false;
        if (a != null) for (int i = 0; i < a.length(); i++) { String n = a.optString(i); if (n.equals(from)) { n = to; hit = true; } out.put(n); }
        if (hit) { j.put("selected", out); save(pkg, j); }
    }
    public static boolean selected(String pkg, String model) {
        JSONArray a = load(pkg).optJSONArray("selected"); if (a != null) for (int i = 0; i < a.length(); i++) if (model.equals(a.optString(i))) return true; return false;
    }
    public static boolean enabled(String pkg) { return load(pkg).optBoolean("enabled", false); }
    public static boolean synthesisButton(String pkg) { return load(pkg).optBoolean("synthesisButton", false); }
    public static synchronized void setSynthesisButton(String pkg, boolean on) throws Exception { JSONObject j = load(pkg); j.put("synthesisButton", on); save(pkg, j); }
    public static String cameraFade(String pkg){return cameraFade(load(pkg));}
    static String cameraFade(JSONObject control){String v=control.optString("cameraFade","original");return v.equals("disabled")||v.equals("look_up")?"disabled":"original";}
    public static synchronized void setCameraFade(String pkg,String value)throws Exception{if(!"original".equals(value)&&!"disabled".equals(value))throw new IllegalArgumentException("角色渐隐模式无效");JSONObject j=load(pkg);j.put("cameraFade",value);save(pkg,j);}
    public static boolean hideUid(String pkg) { return load(pkg).optBoolean("hideUid", false); }
    public static synchronized void setHideUid(String pkg, boolean on) throws Exception { JSONObject j = load(pkg); j.put("hideUid", on); save(pkg, j); }
    static final int DISTANCE_DEFAULT = 100, DISTANCE_MAX = 2000;
    private static boolean validDistance(int percent) {
        return percent >= DISTANCE_DEFAULT && percent <= DISTANCE_MAX;
    }
    // Use integer hundredths in control.json, including manually typed values.
    static int parseSceneDistance(String input) {
        String value = input.trim().replace(',', '.');
        if (!value.matches("[0-9]{1,2}([.][0-9]{1,2})?")) return 0;
        int percent = new java.math.BigDecimal(value).movePointRight(2).intValueExact();
        return validDistance(percent) ? percent : 0;
    }
    // A logarithmic slider gives 1x to 2x as much travel as 10x to 20x.
    private static final double DISTANCE_LOG_RANGE = Math.log((double) DISTANCE_MAX / DISTANCE_DEFAULT);
    static float distancePosition(int percent) {
        return (float) (Math.log((double) percent / DISTANCE_DEFAULT) / DISTANCE_LOG_RANGE);
    }
    static int distanceAt(float position) {
        return (int) Math.round(DISTANCE_DEFAULT * Math.exp(DISTANCE_LOG_RANGE * Math.max(0f, Math.min(position, 1f))));
    }
    static int sceneDistance(JSONObject control) {
        int value = control.optInt("sceneDistancePercent", DISTANCE_DEFAULT);
        return validDistance(value) ? value : DISTANCE_DEFAULT;
    }
    static synchronized void setSceneDistance(String pkg, int percent) throws Exception {
        if (!validDistance(percent)) throw new IllegalArgumentException("场景渲染距离无效");
        JSONObject control = load(pkg);
        control.put("sceneDistancePercent", percent);
        save(pkg, control);
    }
    public static final String[] LOADING_FITS={"original","cover","stretch"};
    public static final String[] LOADING_FIT_LABELS={"保持原图","铺满全屏","强制拉伸"};
    public static String loadingFit(String pkg){return loadingFit(load(pkg));}
    static String loadingFit(JSONObject control){String v=control.optString("loadingFit","original");for(String s:LOADING_FITS)if(s.equals(v))return v;return "original";}
    public static synchronized void setLoadingFit(String pkg,String value)throws Exception{boolean valid=false;for(String s:LOADING_FITS)valid|=s.equals(value);if(!valid)throw new IllegalArgumentException("加载图片比例无效");JSONObject j=load(pkg);j.put("loadingFit",value);save(pkg,j);}
    public static synchronized void setEnabled(String pkg, boolean on) throws Exception { JSONObject j = load(pkg); j.put("enabled", on); save(pkg, j); }
    public static synchronized void requestGimiGuide(String pkg) throws Exception {
        JSONObject control = load(pkg);
        control.put("gimiGuideRequest", control.optLong("gimiGuideRequest", 0) + 1);
        save(pkg, control);
    }
    /** Log file verbosity, as in XXMI: disabled / warning / info / debug (control.json "logLevel", read by the game too). */
    public static final String[] LOG_LEVELS = {"disabled", "warning", "info", "debug"};
    public static final String[] LOG_LEVEL_LABELS = {"禁用", "警告", "信息", "调试"};
    public static String logLevel(String pkg) { String s = load(pkg).optString("logLevel", "info"); for (String l : LOG_LEVELS) if (l.equals(s)) return s; return "info"; }
    public static int logThreshold(String pkg) { return AppLog.threshold(logLevel(pkg)); }
    public static synchronized void setLogLevel(String pkg, String level) throws Exception { JSONObject j = load(pkg); j.put("logLevel", level); save(pkg, j); }
    public static boolean experiment(String pkg, String key) { JSONObject x = load(pkg).optJSONObject("experiments"); return x != null && x.optBoolean(key, false); }
    /** Experiments the App no longer offers: slot textures, the first material re-copy time, neutral vertex colours,
     *  zeroed UV2, unmerged draws (0.7.47); the game's own materials on the model and the material write trace (0.7.93).
     *  A value left in control.json by an earlier version is taken out, so none stays on without a switch to turn it
     *  off; the runtime then keeps their defaults. */
    static final String[] RETIRED_EXPERIMENTS = {"slotTextures", "firstRefreshMs", "neutralColors", "noUv2", "separateDraws", "gameMaterials", "glowTrace", "animationMode", "logicCore"};
    public static synchronized void retireExperiments(String pkg) throws Exception {
        if (!new File(shared(pkg), "control.json").isFile()) return;
        JSONObject j = load(pkg); JSONObject x = j.optJSONObject("experiments"); if (x == null) return; boolean changed = false;
        for (String k : RETIRED_EXPERIMENTS) if (x.has(k)) { x.remove(k); changed = true; }
        if (changed) { j.put("experiments", x); save(pkg, j); }
    }
    public static synchronized void setExperiment(String pkg, String key, Object value) throws Exception {
        JSONObject j = load(pkg); JSONObject x = j.optJSONObject("experiments"); if (x == null) x = new JSONObject();
        x.put(key, value); j.put("experiments", x); save(pkg, j);
    }
    /** "hashMode" (1.0.3, read by the game at its start): off (required MOD matches only) / match
     *  (Vulkan draw diagnostics without Unity mesh collection) / collect (also every shown mesh, characters, NPCs and monsters, into
     *  hash-map.json and hash-report.txt) / full (every hash form, ib-hashes.txt, per-mesh candidates). Without it, the
     *  switches of 1.0.2: "capture" is collect, "ibHash" match. */
    public static String hashMode(String pkg) { return hashMode(load(pkg)); }
    static String hashMode(JSONObject control) {
        JSONObject x = control.optJSONObject("textureMods"); if (x == null) return "off";
        String m = x.optString("hashMode", ""); if (m.equals("off") || m.equals("match") || m.equals("collect") || m.equals("full")) return m;
        return x.optBoolean("capture", false) ? "collect" : x.optBoolean("ibHash", false) ? "match" : "off";
    }
    public static synchronized void setHashMode(String pkg, String mode) throws Exception {
        if (!(mode.equals("off") || mode.equals("match") || mode.equals("collect") || mode.equals("full"))) throw new IllegalArgumentException("hash 模式无效：" + mode);
        JSONObject j = load(pkg); JSONObject x = j.optJSONObject("textureMods"); if (x == null) x = new JSONObject();
        x.put("hashMode", mode); x.remove("ibHash"); x.remove("capture"); j.put("textureMods", x); save(pkg, j);
    }
    /** Variant choice per model, read by the runtime from control.json "variables". */
    public static synchronized void setVariable(String pkg, String model, String var, int value) throws Exception {
        setVariables(pkg, model, java.util.Collections.singletonMap(var, value));
    }
    /** Several variables of one model in one write (显示替换 can change more than one). */
    public static synchronized void setVariables(String pkg, String model, java.util.Map<String, Integer> values) throws Exception {
        JSONObject j = load(pkg);
        updateVariables(j, model, values);
        save(pkg, j);
    }
    private static void updateVariables(JSONObject j, String model, java.util.Map<String, Integer> values) throws Exception {
        if (values.isEmpty()) return;
        long revision = Math.max(System.currentTimeMillis(), j.optLong("variableEditSeq", 0) + 1);
        JSONObject all = j.optJSONObject("variables"); if (all == null) all = new JSONObject();
        JSONObject edits = j.optJSONObject("variableEdits"); if (edits == null) edits = new JSONObject();
        JSONObject vars = all.optJSONObject(model); if (vars == null) vars = new JSONObject();
        JSONObject marks = edits.optJSONObject(model); if (marks == null) marks = new JSONObject();
        for (java.util.Map.Entry<String, Integer> entry : values.entrySet()) {
            vars.put(entry.getKey(), entry.getValue());
            marks.put(entry.getKey(), revision);
        }
        all.put(model, vars); j.put("variables", all);
        edits.put(model, marks); j.put("variableEdits", edits); j.put("variableEditSeq", revision);
    }
    /** A press of a model's [Key] (model.json logic.keys), read by the runtime from control.json "keys": numbered from
     *  "keySeq", the last 16 per model kept; the runtime takes each number once and ignores the ones there at game start. */
    public static void pressKey(String pkg, String model, int file, String section, boolean back) throws Exception { keyInput(pkg, model, file, section, back, -1, null); }
    /** One key input: a press (back: a cycle's back =), "select" a cycle's preset by position (activated as stepping to it
     *  would: its condition, transition and run list), or "hold" "down" / "up" for a hold key. */
    public static synchronized long keyInput(String pkg, String model, int file, String section, boolean back, int select, String hold) throws Exception {
        JSONObject j = load(pkg);
        long seq = queueKey(j, model, file, section, back, select, hold);
        save(pkg, j);
        return seq;
    }
    static long queueKey(JSONObject j, String model, int file, String section, boolean back, int select, String hold) throws Exception {
        long seq = j.optLong("keySeq", 0) + 1; j.put("keySeq", seq);
        JSONObject all = j.optJSONObject("keys"); if (all == null) all = new JSONObject();
        JSONArray old = all.optJSONArray(model), keep = new JSONArray(); if (old != null) for (int i = Math.max(0, old.length() - 15); i < old.length(); i++) { JSONObject x = old.optJSONObject(i); if (x != null) keep.put(x); }
        JSONObject p = new JSONObject(); p.put("seq", seq); p.put("file", file); p.put("section", section); if (back) p.put("back", true);
        if (select >= 0) p.put("select", select); if (hold != null) p.put("hold", hold); keep.put(p);
        // A suspended renderer may resume much later. Releases must always get through.
        if (!"up".equals(hold)) p.put("expires", System.currentTimeMillis() + 15000L);
        all.put(model, keep); j.put("keys", all);
        return seq;
    }
    public static int variable(String pkg, String model, String var, int fallback) {
        JSONObject all = load(pkg).optJSONObject("variables"); JSONObject m = all == null ? null : all.optJSONObject(model); return m == null ? fallback : m.optInt(var, fallback);
    }
    /** status.json written by the game side (runtime / bootstrap). loaded=false: no file yet (game not started with the module). */
    public static final class Status {
        public boolean loaded; public String state = "", detail = "", scan = "", model = ""; public int characterId; public final List<String> models = new ArrayList<>();
        public long boneRefreshRequest; public int boneRefreshCharacter; public String boneRefreshState = "", boneRefreshDetail = "";
        /** Per model the logic core runs, its keys in model.json order: see KeyState. */
        public final java.util.Map<String, Long> keySequences = new java.util.HashMap<>();
        public final java.util.Map<String, String> keyResults = new java.util.HashMap<>();
        public final java.util.Map<String, List<KeyState>> keys = new java.util.HashMap<>();
        public final java.util.Map<String, java.util.Map<String, Integer>> liveVariables = new java.util.HashMap<>();
    }
    /** A key as the logic core has it now: a cycle's preset whose values are in effect (current, -1: none, as 3DMigoto's
     *  smart cycle resyncs), whether an activate / toggle / hold key is on (active) and whether its values are in effect (matches). */
    public static final class KeyState {
        public String section = "";
        public int file = -1;
        public int current = -1, available = -1, choices = -1;
        public boolean active, matches;

        @Override public boolean equals(Object other) {
            if (!(other instanceof KeyState)) return false;
            KeyState key = (KeyState) other;
            return file == key.file && available == key.available && choices == key.choices && current == key.current && active == key.active && matches == key.matches && section.equals(key.section);
        }

        @Override public int hashCode() { return java.util.Objects.hash(file, section, current, active, matches, available, choices); }
    }
    public static Status status(String pkg) { return status(shared(pkg), null, 0); }

    static boolean recentStatus(long writtenAt, long modified, long now) {
        long published = writtenAt == 0 ? modified : writtenAt;
        return published > 0 && published <= now && now - published < 15_000L;
    }

    // Atomic replacement on Android shared storage can expose stale metadata.
    // Only a producer timestamp is evidence of a running game. AppState also
    // checks visible processes for versions without a heartbeat.
    static boolean hasRecentHeartbeat(File directory, long now) {
        return freshHeartbeat(new File(directory, "status.json"), now)
            || freshHeartbeat(new File(directory, "vulkan-status.json"), now);
    }

    private static boolean freshHeartbeat(File file, long now) {
        if (!file.isFile()) return false;
        try {
            Object stamp = Json.obj(Json.read(file, 8L << 20), "status").get("writtenAtMs");
            return stamp != null && recentStatus(Json.integer(stamp, "writtenAtMs", 1, Long.MAX_VALUE), 0, now);
        } catch (Exception ignored) {
            return false;
        }
    }

    static Status status(File directory, String pendingModel, long pendingSeq) {
        Status st = new Status();
        JSONObject j = new JSONObject();
        try {
            j = new JSONObject(new String(Files.readAllBytes(new File(directory, "status.json").toPath()), StandardCharsets.UTF_8));
            st.loaded = true; st.state = j.optString("state", ""); st.detail = j.optString("detail", ""); st.scan = j.optString("scan", ""); st.model = j.optString("model", ""); st.characterId = j.optInt("characterId", 0);
            JSONArray a = j.optJSONArray("models"); if (a != null) for (int i = 0; i < a.length(); i++) st.models.add(a.optString(i));
            st.boneRefreshRequest = j.optLong("boneRefreshRequest", 0); st.boneRefreshCharacter = j.optInt("boneRefreshCharacter", 0);
            st.boneRefreshState = j.optString("boneRefreshState", ""); st.boneRefreshDetail = j.optString("boneRefreshDetail", "");
        } catch (Exception ignored) {}
        try {
            File vulkan = new File(directory, "vulkan-status.json");
            JSONObject snapshot = new JSONObject(new String(Files.readAllBytes(vulkan.toPath()), StandardCharsets.UTF_8));
            long writtenAt = snapshot.optLong("writtenAtMs", 0);
            if (recentStatus(writtenAt, writtenAt == 0 ? vulkan.lastModified() : 0, System.currentTimeMillis())) {
                j = snapshot;
            } else if (writtenAt == 0 && pendingModel != null && pendingSeq > 0) {
                // Older runtimes have no heartbeat. Accept only the receipt
                // for this press, never the stale live variables or presets.
                JSONObject results = snapshot.optJSONObject("keyResults");
                JSONObject result = results == null ? null : results.optJSONObject(pendingModel);
                if (result != null && result.optLong("seq", 0) == pendingSeq) {
                    st.keySequences.put(pendingModel, pendingSeq);
                    st.keyResults.put(pendingModel, result.optString("result", ""));
                }
            }
        } catch (Exception ignored) {}
        try {
            JSONObject keys = j.optJSONObject("keys");
            if (keys != null) for (java.util.Iterator<String> it = keys.keys(); it.hasNext(); ) {
                String model = it.next(); JSONArray list = keys.optJSONArray(model); if (list == null) continue; List<KeyState> out = new ArrayList<>();
                for (int i = 0; i < list.length(); i++) { JSONObject x = list.optJSONObject(i); KeyState k = new KeyState(); if (x != null) { k.file = x.optInt("file", -1); k.section = x.optString("section", ""); k.current = x.optInt("current", -1); k.active = x.optBoolean("active", false); k.matches = x.optBoolean("matches", false);
                    k.available = x.optInt("available", -1); k.choices = x.optInt("choices", -1); } out.add(k); }
                st.keys.put(model, out);
            }
            JSONObject results = j.optJSONObject("keyResults");
            if (results != null) for (java.util.Iterator<String> it = results.keys(); it.hasNext();) {
                String name = it.next();
                JSONObject result = results.optJSONObject(name);
                if (result == null) continue;
                st.keySequences.put(name, result.optLong("seq", 0));
                st.keyResults.put(name, result.optString("result", ""));
            }
            JSONObject live = j.optJSONObject("liveVariables");
            if (live != null) for (java.util.Iterator<String> it = live.keys(); it.hasNext(); ) {
                String model = it.next();
                JSONObject values = live.optJSONObject(model); if (values == null) continue;
                java.util.Map<String, Integer> out = new java.util.HashMap<>();
                for (java.util.Iterator<String> names = values.keys(); names.hasNext(); ) {
                    String name = names.next(); out.put(name, values.optInt(name, 0));
                }
                st.liveVariables.put(model, out);
            }
        } catch (Exception ignored) {}
        return st;
    }
    /** The game exports the current character's skeleton once more (a timestamped folder next to the bone library). */
    public static synchronized void requestBoneExport(String pkg) throws Exception { JSONObject j = load(pkg); j.put("exportBones", j.optInt("exportBones", 0) + 1); save(pkg, j); }
    /** Re-capture one character into the live bone library; the game retains the request until verified and saved. */
    public static synchronized void requestBoneRefresh(String pkg, int character) throws Exception {
        if (character < 10000000 || character > 10001999) throw new IllegalArgumentException("请先选择角色");
        JSONObject j = load(pkg); long previous = j.optLong("refreshBones", 0);
        if (previous < 0 || previous >= 9007199254740991L) previous = 0;
        j.put("refreshBones", Math.max(System.currentTimeMillis(), previous + 1)); j.put("refreshBonesCharacter", character); save(pkg, j);
    }
}
