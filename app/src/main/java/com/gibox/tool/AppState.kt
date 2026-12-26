package com.gibox.tool

import android.app.ActivityManager
import android.content.Context
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Intent
import android.content.pm.LabeledIntent
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.provider.DocumentsContract
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.snapshotFlow
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.lifecycle.lifecycleScope
import java.io.File
import java.io.Serializable
import java.lang.ref.WeakReference
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.flow.drop
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.asContextElement
import kotlinx.coroutines.Job
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import org.json.JSONObject

const val BUILD_ID = "6d85e3141bcd6b508f3e853bab508cc407278eac"
private const val LOGGER = "importer"

/** Small, restorable arguments for a page in the Android task. */
sealed interface Screen : Serializable {
    data object Home : Screen
    data object Mods : Screen
    data object ExternalLibraries : Screen
    data object Accessibility : Screen
    data object AboutSettings : Screen
    data object About : Screen
    data object FeatureSearch : Screen
    data object Settings : Screen
    data object Debug : Screen
    data object Log : Screen
    data object Manual : Screen
    /** The mods of one character (id 0: mods without a chosen character). */
    data class Character(val id: Int) : Screen
    data class Detail(val name: String) : Screen
    /**
     * Character choice. For a mod being imported, `pending` is its copy in Mods/.pending (dropped when the page is left
     * without 确定); for an imported mod, `source` is its folder in Mods.
     */
    data class Pick(
        val modName: String, val importedAs: String, val pending: File?, val source: File?,
        val current: Int, val recommendedIds: List<Int>,
    ) : Screen
}

/** A message or a question. `neutral` is a third choice (另存). */
class Prompt(
    val title: String,
    val text: String,
    val confirm: String = "确定",
    val onConfirm: () -> Unit = {},
    val dismiss: String? = null,
    val neutral: String? = null,
    val onNeutral: () -> Unit = {},
    val destructive: Boolean = false,
    val emphasizeNeutral: Boolean = false,
)

/** Everything the pages show and do. File work runs on a background thread; state is changed on the UI thread only. */
class AppState private constructor(private val context: Context) {
    companion object {
        val SUPPORTED_GAMES = listOf("com.miHoYo.Yuanshen", "com.miHoYo.ys.bilibili", "com.miHoYo.GenshinImpact")
        private var shared: AppState? = null

        // Activity creation and all page navigation run on the main thread.
        internal fun get(context: Context): AppState =
            shared ?: AppState(context.applicationContext).also { shared = it }
    }

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main.immediate)
    private var host = WeakReference<PageActivity>(null)
    private var startedPages = 0
    private var checkedStorage = false

    /** The games GIBox may work for (more than one: both ticked in LSPosed and installed; the home card switches). */
    var games by mutableStateOf<List<String>>(emptyList())
        private set
    private var availableClients by mutableStateOf<List<String>>(emptyList())
    /** The game package GIBox works for, picked by detectGame (no setting). */
    var game by mutableStateOf(detectGame())
        private set
    var libraryReady by mutableStateOf(false)
        private set
    var mods by mutableStateOf<List<Importer.Mod>>(emptyList())
        private set
    var status by mutableStateOf(Control.Status())
        private set
    var boneRefreshRequest by mutableStateOf(0L)
        private set
    var boneRefreshCharacter by mutableStateOf(0)
        private set
    var enabled by mutableStateOf(false)
        private set
    var storage by mutableStateOf(false)
        private set
    /** LSPosed loaded GIBox into its own process (ModuleStatus, set by Entry). */
    val moduleActive: Boolean get() = ModuleStatus.active || LspService.scope != null
    val frameworkApi: Int get() = ModuleStatus.api
    var logLevel by mutableStateOf("info")
        private set
    internal val aboutCard by lazy { AboutCardSettings(context) }
    /** This APK's versionName (app/build.gradle.kts), read from the package rather than written in the source. */
    val appVersion: String = packageInfo(context.packageName)?.versionName ?: "?"
    var busy by mutableStateOf<String?>(null)
        private set
    internal class ConversionPrompt(val title: String, val message: String, val confirm: String) {
        val answer = CompletableDeferred<Boolean>()
    }
    internal var conversionPrompt by mutableStateOf<ConversionPrompt?>(null)
        private set
    var prompt by mutableStateOf<Prompt?>(null)
    var notice by mutableStateOf<String?>(null)
    /** Mods entry whose name is being edited (RenameDialog). */
    var renaming by mutableStateOf<String?>(null)
    /** Names given to mods (Labels), by Mods entry name. */
    var labels by mutableStateOf<Map<String, String>>(emptyMap())
        private set
    /** Bumped when control.json changes (variants, selection), so pages re-read it. */
    var revision by mutableStateOf(0)
        private set
    private var selectedMods by mutableStateOf<Set<String>>(emptySet())
    private var refreshJob: Job? = null
    private val libraryReads = Mutex()
    private var folderScan: Job? = null
    private var unconverted by mutableStateOf<List<Importer.Mod>>(emptyList())
    val unconvertedCount: Int get() = unconverted.size
    private var currentControl = JSONObject()
    private class PendingVariant(val value: Int)
    private val pendingVariants = mutableStateMapOf<Triple<String, String, String>, PendingVariant>()
    private val preferenceWrites = Mutex()

    /** One imported source and converted payload, distributed to each game's readable directory; live records stay local. */
    val modsRoot: File get() = Control.mods(context.filesDir)
    val modelsRoot: File get() = Control.models(game)
    val boneRoot: File get() = Control.bones(game)
    val logFile: File get() = AppLog.file(game)
    private val labelsFile: File get() = File(context.filesDir, "labels/library.json")

    /** The game the PC hash database was installed for this run (installPcHashes, called from refresh). */
    @Volatile private var pcHashesFor = ""
    @Volatile private var sharedModels: SharedMods? = null
    private val installedDefaultLibraries = mutableSetOf<String>()
    private var bundledLibraries: BundledLibraries? = null
    private val externalLibraries = ExternalLibraries(context.filesDir)
    var externalLibraryNames by mutableStateOf(externalLibraries.names())
        private set

    private val initialGame = game
    private val startup = scope.async(Dispatchers.IO) {
        AppLog.debug(initialGame, "app", "app-start 版本 $appVersion")
        runCatching { Outfits.use(Outfits.parse(context.assets.open("outfits.json").use { it.readBytes() }.toString(Charsets.UTF_8))) }
            .onFailure { AppLog.warning(initialGame, LOGGER, "outfits-error 外观对照表读取失败：${it.message}") }
        runCatching { Control.retireExperiments(initialGame) }
        mergeMods(initialGame)
    }

    init {
        val card = aboutCard
        if (card.config.characters.isNotEmpty() && card.config.transparency < 100) {
            scope.launch(Dispatchers.IO) { card.stickerAtlas }
        }
        val foreground = card.config.foreground
        if (foreground != NO_IMAGE && foreground != WORDMARK) {
            scope.launch(Dispatchers.IO) { card.foreground(foreground) }
        }
        scope.launch {
            snapshotFlow { LspService.scope }.drop(1).collect { if (startedPages > 0) refreshInBackground() }
        }
    }

    internal fun pageStarted() {
        startedPages++
        if (startedPages == 1) refreshInBackground()
    }

    internal fun pageStopped() { startedPages-- }

    internal fun attach(activity: PageActivity) {
        host = WeakReference(activity)
        if (checkedStorage) return
        checkedStorage = true
        // Ask once on first run. File-access features can ask again when needed.
        if (!hasStorage() && readPrivate("storage-asked.txt").isEmpty()) {
            writePrivate("storage-asked.txt", "1")
            grantStorage()
        }
    }

    internal fun detach(activity: PageActivity) {
        if (host.get() === activity) host.clear()
    }

    /** Before 0.7.101 each game had its own Mods folder and labels: merged into the shared ones, this game's first. */
    private fun mergeMods(preferred: String) {
        for (pkg in listOf(preferred) + Control.GAMES.filter { it != preferred }) {
            val legacy = Control.legacyMods(context.filesDir, pkg)
            val oldLabels = File(context.filesDir, "labels/$pkg.json")
            if (!legacy.isDirectory && !oldLabels.isFile) continue
            try {
                val log = StringBuilder()
                val renamed = Importer.mergeMods(modsRoot, legacy, Control.models(pkg), log)
                val names = renamed.associate { it.from to it.to }
                for ((name, text) in Labels.read(oldLabels)) { val n = names[name] ?: name; if (Labels.read(labelsFile)[n] == null) Labels.set(labelsFile, n, text) }
                oldLabels.delete()
                for (r in renamed) runCatching { Control.rename(pkg, r.from, r.to) }
                if (log.isNotEmpty()) AppLog.info(preferred, LOGGER, "mods-merge ${serverName(pkg)}的 Mods 已并入共享 Mods：" + log.toString().trim().replace("\n", "；"))
            } catch (e: Throwable) { AppLog.warning(preferred, LOGGER, "mods-merge-error ${serverName(pkg)}的 Mods 迁移失败：$e") }
        }
        File(context.filesDir, "mods").let { if (it.list()?.isEmpty() == true) it.delete() }
    }
    private fun configureShared(pkg: String = game): SharedMods {
        return Control.configureShared(context.filesDir, gameRoots(pkg), pkg).also { sharedModels = it }
    }
    private fun gameRoots(pkg: String) =
        Control.GAMES.filter { packageInfo(it) != null || Control.shared(it).isDirectory }.ifEmpty { listOf(pkg) }

    internal fun importLibrary(uri: Uri, directory: Boolean, update: String?) {
        val pkg = game
        work("导入公共库", "正在准备公共库…", { log ->
            installDefaultLibraries(pkg)
            val resolver = context.contentResolver
            val folder = if (directory) LibraryFolder(resolver, uri) else null
            val document = if (directory) null else SafSource(resolver, uri, context.cacheDir)
            val file = document?.name()
            val name = update ?: folder?.name() ?: requireNotNull(file).substringBeforeLast(".")
            val source = ExternalLibraries.Source { target ->
                when {
                    folder != null -> folder.copyTo(target)
                    file != null && file.endsWith(".ini", ignoreCase = true) -> {
                        val input = resolver.openInputStream(uri) ?: error("无法读取所选 INI")
                        input.use { ExternalLibraries.copyIni(target, file, it) }
                    }
                    else -> requireNotNull(document).copyTo(target, log)
                }
            }
            externalLibraries.change(name, source, update != null, gameRoots(pkg).map(Control::shared), decoder, log)
        }, done = ::librariesChanged)
    }

    internal fun deleteLibrary(name: String) {
        val pkg = game
        prompt = Prompt("删除公共库", "删除「$name」后，依赖它的 MOD 将缺少对应组件。", "删除", {
            work("删除公共库", "正在更新公共库…", { log ->
                externalLibraries.change(name, null, true, gameRoots(pkg).map(Control::shared), decoder, log)
            }, done = ::librariesChanged)
        }, "取消", destructive = true)
    }

    private fun librariesChanged(errors: List<String>) {
        externalLibraryNames = externalLibraries.names()
        if (errors.isNotEmpty()) prompt = Prompt("公共库同步失败", errors.joinToString("\n"))
    }

    private fun installDefaultLibraries(pkg: String) = synchronized(installedDefaultLibraries) {
        val pending = gameRoots(pkg).filterNot(installedDefaultLibraries::contains)
        if (pending.isEmpty()) return@synchronized
        val libraries = runCatching {
            bundledLibraries ?: BundledLibraries.read { file -> context.assets.open("gimi-libraries/$file") }
                .also { bundledLibraries = it }
        }.onFailure {
            AppLog.warning(pkg, LOGGER, "bundled-libraries-error 默认公共组件清单不可用 ${it.message}")
        }.getOrNull() ?: return@synchronized
        for (target in pending) runCatching {
            if (libraries.install(Control.shared(target))) {
                AppLog.info(target, LOGGER, "bundled-libraries-installed ${libraries.generation}")
            }
            installedDefaultLibraries.add(target)
        }.onFailure { AppLog.warning(target, LOGGER, "bundled-libraries-error ${it.message}") }
    }

    private suspend fun convertShared(
        job: (ModelConverter.BoneReview) -> Importer.Result,
    ): Pair<Importer.Result, List<String>>? {
        val pkg = game
        installDefaultLibraries(pkg)
        val shared = sharedModels ?: configureShared()
        fun publish(result: Importer.Result): Pair<Importer.Result, List<String>> {
            if (result.component != null) return result to result.notes
            ConversionProgress.at("正在同步游戏目录", 95)
            val notes = shared.publish(result.model)
            runCatching { NativeBridge.missingLibraries(Control.shared(pkg), result.model) }
                .onSuccess { missing ->
                    if (!missing.isNullOrBlank()) result.summary += "\n缺少公共库，请在「第三方公共库」中安装对应组件。\n$missing"
                }
                .onFailure { AppLog.warning(pkg, LOGGER, "library-dependency-check ${it.message}") }
            return result to notes
        }
        suspend fun ask(question: ConversionPrompt) = withContext(Dispatchers.Main) {
            conversionPrompt = question
            try { question.answer.await() } finally { conversionPrompt = null }
        }
        // Never wait for a dialog while holding the shared model lock. A new review
        // also discards any temporary bundle and bone counts from the previous attempt.
        var approved = ModelConverter.STYLE_WARNING.toLong()
        while (true) {
            try {
                return ModelConverter.BoneReview().use { review ->
                    review.approvedStyles = approved
                    val (result, published) = shared.convert {
                        val built = job(review)
                        built to if (review.needsConfirmation()) null else publish(built)
                    }
                    if (published != null) return@use published
                    val confirmed = ask(ConversionPrompt(
                        "是否忽略骨骼越界",
                        "${label(result.model.name)} 已转换完成，共检测到 ${review.ignoredLinks()} 条越界关联，忽略可能导致模组显示异常 (请忽略由模组创建的额外模型) ",
                        "忽略",
                    ))
                    if (!confirmed) return@use null
                    shared.convert {
                        review.accept()
                        AppLog.info(pkg, "converter", "bone-fallback ${result.model.name} 忽略 ${review.ignoredLinks()} 条越界关联")
                        publish(result)
                    }
                }
            } catch (warning: ModelConverter.StyleWarning) {
                if (!ask(ConversionPrompt(
                    "款式组合较多",
                    "${warning.iniName} 需要处理 ${warning.count} 种款式组合，可能耗时较长并占用大量内存。是否继续转换？",
                    "继续转换",
                ))) return null
                approved = warning.count
            }
        }
    }

    // ---------------------------------------------------------------- navigation
    fun open(screen: Screen) { host.get()?.openPage(screen) }

    internal fun openFeature(feature: Feature) {
        val activity = host.get() ?: return
        if (activity.isFinishing) return
        val replace = activity.page == Screen.FeatureSearch
        if (!replace && activity.page != Screen.Home) return
        if (feature.page != Screen.Home) activity.openPage(feature.page, feature.title, replace = replace)
        else if (replace) activity.finish()
    }

    fun back() { host.get()?.finish() }

    internal fun discardPending(pick: Screen.Pick) {
        val pending = pick.pending ?: return
        val pkg = game
        val abandoned = File(pending.parentFile, ".discard-${System.nanoTime()}")
        // Release the name before another import can stage a folder with the same name.
        val moved = pending.renameTo(abandoned)
        if (!moved) Importer.discard(pending)
        scope.launch(Dispatchers.IO) {
            if (moved) Importer.discard(abandoned)
            AppLog.info(pkg, LOGGER, "import-cancel ${pick.modName}")
        }
    }

    // ---------------------------------------------------------------- state
    // A local edit needs a fresh list, not another deployment or migration pass.
    private fun reloadLibrary() = requestLibrary(game, storage, maintain = false)

    fun refreshInBackground() {
        val pkg = prepareRefresh()
        requestLibrary(pkg, storage, maintain = true)
    }

    private fun requestLibrary(pkg: String, canReadStorage: Boolean, maintain: Boolean) {
        refreshJob?.cancel()
        folderScan?.cancel()
        refreshJob = scope.launch {
            startup.await()
            val controlRevision = revision
            val snapshot = withContext(Dispatchers.IO) {
                // Cancelling a coroutine doesn't interrupt an in-progress Java manifest read.
                // Serialize scans so rapid refreshes can't parse the library in parallel.
                libraryReads.withLock {
                    if (maintain && canReadStorage) {
                        installDefaultLibraries(pkg)
                        for (error in externalLibraries.deploy(gameRoots(pkg).map(Control::shared))) {
                            AppLog.warning(pkg, LOGGER, "external-libraries-sync $error")
                        }
                    }
                    ensureActive()
                    val prior = readLibrary(pkg, canReadStorage)
                    if (!maintain || !canReadStorage) return@withLock prior
                    var classified = false
                    if (File(Control.shared(pkg), "pc-hashes.json").isFile) {
                        for (mod in prior.mods) {
                            ensureActive()
                            val source = mod.source ?: continue
                            if (!mod.targets.needsRefresh) continue
                            runCatching { ModTargets.refresh(source, Control.shared(pkg)); classified = true }
                                .onFailure { AppLog.warning(pkg, LOGGER, "mod-classification ${mod.name}：${it.message}") }
                        }
                    }
                    ensureActive()
                    val upgraded = upgradeTexturePacks(pkg, prior.mods)
                    if (classified || upgraded) readLibrary(pkg, true) else prior
                }
            }
            // A completed preference write already supplied a newer control snapshot.
            if (pkg == game) applyRefresh(snapshot, updateControl = revision == controlRevision)
        }
    }

    private fun prepareRefresh(): String {
        storage = hasStorage()
        return detectGame().also { if (it != game) useGame(it) }
    }

    private class LibrarySnapshot(
        val mods: List<Importer.Mod>, val labels: Map<String, String>, val status: Control.Status,
        val control: JSONObject,
    )

    private fun readLibrary(pkg: String, canReadStorage: Boolean): LibrarySnapshot {
        if (canReadStorage) runCatching { configureShared(pkg) }
            .onFailure { AppLog.warning(pkg, LOGGER, "shared-mods-error ${it.message}") }
        return LibrarySnapshot(Importer.list(modsRoot, Control.models(pkg)), Labels.read(labelsFile),
            Control.status(pkg), Control.load(pkg))
    }

    private val checkedTexturePacks = mutableSetOf<String>()

    private fun gameRenderingRecently(): Boolean {
        val time = System.currentTimeMillis()
        if (Control.GAMES.any { Control.hasRecentHeartbeat(Control.shared(it), time) }) return true
        return runCatching {
            context.getSystemService(ActivityManager::class.java)?.runningAppProcesses.orEmpty().any { process ->
                Control.GAMES.any { pkg -> process.processName == pkg || process.processName.startsWith("$pkg:") }
            }
        }.getOrDefault(false)
    }

    private fun upgradeTexturePacks(pkg: String, mods: List<Importer.Mod>): Boolean {
        val shared = sharedModels ?: return false
        if (!synchronized(checkedTexturePacks) { checkedTexturePacks.add(pkg) }) return false
        val upgradeDecoder = object : ModelConverter.TextureDecoder by decoder {
            override fun gpuAllowed() = false
            override fun encodeGpu(image: ByteArray, dds: Boolean, linear: Boolean, color: Int, role: Int,
                                   flip: Boolean, circle: Boolean, aspect: Float, fit: Int): ByteArray? = null
        }
        var updated = false
        for (mod in mods) {
            // The initial list already parsed every manifest. Only revalidate a real
            // upgrade candidate, including the running-game guard before any writes.
            if (!mod.needsTextureUpgrade()) continue
            if (gameRenderingRecently()) {
                synchronized(checkedTexturePacks) { checkedTexturePacks.remove(pkg) }
                break
            }
            val model = mod.model ?: continue
            val log = StringBuilder()
            try {
                val manifest = ModelManifest.read(model)
                if (File(model, "model.json").isFile) {
                    if (manifest.gpuTextureVersion < GpuTextures.MODEL_VERSION && shared.upgradeModelTextures(mod.name)) {
                        updated = true
                        AppLog.info(pkg, LOGGER, "texture-pack-upgraded ${mod.name} GPU 模型贴图 v${GpuTextures.MODEL_VERSION}")
                    }
                    continue
                }
                if (manifest.gpuTextureVersion >= GpuTextures.VERSION) continue
                AppLog.info(pkg, LOGGER, "texture-pack-upgrade ${mod.name} GPU 贴图 v${manifest.gpuTextureVersion} → v${GpuTextures.VERSION}")
                val staging = java.nio.file.Files.createTempDirectory(model.parentFile!!.toPath(), ".texture-upgrade-").toFile()
                try {
                    ConversionTextures.begin()
                    val built = try {
                        Importer.upgradeTexturePack(mod, manifest, staging, Control.bones(pkg), upgradeDecoder, log,
                            !experiment("skip3dmConversion"))
                    } finally {
                        ConversionTextures.end(textureCache)
                    }
                    if (gameRenderingRecently()) {
                        synchronized(checkedTexturePacks) { checkedTexturePacks.remove(pkg) }
                        break
                    }
                    val failed = shared.convert {
                        val current = ModelManifest.read(model)
                        if (current.gpuTextureVersion != manifest.gpuTextureVersion || current.generation != manifest.generation) null
                        else shared.publish(built)
                    } ?: continue
                    updated = true
                    AppLog.info(pkg, LOGGER, "texture-pack-upgraded ${mod.name} GPU 贴图 v${GpuTextures.VERSION}")
                    for (reason in failed) AppLog.warning(pkg, LOGGER, "texture-pack-deploy ${mod.name}：$reason")
                } finally { ModelConverter.remove(staging) }
            } catch (e: Exception) {
                AppLog.warning(pkg, LOGGER, "texture-pack-upgrade-error ${mod.name}：${e.message}")
            } finally {
                if (log.isNotEmpty()) AppLog.debug(pkg, "converter", "conversion-log\n" + log.toString().trim())
            }
        }
        return updated
    }

    private fun applyRefresh(snapshot: LibrarySnapshot, updateControl: Boolean = true) {
        mods = snapshot.mods
        folderScan?.cancel()
        val root = modelsRoot
        if (!storage || mods.none { it.source != null && !it.converted }) {
            unconverted = emptyList()
        } else {
            folderScan = scope.launch {
                unconverted = withContext(Dispatchers.IO) {
                    snapshot.mods.filter {
                        ensureActive()
                        Importer.pendingConversion(it, root)
                    }
                }
            }
        }
        labels = snapshot.labels
        status = snapshot.status
        if (updateControl) applyControl(snapshot.control)
        libraryReady = true
        installPcHashes()
    }

    private fun applyControl(control: JSONObject) {
        currentControl = control
        val selected = control.optJSONArray("selected")
        selectedMods = if (selected == null) emptySet() else buildSet {
            for (i in 0 until selected.length()) add(selected.optString(i))
        }
        enabled = control.optBoolean("enabled", false)
        if (!enabled || keyRequest?.let { it.game != game || it.model !in selectedMods } == true) keyRequest = null
        logLevel = control.optString("logLevel", "info").takeIf { it in Control.LOG_LEVELS } ?: "info"
        boneRefreshRequest = control.optLong("refreshBones", 0)
        boneRefreshCharacter = control.optInt("refreshBonesCharacter", 0)
        revision++
    }
    /** The PC hash database (assets/pc-hashes.json, THIRD_PARTY.md) and the device hash map shipped with the App
     *  (assets/device-hashes.json): the game reads both from the shared folder. */
    private fun installPcHashes() {
        if (pcHashesFor == game || !storage) return
        // On a thread of its own: the three files are ~28 MB, read and compared with the installed copies (1.0.4).
        val pkg = game; pcHashesFor = pkg
        Thread {
            runCatching {
                val shared = sharedModels ?: configureShared(pkg)
                val targets = gameRoots(pkg)
                var tablesChanged = false
                for ((file, what) in listOf("pc-hashes.json" to "PC hash 数据库", "device-hashes.json" to "手机 hash 表", OfflineSkeletons.FILE to "离线骨骼表")) {
                    for (target in targets) if (Control.installSharedStream(target, file) { context.assets.open(file) }) {
                        if (target == pkg) tablesChanged = true
                        AppLog.info(target, LOGGER, "shared-installed $what")
                    }
                }
                for (target in targets) Control.installShared(target, "skeleton-policy.json", OfflineSkeletons.capturePolicy(Control.shared(target)))
                val libraryChanged = shared.prepare(pkg)
                if (tablesChanged || libraryChanged) scope.launch {
                    if (game == pkg) refreshInBackground()
                }
            }.onFailure { pcHashesFor = ""; AppLog.warning(pkg, LOGGER, "shared-error hash 数据安装失败：${it.message}") }
        }.apply { name = "gibox-install-tables"; isDaemon = true }.start()
    }
    fun acceptStatus(pkg: String, snapshot: Control.Status) { if (game == pkg) status = snapshot }
    fun refreshingBones(id: Int): Boolean = boneRefreshRequest > 0 && boneRefreshCharacter == id &&
        !(status.boneRefreshRequest == boneRefreshRequest && status.boneRefreshCharacter == id && status.boneRefreshState == "complete")
    fun boneRefreshMessage(id: Int): String? {
        if (boneRefreshRequest <= 0 || boneRefreshCharacter != id) return null
        if (status.boneRefreshRequest != boneRefreshRequest || status.boneRefreshCharacter != id) return "等待游戏响应，请在图鉴打开${Characters.nameOf(id)}并停留，或在大世界切换到该角色。"
        return when (status.boneRefreshState) {
            "complete" -> "骨骼已重新采集，可重新转换对应 MOD。"
            "waiting-character" -> "请在大世界切换到${Characters.nameOf(id)}，会自动开始采集。"
            "saving" -> "骨骼已通过校验，正在保存…"
            "waiting-full-mesh" -> status.boneRefreshDetail.ifBlank { "当前只有低精度模型。请打开该角色详情或队伍预览并停留，完整模型出现后会自动采集；原骨骼库保留。" }
            else -> status.boneRefreshDetail.ifBlank { "正在重新采集并检查骨骼，未完整时会自动重试…" }
        }
    }

    fun mod(name: String): Importer.Mod? = mods.firstOrNull { it.name == name }
    /** The name shown for a mod: the one given to it, else its Mods entry name. */
    fun label(name: String): String = Labels.of(labels, name)

    /** One row of the home list: a character and its mods. */
    class Group(val id: Int, val title: String, val mods: List<Importer.Mod>)
    private fun displayGroups(mod: Importer.Mod): Set<Int> {
        val tags = mod.targets.display()
        if (tags.isEmpty()) return setOf(if (!mod.classified) mod.id else 0)
        return tags.map { t ->
            when {
                t.id != 0 -> t.id
                t.kind == "其他" || t.kind == "UI" -> Characters.LOADING
                t.kind != "角色" -> Characters.SCENE
                else -> 0
            }
        }.toSet()
    }

    fun targetLabels(mod: Importer.Mod, group: Int? = null): List<String> =
        mod.targets.display().filter { group == null || it.id == group || it.id == 0 }
            .map { t ->
                when {
                    t.id in 10000000..10001999 -> Characters.nameOf(t.id) + " · " +
                        (t.outfit.takeIf(String::isNotEmpty)?.let(Outfits.current()::label)
                            ?: "未识别衣装")
                    t.id != 0 -> Characters.nameOf(t.id)
                    else -> t.kind
                }.trimEnd(' ', '·')
            }.distinct()

    fun matchesMod(mod: Importer.Mod, text: String): Boolean =
        label(mod.name).contains(text, true) || mod.name.contains(text, true) ||
            targetLabels(mod).any { it.contains(text, true) } ||
            mod.targets.display().any { it.kind.contains(text, true) } ||
            mod.targets.kinds.any { it.contains(text, true) }

    private val groupedMods by derivedStateOf {
        val groups = sortedMapOf<Int, MutableList<Importer.Mod>>(compareBy { if (it == 0) Int.MAX_VALUE else it })
        for (mod in mods) for (id in displayGroups(mod)) groups.getOrPut(id) { mutableListOf() }.add(mod)
        groups.map { (id, list) ->
            Group(id, if (id == 0) "未分类" else Characters.nameOf(id), list.sortedBy { label(it.name).lowercase() })
        }
    }
    fun groups(): List<Group> = groupedMods
    fun group(id: Int): Group? = groups().firstOrNull { it.id == id }

    fun rename(name: String, text: String) {
        val pkg = game
        scope.launch {
            preferenceWrites.withLock {
                val updated = withContext(Dispatchers.IO) {
                    runCatching {
                        Labels.set(labelsFile, name, text)
                        AppLog.info(pkg, LOGGER, "rename $name → ${text.trim().ifEmpty { name }}")
                        Labels.read(labelsFile)
                    }
                }
                updated.fold(
                    onSuccess = {
                        labels = it
                        if (refreshJob?.isActive == true) refreshInBackground()
                    },
                    onFailure = { fail("改名", it, null) },
                )
            }
        }
    }

    fun selected(name: String): Boolean = name in selectedMods

    /**
     * The game LSPosed injects GIBox into. The installed games, narrowed to the scope ticked in LSPosed when the modern
     * service tells it (LspService); one left: that one. More than one: the one chosen on the home card (game.txt), else
     * the one injected most recently (Entry leaves GIBox/injected.txt in the game's media folder each time it loads
     * there), else the official one.
     */
    private fun detectGame(): String {
        val all = SUPPORTED_GAMES
        val found = all.filter { packageInfo(it) != null }
        availableClients = Control.GAMES.filter { it != "com.miHoYo.ys.bilibili" || it in found }
        val installed = found.ifEmpty { all }
        val scope = LspService.scope
        val candidates = (if (scope == null) installed else installed.filter { it in scope }).ifEmpty { installed }
        games = if (scope != null && candidates.size > 1) candidates else emptyList()
        readPrivate("game.txt").takeIf { it in clientChoices() }?.let { return it }
        if (candidates.size == 1) return candidates[0]
        val marks = candidates.associateWith { File(Control.shared(it), "injected.txt") }.filterValues { it.isFile }
        return marks.maxByOrNull { it.value.lastModified() }?.key ?: candidates[0]
    }
    /** The official servers stay available for configuration even before the games are installed. */
    fun clientChoices(): List<String> = availableClients
    fun chooseClient(pkg: String) {
        if (pkg !in clientChoices() || pkg == game || !libraryReady || busy != null || host.get()?.page is Screen.Pick) return
        writePrivate("game.txt", pkg)
        useGame(pkg)
        refreshInBackground()
    }
    fun viewSource() {
        try { host.get()?.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse("https://github.com/Yuanqi314/GIBox"))) }
        catch (e: Throwable) { fail("打开源代码", e, null) }
    }
    fun joinTelegramChannel() {
        val intent = Intent(Intent.ACTION_VIEW, Uri.parse("tg://resolve?domain=gibox_channel"))
        try { host.get()?.startActivity(Intent.createChooser(intent, null)) }
        catch (e: Exception) { fail("打开 Telegram 频道", e, null) }
    }
    fun chooseGame(pkg: String) {
        if (pkg !in games || pkg == game) return
        writePrivate("game.txt", pkg)
        useGame(pkg)
        refreshInBackground()
    }
    private fun useGame(pkg: String) {
        libraryReady = false
        folderScan?.cancel()
        unconverted = emptyList()
        mods = emptyList()
        selectedMods = emptySet()
        currentControl = JSONObject()
        logLevel = "info"
        game = pkg
        scope.launch(Dispatchers.IO) {
            AppLog.info(pkg, LOGGER, "game ${serverName(pkg)}（$pkg，按 LSPosed 注入自动选择）")
            runCatching { Control.retireExperiments(pkg) }
        }
    }
    fun setReplacement(on: Boolean) = savePreference("保存") { pkg ->
        Control.setEnabled(pkg, on)
        AppLog.info(pkg, "app", if (on) "model-replacement 开启" else "model-replacement 关闭")
    }
    /** Switching on a second mod of a character asks first (both, only this one, or not). */
    fun setSelected(mod: Importer.Mod, on: Boolean) {
        savePreference("保存", beforeWrite = {
            val others = if (on) enabledWith(mod.name, mod.id) else emptyList()
            if (others.isNotEmpty()) prompt = bothPrompt("同时开启多个 MOD？", "", mod.name, mod.id, others, "取消")
            others.isEmpty()
        }) { pkg ->
            if (on) enable(pkg, mod.name, emptyList())
            else {
                Control.disable(pkg, mod.name)
                AppLog.info(pkg, LOGGER, "mod-disable ${mod.name}")
            }
        }
    }
    /** Evaluated on the UI thread after earlier selection writes have applied their snapshot. */
    private fun enabledWith(name: String, id: Int): List<String> =
        if (id == 0 || Characters.isScene(id)) emptyList()
        else mods.filter { it.name != name && it.id == id && it.converted && it.name in selectedMods }.map { it.name }

    private fun enable(pkg: String, name: String, off: List<String>) {
        for (o in off) Control.disable(pkg, o)
        Control.enable(pkg, name)
        AppLog.info(pkg, LOGGER, "mod-enable $name" + if (off.isEmpty()) "" else "，同时停用 " + off.joinToString("、"))
    }
    private fun bothPrompt(title: String, lead: String, name: String, id: Int, others: List<String>, dismiss: String) = Prompt(
        title = title,
        text = lead + "${Characters.nameOf(id)} 已经开启了：${others.joinToString("、") { label(it) }}\n" +
            "同时开启多个模组可能会导致模组冲突或者不生效。",
        confirm = "全部开启", onConfirm = { savePreference("保存") { pkg -> enable(pkg, name, emptyList()) } },
        neutral = "只开这个", onNeutral = { savePreference("保存") { pkg -> enable(pkg, name, others) } },
        dismiss = dismiss,
        emphasizeNeutral = true,
    )
    internal fun variantChoices(variants: Variants, model: String): Map<String, Int> {
        val stored = variants.choices(currentControl, model)
        val live = if (!enabled || !selected(model)) null else status.liveVariables[model]
        return if (live == null) stored else stored + live
    }

    internal fun pendingVariant(model: String, variable: String): Int? =
        pendingVariants[Triple(game, model, variable)]?.value

    fun setVariable(mod: Importer.Mod, variable: String, value: Int) {
        val key = Triple(game, mod.name, variable)
        val choice = PendingVariant(value)
        pendingVariants[key] = choice
        savePreference("保存", settled = {
            if (pendingVariants[key] === choice) pendingVariants.remove(key)
        }) { pkg -> Control.setVariable(pkg, mod.name, variable, value) }
    }

    internal class KeyRequest(val game: String, val model: String, val file: Int, val section: String, val select: Int) {
        val created = android.os.SystemClock.elapsedRealtime()
        var sequence by mutableStateOf(0L)
    }
    internal var keyRequest by mutableStateOf<KeyRequest?>(null)
        private set
    internal fun pendingKey(name: String, key: ModelManifest.Key): KeyRequest? = keyRequest?.takeIf {
        it.game == game && it.model == name && it.file == key.file && it.section == key.section &&
            android.os.SystemClock.elapsedRealtime() - it.created < 16000L &&
            (it.sequence == 0L || status.keySequences[name] != it.sequence)
    }
    internal fun clearRequest(request: KeyRequest) {
        if (keyRequest === request) keyRequest = null
    }
    private fun sendKey(mod: Importer.Mod, key: ModelManifest.Key, back: Boolean = false, select: Int = -1, hold: String? = null) {
        if (!enabled && hold != "up") { notifyUser("请先开启 MOD 总开关"); return }
        if (!selected(mod.name) && hold != "up") { notifyUser("请先启用此 MOD"); return }
        val request = KeyRequest(game, mod.name, key.file, key.section, select)
        keyRequest = request
        var sent = 0L
        savePreference("按键", settled = {
            if (sent == 0L) clearRequest(request) else request.sequence = sent
        }) { pkg ->
            sent = Control.keyInput(pkg, mod.name, key.file, key.section, back, select, hold)
            val action = when {
                select >= 0 -> "select $select"
                hold != null -> "hold $hold"
                back -> "back"
                else -> "press"
            }
            AppLog.info(pkg, LOGGER, "key-$action ${mod.name} ${key.section} #$sent")
        }
    }
    fun pressKey(mod: Importer.Mod, key: ModelManifest.Key, back: Boolean = false) = sendKey(mod, key, back)
    fun selectKey(mod: Importer.Mod, key: ModelManifest.Key, index: Int) {
        if (pendingKey(mod.name, key)?.select == index) return
        val live = status.keys[mod.name]?.firstOrNull { it.file == key.file && it.section.equals(key.section, true) }
        if (index in 0 until key.directChoices(live?.choices ?: -1)) sendKey(mod, key, select = index)
    }
    fun holdKey(mod: Importer.Mod, key: ModelManifest.Key, down: Boolean) =
        sendKey(mod, key, hold = if (down) "down" else "up")
    /** Settings → 通用: the UID in the game's UI hidden (takes effect at the next game start). */
    fun hideUid(): Boolean = currentControl.optBoolean("hideUid", false)
    fun setHideUid(on: Boolean) = savePreference("保存") { pkg ->
        Control.setHideUid(pkg, on)
        AppLog.info(pkg, LOGGER, "hide-uid " + if (on) "开启（重启游戏后生效）" else "关闭")
    }
    fun gameMenu(): Boolean = currentControl.optBoolean("gameMenu", false)
    fun setGameMenu(on: Boolean) = savePreference("保存游戏内模组管理设置") { pkg ->
        Control.save(pkg, Control.load(pkg).put("gameMenu", on))
    }
    fun synthesisButton(): Boolean = currentControl.optBoolean("synthesisButton", false)
    fun setSynthesisButton(on: Boolean) = savePreference("保存随身合成台设置") { pkg -> Control.setSynthesisButton(pkg, on) }
    fun cameraFade(): String = Control.cameraFade(currentControl)
    fun setCameraFade(value: String) = savePreference("保存角色渐隐设置") { pkg -> Control.setCameraFade(pkg, value) }
    fun sceneDistance(): Int = Control.sceneDistance(currentControl)
    fun setSceneDistance(percent: Int) = savePreference("保存场景渲染距离") { pkg -> Control.setSceneDistance(pkg, percent) }
    fun loadingFit(): String = Control.loadingFit(currentControl)
    fun setLoadingFit(value: String) = savePreference("保存加载图片比例") { pkg -> Control.setLoadingFit(pkg, value) }
    /** Material experiments (debug): read back on every recomposition through `revision`. */
    fun experiment(key: String): Boolean = currentControl.optJSONObject("experiments")?.optBoolean(key, false) ?: false
    fun setExperiment(key: String, value: Any) = savePreference("保存实验设置") { pkg ->
        Control.setExperiment(pkg, key, value)
        AppLog.info(pkg, LOGGER, "experiment $key = $value")
    }
    fun hashMode(): String = Control.hashMode(currentControl)
    fun setHashMode(mode: String) = savePreference("保存 hash 模式") { pkg ->
        Control.setHashMode(pkg, mode)
        AppLog.info(pkg, LOGGER, "hash-mode $mode（重启游戏后生效）")
    }
    /** 显示替换 开/关 for a model with its own on/off switch (model.json "replaceWhen"). */
    fun setReplacing(mod: Importer.Mod, variants: Variants, on: Boolean) {
        val change = variants.switchTo(on, variantChoices(variants, mod.name))
        if (change.isNotEmpty()) savePreference("保存") { pkg -> Control.setVariables(pkg, mod.name, change) }
    }
    fun changeLogLevel(level: String) = savePreference("保存") { pkg -> Control.setLogLevel(pkg, level) }
    fun openGimiGuide() = savePreference("打开 GIMI 指南") { pkg -> Control.requestGimiGuide(pkg) }
    fun exportBones() = savePreference("保存", onSaved = {
        notifyUser("已通知游戏导出骨骼，校验未通过会自动重试")
    }) { pkg -> Control.requestBoneExport(pkg) }
    fun exportCharacterBones(id: Int) {
        if (!storage) { needStorage(); return }
        val pkg = game
        work("导出骨骼", "正在整理${Characters.nameOf(id)}的骨骼…", { _ ->
            try { SkeletonExport.write(Control.shared(pkg), id) }
            catch (e: IllegalArgumentException) {
                if (e.message?.startsWith("暂无骨骼。") == true) null else throw e
            }
        }) { file ->
            if (file == null) {
                if (pkg == game) savePreference("重新采集骨骼", onSaved = {
                    prompt = Prompt("等待采集骨骼", "请打开游戏图鉴中的${Characters.nameOf(id)}并停留数秒。采集完成后，再点一次本页的导出骨骼按钮即可分享。")
                }) { Control.requestBoneRefresh(pkg, id) }
                return@work
            }
            val uri = DocumentsContract.buildDocumentUri(DirectoryProvider.AUTHORITY, "$pkg:shared/skeleton-exports/${file.name}")
            val send = Intent(Intent.ACTION_SEND).setType("application/json").putExtra(Intent.EXTRA_STREAM, uri).apply {
                clipData = ClipData.newRawUri("骨骼表", uri); addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
            }
            try {
                host.get()?.startActivity(Intent.createChooser(send, "导出骨骼表"))
                notifyUser("已导出：${file.absolutePath}")
            } catch (e: Throwable) { fail("分享骨骼", e, null) }
        }
    }
    fun confirmBoneRefresh(id: Int) {
        if (id !in 10000000..10001999 || refreshingBones(id)) return
        if (!storage) { needStorage(); return }
        val pkg = game
        val other = if (boneRefreshCharacter != id && refreshingBones(boneRefreshCharacter))
            "当前还有${Characters.nameOf(boneRefreshCharacter)}的采集请求，确定后将改为采集本页角色。\n\n" else ""
        prompt = Prompt(
            title = "重新采集骨骼？",
            text = other + "将重新获取${Characters.nameOf(id)}的骨骼 请在图鉴中打开该角色或在大世界切换到该角色\n\n采集完成后请重新转换",
            confirm = "确定", dismiss = "取消",
            onConfirm = { if (pkg == game) savePreference("重新采集骨骼", onSaved = {
                notifyUser("已提交，请打开图鉴中的${Characters.nameOf(id)}并停留")
            }) {
                Control.requestBoneRefresh(pkg, id)
                AppLog.info(pkg, LOGGER, "bone-recapture ${Characters.nameOf(id)}（$id）：已请求重新采集骨骼")
            } },
        )
    }
    private fun savePreference(
        what: String, settled: () -> Unit = {}, beforeWrite: (() -> Boolean)? = null,
        onSaved: () -> Unit = {}, change: (String) -> Unit,
    ) {
        if (!hasStorage()) { settled(); needStorage(); return }
        val pkg = game
        scope.launch {
            try {
                startup.await()
                preferenceWrites.withLock {
                    if (beforeWrite != null && (game != pkg || !beforeWrite())) return@withLock
                    val updated = withContext(Dispatchers.IO) {
                        runCatching {
                            configureShared(pkg)
                            change(pkg)
                            Control.load(pkg)
                        }
                    }
                    if (pkg == game) updated.fold(
                        onSuccess = { applyControl(it); onSaved() },
                        onFailure = { fail(what, it, null) },
                    )
                }
            } finally {
                settled()
            }
        }
    }

    fun showConversionRecord(file: File) {
        val activity = host.get() ?: return
        activity.lifecycleScope.launch {
            val text = withContext(Dispatchers.IO) { runCatching { file.readText() } }
            if (host.get() !== activity || activity.isFinishing || prompt != null || renaming != null || busy != null) return@launch
            text.fold(
                onSuccess = { prompt = Prompt("转换记录", it) },
                onFailure = { fail("读取转换记录", it, null) },
            )
        }
    }

    // ---------------------------------------------------------------- import
    /** A .zip the system file picker returned. */
    fun importFrom(uri: Uri) {
        if (busy != null) return
        if (!storage) { needStorage(); return }
        val source = SafSource(context.contentResolver, uri, context.cacheDir)
        // A style confirmation can replay conversion. Install the source archive only once.
        var imported: File? = null
        convertJob(activate = true) { log, use3dm, review ->
            imported?.let { return@convertJob Importer.convertAuto(it, modelsRoot, boneRoot, decoder, log, use3dm, review) }
            ConversionProgress.at("正在解压 MOD", 3)
            val pending = Importer.prepare(source, modsRoot, log)
            try {
                val name = Importer.freeName(modsRoot, modelsRoot, Importer.suggestName(source.name()))
                if (ModConfig.libraryOnly(pending)) {
                    Importer.Result().apply {
                        component = name
                        notes = externalLibraries.change(name, { target -> Importer.copy(pending, target, 0) },
                            false, gameRoots(game).map(Control::shared), decoder, log)
                    }
                } else {
                    File(pending, ModTargets.FILE).delete()
                    ConversionProgress.at("正在匹配资源哈希", 10)
                    ModTargets.refresh(pending, Control.shared(game))
                    ModLibrary.setOverride(pending, "name", name)
                    ModLibrary.setOverride(pending, "id", null)
                    val installed = Importer.commit(pending, modsRoot, name)
                    imported = installed
                    Importer.convertAuto(installed, modelsRoot, boneRoot, decoder, log, use3dm, review)
                }
            } finally { Importer.discard(pending) }
        }
    }

    fun chooseCharacter(mod: Importer.Mod) {
        val source = mod.source ?: return
        val tags = (mod.targets.display() + mod.targets.candidates).map { it.id }.distinct()
        open(Screen.Pick(mod.name, mod.sourceName, null, source, tags.firstOrNull() ?: mod.id, tags))
    }

    fun clearManualCategory(mod: Importer.Mod) {
        mod.source?.let { source ->
            work("恢复自动分类", "正在保存分类…", {
                ModTargets.setManual(source, 0, "")
            }) { reloadLibrary() }
        }
    }

    /** Model INIs of a package with several schemes (relative paths); fewer than two: nothing to choose. */
    fun schemes(dir: File?): List<String> = dir?.let { Importer.schemes(it) } ?: emptyList()
    fun scheme(dir: File?): String = dir?.let { Importer.iniOverride(it) } ?: ""
    /** Another INI scheme for an imported mod: stored, and converted again if it already was. */
    fun chooseScheme(mod: Importer.Mod, rel: String) {
        val source = mod.source ?: return
        val pkg = game
        scope.launch {
            preferenceWrites.withLock {
                if (game != pkg || busy != null) return@withLock
                val changed = withContext(Dispatchers.IO) {
                    runCatching {
                        if (rel == scheme(source)) return@runCatching false
                        Importer.setScheme(source, rel)
                        AppLog.info(pkg, LOGGER, "ini-scheme ${mod.name} → " + rel.ifEmpty { "自动" })
                        true
                    }
                }
                if (pkg != game) return@withLock
                changed.fold(onSuccess = {
                    if (it) {
                        reloadLibrary()
                        if (mod.converted) reconvert(mod)
                    }
                }, onFailure = { fail("选择 INI 加载方式", it, null) })
            }
        }
    }
    fun confirm(pick: Screen.Pick, avatar: Characters.Avatar, outfit: String? = null) {
        val activity = host.get() ?: return
        val source = pick.source ?: return
        if (activity.page != pick || activity.isFinishing) return
        work("保存分类", "正在保存分类…", {
            ModTargets.setManual(source, avatar.id, outfit.orEmpty())
        }) {
            if (!activity.isFinishing && activity.page == pick) activity.finishConfirmedPick()
            reloadLibrary()
        }
    }

    fun reconvert(mod: Importer.Mod) {
        if (mod.source == null) return
        convertJob { log, use3dm, review ->
            Importer.reconvert(mod, modelsRoot, boneRoot, decoder, log, use3dm, review)
        }
    }

    private fun convertJob(activate: Boolean = false, job: (StringBuilder, Boolean, ModelConverter.BoneReview) -> Importer.Result) {
        val use3dm = !experiment("skip3dmConversion")
        val pkg = game
        val controlRevision = revision
        var snapshot: LibrarySnapshot? = null
        work("转换", "正在准备转换", { log ->
            convertShared { review ->
                try { job(log, use3dm, review).also { AppLog.debug(game, "converter", "conversion-log\n" + log.toString().trim()) } }
                catch (e: Throwable) { AppLog.debug(game, "converter", "conversion-log\n" + log.toString().trim()); throw e }
            }.also { result ->
                // The conflict decision needs a fresh library before activation. Read it
                // once on the worker and reuse it when publishing the result to Compose.
                if (result != null && result.first.component == null) {
                    val mod = result.first
                    AppLog.info(pkg, LOGGER, "converted ${mod.model.name}：${mod.summary.replace('\n', ' ')}")
                    snapshot = libraryReads.withLock { readLibrary(pkg, true) }
                }
            }
        }, conversions = 1) { converted ->
            if (converted == null) {
                reloadLibrary()
                notifyUser("已取消使用转换结果，原文件已保留")
                return@work
            }
            val (r, others) = converted
            if (r.component != null) {
                librariesChanged(others)
                if (others.isEmpty()) notifyUser("已安装公共库 ${r.component}")
                return@work
            }
            val model = r.model.name
            val summary = if (others.isEmpty()) r.summary else r.summary + "\n\n" + others.joinToString("\n")
            if (pkg != game) return@work
            refreshJob?.cancel()
            snapshot?.let { applyRefresh(it, updateControl = revision == controlRevision) }
            if (!activate) {
                prompt = Prompt("转换完成", "${label(model)}\n$summary")
                return@work
            }
            val enabled = enabledWith(model, r.id)
            if (enabled.isEmpty()) {
                savePreference("启用模组", onSaved = {
                    prompt = Prompt("导入完成", "${label(model)}\n$summary\n\n已启用")
                }) { target -> enable(target, model, emptyList()) }
            } else {
                prompt = bothPrompt("导入完成", "${label(model)}\n$summary\n\n", model, r.id, enabled, "先不开启")
            }
        }
    }
    fun confirmFolderConversion() {
        val list = unconverted
        if (busy != null || list.isEmpty()) return
        val pkg = game
        prompt = Prompt(
            title = "一键转换",
            text = "转换 Mods 文件夹中的 ${list.size} 个未转换模组？已转换的模组和启用状态将保持不变。\n\n" +
                list.joinToString("\n") { label(it.name) },
            confirm = "开始转换", dismiss = "取消",
            onConfirm = { if (pkg == game) convertBatch(list, onlyNew = true) },
        )
    }

    fun reconvertAll() {
        val list = mods.filter { it.source != null && it.converted }
        if (list.isEmpty()) { prompt = Prompt("一键重新转换", "没有可重新转换的 MOD。"); return }
        prompt = Prompt(
            title = "一键重新转换", text = "重新转换 ${list.size} 个 MOD，可能要几分钟。", confirm = "开始", dismiss = "取消",
            onConfirm = { convertBatch(list, onlyNew = false) },
        )
    }

    private fun convertBatch(list: List<Importer.Mod>, onlyNew: Boolean) {
        if (!hasStorage()) { needStorage(); return }
        val title = if (onlyNew) "一键转换" else "重新转换"
        val use3dm = !experiment("skip3dmConversion")
        val root = modelsRoot
        val bones = boneRoot
        work(title, "正在准备转换", { _ ->
            AppLog.info(game, LOGGER, "convert-batch $title ${list.size} 个 MOD")
            val failed = ArrayList<String>()
            val warnings = ArrayList<String>()
            var skipped = 0
            list.forEachIndexed { index, mod ->
                ConversionProgress.current.get()?.item(index)
                val name = label(mod.name)
                val log = StringBuilder()
                try {
                    if (onlyNew && !Importer.pendingConversion(mod, root)) {
                        skipped++
                        return@forEachIndexed
                    }
                    val (result, notes) = convertShared { review ->
                        Importer.reconvert(mod, root, bones, decoder, log, use3dm, review)
                    } ?: run { skipped++; return@forEachIndexed }
                    val errors = notes.filter { it.contains("失败") }
                    if (errors.isNotEmpty()) failed.add("$name（${errors.joinToString("；")}）")
                    if (result.summary.contains("缺少公共库")) warnings.add("$name：${result.summary}")
                } catch (e: Exception) {
                    if (e is kotlinx.coroutines.CancellationException) throw e
                    AppLog.warning(game, LOGGER, "convert-batch-error ${mod.name}：$e")
                    failed.add("$name：${e.message ?: e}")
                } finally {
                    if (log.isNotEmpty()) AppLog.debug(game, "converter", "conversion-log\n" + log.toString().trim())
                }
            }
            val summary = buildString {
                append("成功 ${list.size - failed.size - skipped} 个")
                if (skipped > 0) append("，已跳过 $skipped 个")
                if (failed.isNotEmpty()) append("，失败 ${failed.size} 个\n" + failed.joinToString("\n"))
                if (warnings.isNotEmpty()) append("\n\n" + warnings.joinToString("\n"))
            }
            AppLog.info(game, LOGGER, "convert-batch-done $summary")
            summary
        }, conversions = list.size) { summary ->
            folderScan?.cancel()
            unconverted = emptyList()
            refreshInBackground()
            prompt = Prompt("${title}完成", summary)
        }
    }
    fun outfits(id: Int): List<Outfits.Outfit> = Outfits.current().of(id)
    fun suggestedOutfit(pick: Screen.Pick, id: Int): String {
        return mod(pick.modName)?.targets?.manual?.takeIf { it.id == id }?.outfit.orEmpty()
    }
    /** "冷花幽露" for a skin's prefab, "原皮" for the original, "" for none. */
    fun outfitLabel(prefab: String): String = Outfits.current().label(prefab)

    fun confirmDeleteUnconverted() {
        if (busy != null) return
        val pkg = game
        // Snapshot the displayed library, not the asynchronous pending count. Recheck
        // every candidate under the conversion lock after the destructive confirmation.
        val candidates = mods.filter { it.source != null && !it.converted }
        prompt = Prompt(
            title = "是否要进行此操作", text = "此操作不可撤销",
            confirm = "删除", dismiss = "取消", destructive = true,
            onConfirm = {
                if (pkg != game) return@Prompt
                if (!hasStorage()) { needStorage(); return@Prompt }
                work("删除未转换模组", "正在检查并删除未转换的模组…", { _ ->
                    val removed = configureShared(pkg).deleteUnconverted(pkg, modsRoot, candidates)
                    val savedLabels = Labels.read(labelsFile)
                    for (name in removed) {
                        if (name in savedLabels) Labels.set(labelsFile, name, null)
                        if (Control.selected(pkg, name)) Control.disable(pkg, name)
                    }
                    AppLog.info(pkg, LOGGER, "mod-delete-unconverted count=${removed.size}")
                    removed.size
                }) { count ->
                    folderScan?.cancel()
                    unconverted = emptyList()
                    refreshInBackground()
                    prompt = Prompt("清理完成", if (count == 0) "没有待删除的未转换模组。" else "已删除 $count 个未转换模组。")
                }
            },
        )
    }

    fun delete(mod: Importer.Mod) {
        prompt = Prompt(
            title = "删除 ${label(mod.name)}", text = "删除这份 MOD 和它的所有转换结果？导入时选择的原文件会保留。",
            confirm = "删除", dismiss = "取消", destructive = true,
            onConfirm = {
                work("删除", "正在删除 ${label(mod.name)}…", { _ ->
                    val shared = sharedModels ?: configureShared()
                    shared.convert {
                        Control.disable(game, mod.name)
                        shared.delete(mod.name)
                        Importer.delete(mod, modelsRoot)
                        Labels.set(labelsFile, mod.name, null)
                        AppLog.info(game, LOGGER, "mod-delete ${mod.name}")
                    }
                }) {
                    host.get()?.takeIf { it.page == Screen.Detail(mod.name) }?.finish()
                    reloadLibrary()
                }
            },
        )
    }

    /** The old manual conversion (settings → 高级): explicit bone folder, ID, name and mapping. */
    fun manualConvert(src: String, bones: String, id: Int, name: String, mapping: String, variants: Boolean) {
        val dest = File(modelsRoot, name)
        if (dest.exists()) { prompt = Prompt("错误", "输出目录已经存在，请换一个模型名：$dest"); return }
        work("手动转换", "正在准备转换", { log ->
            convertShared { review ->
                val options = ModelConverter.Options().mapping(mapping).variants(variants)
                options.indexedVulkan = true
                options.review = review
                Importer.Result().apply {
                    model = ModelConverter.convert(File(src), File(bones), dest, id, options, decoder, log)
                }
            }
        }, conversions = 1) { converted ->
            if (converted == null) return@work
            val (result, failures) = converted
            val out = result.model
            val pkg = game
            scope.launch(Dispatchers.IO) { AppLog.info(pkg, "converter", "manual-convert-done $out") }
            reloadLibrary()
            prompt = Prompt("转换结束", (listOf(out.toString()) + failures).joinToString("\n"))
        }
    }

    // ---------------------------------------------------------------- system
    fun launch() {
        val intent = context.packageManager.getLaunchIntentForPackage(game)
        if (intent == null) { prompt = Prompt("错误", "没有找到游戏：$game\n（没有安装，或者在设置里选错了服务器）"); return }
        AppLog.info(game, "app", "launch $game")
        host.get()?.startActivity(intent)
    }
    fun grantStorage() {
        try {
            if (Build.VERSION.SDK_INT >= 30) host.get()?.startActivity(Intent("android.settings.MANAGE_APP_ALL_FILES_ACCESS_PERMISSION", Uri.parse("package:" + context.packageName)))
            else host.get()?.requestPermissions(arrayOf("android.permission.READ_EXTERNAL_STORAGE", "android.permission.WRITE_EXTERNAL_STORAGE"), 1)
        } catch (e: Throwable) { fail("打开权限设置", e, null) }
    }
    fun needStorage() {
        prompt = Prompt("需要文件访问权限", "转换好的模型要放进原神的目录（Android/media），游戏才读得到，需要“所有文件访问权限”。", confirm = "去授予", onConfirm = { grantStorage() }, dismiss = "取消")
    }
    private fun hasStorage(): Boolean =
        if (Build.VERSION.SDK_INT >= 30) Environment.isExternalStorageManager()
        else context.checkSelfPermission("android.permission.READ_EXTERNAL_STORAGE") == PackageManager.PERMISSION_GRANTED
    fun copy(label: String, text: String) {
        val clipboard = context.getSystemService(ClipboardManager::class.java) ?: return
        clipboard.setPrimaryClip(ClipData.newPlainText(label, text))
        if (Build.VERSION.SDK_INT < 33) notifyUser("已复制：$label")
    }
    private fun notifyUser(text: String) { notice = text }
    private fun packageInfo(pkg: String): android.content.pm.PackageInfo? = try {
        @Suppress("DEPRECATION")
        if (Build.VERSION.SDK_INT >= 33) context.packageManager.getPackageInfo(pkg, PackageManager.PackageInfoFlags.of(0))
        else context.packageManager.getPackageInfo(pkg, 0)
    } catch (_: PackageManager.NameNotFoundException) { null }
    /**
     * One system chooser for several ways of handing over the same thing (the log's share button and the folders):
     * the first intent and its alternates, each app listed once. Android 10+ merges them itself (EXTRA_ALTERNATE_INTENTS);
     * before that the apps of the alternates that do not take the first are added by hand.
     */
    private fun choose(title: String, first: Intent, alternates: List<Intent>) {
        val chooser = Intent.createChooser(first, title)
        if (alternates.isNotEmpty()) {
            if (Build.VERSION.SDK_INT >= 29) chooser.putExtra(Intent.EXTRA_ALTERNATE_INTENTS, alternates.toTypedArray())
            else {
                val pm = context.packageManager
                val seen = pm.queryIntentActivities(first, 0).map { it.activityInfo.packageName }.toMutableSet()
                val extra = alternates.flatMap { alt ->
                    pm.queryIntentActivities(alt, 0).filter { seen.add(it.activityInfo.packageName) }.map {
                        LabeledIntent(Intent(alt).setClassName(it.activityInfo.packageName, it.activityInfo.name), it.activityInfo.packageName, it.loadLabel(pm), it.iconResource)
                    }
                }
                if (extra.isNotEmpty()) chooser.putExtra(Intent.EXTRA_INITIAL_INTENTS, extra.toTypedArray())
            }
        }
        host.get()?.startActivity(chooser)
    }
    /**
     * Like the log's share button: a chooser of the apps that open a folder (VIEW with either folder MIME type file
     * managers register). Folders on shared storage go as the system's own document URI
     * (com.android.externalstorage.documents); the private Mods folder, and the shared ones again for managers that do
     * not take that URI, through GIBox's DocumentsProvider with a tree grant.
     */
    fun openFolder(folder: File) {
        if (folder != modsRoot && !storage) { needStorage(); return }
        try {
            check(folder.isDirectory || folder.mkdirs()) { "无法创建目录：$folder" }
            val types = listOf(DocumentsContract.Document.MIME_TYPE_DIR, "resource/folder")
            val views = mutableListOf<Intent>()
            DocumentPaths.externalDocumentId(folder)?.let { external ->
                val uri = DocumentsContract.buildDocumentUri("com.android.externalstorage.documents", external)
                for (mime in types) views += Intent(Intent.ACTION_VIEW).setDataAndType(uri, mime)
            }
            val id = when (folder) {
                modsRoot -> "$game:mods"
                modelsRoot -> "$game:shared/models"
                boneRoot -> "$game:shared/skeletons"
                else -> null
            }
            if (id != null) {
                val tree = DocumentsContract.buildTreeDocumentUri(DirectoryProvider.AUTHORITY, id)
                val document = DocumentsContract.buildDocumentUriUsingTree(tree, id)
                for (mime in types) views += Intent(Intent.ACTION_VIEW).apply {
                    setDataAndType(document, mime)
                    clipData = ClipData.newRawUri("GIBox 目录", tree)
                    addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION or Intent.FLAG_GRANT_PREFIX_URI_PERMISSION)
                }
            }
            check(views.isNotEmpty()) { "不支持的目录：$folder" }
            choose("打开文件夹", views.first(), views.drop(1))
        } catch (e: Throwable) { fail("打开文件夹", e, null) }
    }
    fun shareLog() {
        if (!logFile.isFile) { notifyUser("暂无日志文件"); return }
        try {
            val uri = DocumentsContract.buildDocumentUri(DirectoryProvider.AUTHORITY, "$game:shared/${logFile.name}")
            // "Open with" (VIEW) is what text editors and file managers such as MT 管理器 register for;
            // SEND adds the chat and cloud apps. Both go in one chooser, each app listed once.
            fun grant(i: Intent) = i.apply { clipData = ClipData.newRawUri("运行日志", uri); addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION) }
            val view = grant(Intent(Intent.ACTION_VIEW).setDataAndType(uri, "text/plain"))
            val send = grant(Intent(Intent.ACTION_SEND).setType("text/plain").putExtra(Intent.EXTRA_STREAM, uri))
            choose("打开运行日志", view, listOf(send))
        } catch (e: Throwable) { fail("分享日志", e, null) }
    }
    suspend fun clearLog(file: File): Boolean = runCatching {
        withContext(Dispatchers.IO) {
            for (entry in listOf(File(file.path + ".1"), file)) {
                check(!entry.exists() || entry.delete()) { "无法删除 ${entry.name}" }
            }
        }
    }.fold(onSuccess = { true }, onFailure = {
        if (it is kotlinx.coroutines.CancellationException) throw it
        fail("清空日志", it, null)
        false
    })

    // ---------------------------------------------------------------- background work, errors
    private val textureCache by lazy { File(context.cacheDir, "converted-textures") }
    private val converterPrefs = context.getSharedPreferences("converter", Context.MODE_PRIVATE)
    var textureCompression by mutableStateOf(
        converterPrefs.getInt("textureCompression", GpuTextures.DEFAULT_COMPRESSION).coerceIn(0, 100)
    )
        private set

    fun saveTextureCompression(value: Int) {
        textureCompression = value.coerceIn(0, 100)
        converterPrefs.edit().putInt("textureCompression", textureCompression).apply()
    }

    // Each conversion, including its background texture jobs, uses one consistent setting.
    private val decoder: ModelConverter.TextureDecoder get() = object : ModelConverter.TextureDecoder {
        private val rate = textureCompression
        override fun compression() = rate
        override fun cacheRoot() = textureCache
        override fun gpuAllowed() = !gameRenderingRecently()
        override fun background() {
            android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_BACKGROUND)
        }
        override fun convertFile(source: ByteArray, output: ByteArray, options: IntArray, metadata: IntArray) {
            val thread = android.os.Process.myTid()
            val priority = android.os.Process.getThreadPriority(thread)
            val lower = priority < android.os.Process.THREAD_PRIORITY_BACKGROUND
            if (lower) background()
            try {
                ConversionIO.texture(source, output, options, metadata)
            } finally {
                if (lower) android.os.Process.setThreadPriority(thread, priority)
            }
        }
        override fun availableBytes(): Long {
            val info = ActivityManager.MemoryInfo()
            val manager = context.getSystemService(ActivityManager::class.java) ?: return Runtime.getRuntime().maxMemory()
            manager.getMemoryInfo(info)
            return (info.availMem - info.threshold).coerceAtLeast(0L)
        }
        override fun decode(image: ByteArray): ByteArray = NativeBridge.decodeTexture(image)
        override fun decodeModel(image: ByteArray, linear: Boolean, colorSpace: Int): ByteArray =
            NativeBridge.decodeModelTexture(image, linear, colorSpace)
        override fun packDdsBlocks(image: ByteArray): ByteArray? = NativeBridge.compressedTexture(image)
        override fun encodeGpu(image: ByteArray, dds: Boolean, linear: Boolean, color: Int, role: Int,
                               flip: Boolean, circle: Boolean, aspect: Float, fit: Int): ByteArray? {
            if (gameRenderingRecently()) return null
            val thread = android.os.Process.myTid()
            val priority = android.os.Process.getThreadPriority(thread)
            val background = maxOf(priority, android.os.Process.THREAD_PRIORITY_BACKGROUND)
            if (background != priority) android.os.Process.setThreadPriority(thread, background)
            return try {
                NativeBridge.gpuTexture(image, dds, linear, color, role, flip, circle, aspect, fit,
                    GpuTextures.astcBlock(role, rate))
            } finally {
                if (background != priority) android.os.Process.setThreadPriority(thread, priority)
            }
        }
    }
    private var workId = 0L
    private fun <T> work(title: String, text: String, job: suspend (StringBuilder) -> T, conversions: Int = 0, done: (T) -> Unit) {
        if (busy != null) return
        val id = ++workId
        val progress = if (conversions > 0) ConversionProgress(conversions) { stage, percent ->
            scope.launch {
                if (id == workId && busy != null) busy = "$stage\n$percent%"
            }
        } else null
        busy = if (progress == null) text else "$text\n0%"
        scope.launch {
            val log = StringBuilder()
            try {
                val result = withContext(Dispatchers.IO + ConversionProgress.current.asContextElement(progress)) {
                    runCatching {
                        ConversionTextures.begin()
                        try { job(log) } finally {
                            runCatching { ConversionTextures.end(textureCache) }
                                .onFailure { AppLog.warning(game, LOGGER, "texture-cache-cleanup $it") }
                        }
                    }
                }
                if (result.isSuccess && progress != null && result.getOrNull() != null) {
                    ++workId
                    busy = (if (conversions > 1) "批量处理结束" else "转换完成") + "\n100%"
                    kotlinx.coroutines.delay(120)
                }
                result.fold(onSuccess = done, onFailure = {
                    progress?.let { p ->
                        log.append("\n失败阶段：").append(p.diagnostic())
                        AppLog.warning(game, LOGGER, "conversion-stage ${p.diagnostic()} ${it.stackTrace.firstOrNull()}")
                    }
                    fail(title, it, log)
                })
            } finally {
                busy = null
            }
        }
    }
    fun fail(what: String, e: Throwable, log: StringBuilder?) {
        AppLog.error(game, LOGGER, "action-error ${what}失败：$e")
        val details = if (log != null && log.isNotEmpty()) "\n\n" + log.toString().trim() else ""
        prompt = Prompt("错误", "${what}失败：${e.message ?: e.toString()}$details\n\n日志文件：$logFile")
    }
    private fun readPrivate(name: String): String = try { File(context.filesDir, name).readText().trim() } catch (e: Exception) { "" }
    private fun writePrivate(name: String, value: String) { try { File(context.filesDir, name).writeText(value) } catch (e: Exception) { } }
}

/** "茜特菈莉 · 10000107" ("申鹤 · 冷花幽露 · 10000063" for a skin's mod), or what is missing. */
fun who(mod: Importer.Mod): String = when {
    mod.id != 0 -> Characters.nameOf(mod.id) + (if (mod.outfit.isEmpty()) "" else " · " + Outfits.current().label(mod.outfit)) + " · " + mod.id
    else -> "未分类"
}
fun serverName(pkg: String): String = when (pkg) { "com.miHoYo.Yuanshen" -> "国服"; "com.miHoYo.GenshinImpact" -> "国际服"; else -> "国服 · B 服" }
