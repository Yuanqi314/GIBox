package com.gibox.tool

import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.structuralEqualityPolicy
import androidx.compose.runtime.getValue
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import com.itos.coui.dialog.CouiDialogDefaults
import com.itos.coui.layout.Divider
import com.itos.coui.layout.Footer
import com.itos.coui.layout.Group
import java.io.File
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.withContext

private data class ModDetails(
    val manifest: ModelManifest?,
    val variants: Variants?,
    val variableNames: List<String>,
    val showReplacing: Boolean,
    val schemes: List<Pair<String, String>>,
    val scheme: String,
    val record: File?,
)

@Composable
internal fun DetailScreen(state: AppState, name: String, active: Boolean) {
    val mod = state.mod(name)
    val revision = state.revision
    val pkg = state.game
    val model = mod?.model
    val source = mod?.source
    val details by produceState<ModDetails?>(null, mod, pkg) {
        value = withContext(Dispatchers.IO) {
            val manifest = model?.let { runCatching { ModelManifest.readForControls(it) }.getOrNull() }
            // The list of controls only changes with the manifest. Avoid expanding every
            // preset into temporary lists on the UI thread for each status update.
            val variants = manifest?.takeUnless { it.driven }?.let(Variants::fromManifest)
            val keyVariables = mutableSetOf<String>()
            if (manifest != null && variants != null && variants.values.isNotEmpty()) {
                for (key in manifest.keys) if (key.file == manifest.mainKeyFile) {
                    for (preset in key.presets) keyVariables.addAll(preset.values.keys)
                }
            }
            val variableNames = variants?.values?.keys?.filterNot { variants.hidden(it) || it in keyVariables }.orEmpty()
            val showReplacing = variants?.hasSwitch() == true && manifest?.replaceVars.orEmpty().none { it in keyVariables }
            val schemes = state.schemes(source)
            ModDetails(
                manifest = manifest,
                variants = variants?.takeIf { showReplacing || variableNames.isNotEmpty() },
                variableNames = variableNames,
                showReplacing = showReplacing,
                schemes = if (schemes.size < 2) emptyList() else
                    listOf("" to "按 PC 规则加载") + schemes.map { it to schemeLabel(it, schemes) },
                scheme = state.scheme(source),
                record = model?.let { File(it, "conversion.log") }?.takeIf { it.isFile },
            )
        }
    }
    val modelDetails = details
    val manifest = modelDetails?.manifest
    val keys = manifest?.keys.orEmpty()
    val modEnabled = mod?.converted == true && state.selected(name)
    val steps = remember(revision) { state.experiment("keySteps") }
    val showKeyPanel = mod?.converted == true && keys.isNotEmpty()
    val request = state.keyRequest?.takeIf { it.game == pkg && it.model == name }
    val sequence = request?.sequence ?: 0L
    val needsStatus = request != null || (state.enabled && (showKeyPanel || modelDetails?.variants != null))
    if (active && modEnabled && needsStatus) LaunchedEffect(pkg, name, request, sequence) {
        while (isActive) {
            val readAt = android.os.SystemClock.elapsedRealtime()
            val status = withContext(Dispatchers.IO) { Control.status(Control.shared(pkg), name, sequence) }
            state.acceptStatus(pkg, status)
            // A paused detail page does not poll. Check the first snapshot
            // after resuming before timing out a press made before the pause.
            if (request != null && sequence > 0 && state.keyRequest === request &&
                readAt - request.created >= 16_000L && status.keySequences[name] != sequence) {
                state.notice = "未收到游戏回执，请确认游戏正在运行"
                state.clearRequest(request)
            }
            delay(500)
        }
    }

    PreferencePage(state.label(name), state::back) {
        if (mod == null) {
            Footer(text = if (state.libraryReady) "这个 MOD 已不存在" else "正在读取模组…")
            return@PreferencePage
        }
        Group(title = "状态") {
            ToggleRow("启用", modEnabled,
                if (mod.converted) state.targetLabels(mod).joinToString("、").ifBlank { who(mod) } else "尚未转换",
                enabled = mod.converted) { state.setSelected(mod, it) }
        }
        Group(title = "名称") {
            ActionRow("重命名", state.label(mod.name), Glyph.Edit, showNext = true) { state.renaming = mod.name }
        }
        if (source != null) {
            Group(title = "分类") {
                ActionRow("编辑分类", state.targetLabels(mod).joinToString("、").ifBlank { "未分类" },
                    showNext = true) { state.chooseCharacter(mod) }
                if (mod.targets.manual != null) {
                    Divider()
                    ActionRow("恢复自动分类") { state.clearManualCategory(mod) }
                }
                val candidates = mod.targets.candidates.mapNotNull { t ->
                    if (t.id in 10000000..10001999) {
                        listOf(Characters.nameOf(t.id), Outfits.current().label(t.outfit))
                            .filter(String::isNotEmpty).joinToString(" · ")
                    } else t.kind.takeIf(String::isNotEmpty)
                }.distinct()
                if (candidates.isNotEmpty()) Footer(text = "候选目标 ${candidates.joinToString("、")}")
                Divider()
                ActionRow(if (mod.converted) "重新转换" else "转换", "mod修改后需重新转换") { state.reconvert(mod) }
            }
            if (modelDetails != null && modelDetails.schemes.size > 1) Group(title = "INI 冲突管理") {
                ChoiceRow("加载方式", modelDetails.scheme, modelDetails.schemes,
                    "默认加载全部启用的 INI。模型冲突时可单选，辅助配置保留") { state.chooseScheme(mod, it) }
            }
        }
        val variants = modelDetails?.variants
        if (variants != null) {
            val choices by remember(variants, name, revision) {
                derivedStateOf(structuralEqualityPolicy()) { state.variantChoices(variants, name) }
            }
            val names = modelDetails.variableNames
            val showReplacing = modelDetails.showReplacing
            Group(title = "款式") {
                if (showReplacing) {
                    ToggleRow("显示替换", variants.replacing(choices)) {
                        state.setReplacing(mod, variants, it)
                    }
                }
                names.forEachIndexed { i, variable ->
                    if (i != 0 || showReplacing) Divider()
                    val values = variants.values[variable].orEmpty()
                    val selectedValue = state.pendingVariant(name, variable) ?: choices.getValue(variable)
                    if (Characters.isLoading(mod.id) && variable == "\$skip_ui") {
                        ChoiceRow("隐藏加载提示", selectedValue, values.map { it to if (it == 1) "开" else "关" }) {
                            state.setVariable(mod, variable, it)
                        }
                    } else {
                        NumberedChips(variable.removePrefix("$"), values, selectedValue) {
                            state.setVariable(mod, variable, it)
                        }
                    }
                }
            }
        }
        if (showKeyPanel && manifest != null) KeyPanel(state, mod, manifest, steps, modEnabled && state.enabled)
        Group(title = "其他") {
            val record = modelDetails?.record
            if (record != null) {
                ActionRow("转换记录", "部件、骨骼、款式变量", showNext = true) {
                    state.showConversionRecord(record)
                }
                Divider()
            }
            ActionRow(
                "删除", if (source != null) "删除原 Mod 和已转换的模型" else "删除转换完成的模型",
                Glyph.Delete, titleColor = CouiDialogDefaults.themeColors().destructive,
            ) {
                state.delete(mod)
            }
        }
        if (source == null) Footer(text = "手动转换的模型不保存源文件 如需再次转换请重新导入")
    }
}
