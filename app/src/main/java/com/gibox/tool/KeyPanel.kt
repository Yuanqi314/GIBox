package com.gibox.tool

import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.runtime.Composable
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.structuralEqualityPolicy
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.ui.Modifier
import androidx.compose.ui.input.pointer.pointerInput
import com.itos.coui.layout.Divider
import com.itos.coui.layout.Group

/** A row of the key panel: one key, or activate keys that set the same variables (a MOD's own "1 2 3" keys). */
private sealed interface KeyRow
private class Single(val index: Int, val key: ModelManifest.Key) : KeyRow
private class Choice(val members: List<Pair<Int, ModelManifest.Key>>) : KeyRow

/** Activate keys that only assign plain values to the same variables become one row of choices; everything else one row each. */
private fun keyRows(keys: List<ModelManifest.Key>): List<KeyRow> {
    fun plain(k: ModelManifest.Key) = k.type == "activate" && k.presets.size == 1 && !k.presets[0].special && k.presets[0].values.isNotEmpty()
    val groups = keys.withIndex().filter { plain(it.value) }.groupBy { it.value.presets[0].values.keys.sorted().joinToString(",") }
    val out = ArrayList<KeyRow>(); val done = HashSet<String>()
    keys.forEachIndexed { i, k ->
        val group = if (plain(k)) k.presets[0].values.keys.sorted().joinToString(",") else null
        val members = group?.let { groups[it] }
        if (group != null && members != null && members.size > 1) { if (done.add(group)) out.add(Choice(members.map { it.index to it.value })) }
        else out.add(Single(i, k))
    }
    return out
}

/** The section without its "Key" prefix: KeySwapHair → SwapHair. */
private fun keyName(k: ModelManifest.Key) = k.section.drop(3).trim('_', ' ', '.').ifEmpty { k.section }
/** key = values as a label: ctrl alt 1 → CTRL+ALT+1, VK_UP → UP; no_modifiers and the like are left out. */
private fun bindLabel(k: ModelManifest.Key): String = k.binds.firstOrNull()?.split(' ', '\t')
    ?.filter { it.isNotBlank() && !it.lowercase().startsWith("no_") }
    ?.joinToString("+") { it.uppercase().removePrefix("VK_") }.orEmpty()
private fun keyLine(k: ModelManifest.Key, what: String) = listOfNotNull(bindLabel(k).takeIf { it.isNotEmpty() }?.let { "按键 $it" }, what.takeIf { it.isNotEmpty() }).joinToString(" · ")

/**
 * The MOD's own [Key] sections as a switch panel, the way 3DMigoto runs them on PC (the logic core in the game executes
 * each key: its conditions, run lists, transitions):
 * - a cycle: its presets as chips, chosen directly ("select", activated exactly as stepping to that preset would);
 *   上一个 / 下一个 as on PC only with the debug switch 逐个切换按钮 (steps); a cycle whose presets carry a condition or a
 *   run (choosing one directly could differ from reaching it on PC) only steps, so it always has them;
 * - activate keys that set the same variables (a MOD's own 1 2 3 keys): one row of choices; any other activate key: a press;
 * - toggle and hold: switches.
 * Which preset / choice / switch is on comes from the game (status.json "keys", 3DMigoto's smart cycle resync).
 */
@Composable
internal fun KeyPanel(state: AppState, mod: Importer.Mod, manifest: ModelManifest, steps: Boolean) {
    val keys = manifest.keys
    val states by remember(state, mod.name) {
        derivedStateOf(structuralEqualityPolicy()) { state.status.keys[mod.name] }
    }
    fun keyState(index: Int, key: ModelManifest.Key) =
        states?.firstOrNull { it.file == key.file && it.section.equals(key.section, ignoreCase = true) }
            ?: states?.getOrNull(index)?.takeIf { it.file < 0 && it.section == key.section }
    // Polls change the highlighted preset only. The set and order of controls
    // come from the package, including when a status file expires or is replaced.
    val cycles = remember(keys) { keys.withIndex().filter { it.value.selectable() } }
    if (cycles.isNotEmpty()) Group(title = "数字款式") {
        cycles.forEachIndexed { row, (index, key) ->
            if (row != 0) Divider()
            NumberedChips(
                keyName(key), key.presets.indices.toList(), keyState(index, key)?.current,
                summary = keyLine(key, if (key.guarded) "受原 INI 条件控制" else "").ifEmpty { null },
            ) { state.selectKey(mod, key, it) }
        }
    }
    val rows = remember(keys, steps) {
        keyRows(keys).filterNot { it is Single && it.key.selectable() && !steps }
    }
    Group(title = "按键切换") {
        ActionRow(when {
            states == null -> "等待游戏读取 MOD 按键"
            else -> "按 MOD 自带规则切换"
        })
        rows.forEach { row ->
            Divider()
            when (row) {
                is Choice -> {
                    val title = row.members.first().second.presets[0].values.keys.sorted().joinToString("、") { it.removePrefix("$") }
                    val selected = row.members.firstOrNull { (i, key) -> keyState(i, key)?.matches == true }?.first
                    ChoiceRow(title, selected, row.members.map { (i, key) -> i to bindLabel(key).ifEmpty { keyName(key) } }) { i ->
                        state.pressKey(mod, row.members.first { it.first == i }.second)
                    }
                }
                is Single -> {
                    val key = row.key
                    val snapshot = keyState(row.index, key)
                    when (key.type) {
                        "toggle" -> ToggleRow(keyName(key), snapshot?.active == true, keyLine(key, "开关")) { state.pressKey(mod, key) }
                        "hold" -> {
                            val press by rememberUpdatedState<(Boolean) -> Unit> { state.holdKey(mod, key, it) }
                            ActionRow(keyName(key), keyLine(key, if (snapshot?.active == true) "已按住" else "按住"),
                                modifier = Modifier.pointerInput(mod.name, key.file, key.section) {
                                    detectTapGestures(onPress = {
                                        press(true)
                                        try { tryAwaitRelease() } finally { press(false) }
                                    })
                                })
                        }
                        "cycle" -> {
                            if (key.selectable()) ActionRow(keyName(key), keyLine(key, "逐个切换"))
                            else ActionRow(keyName(key), keyLine(key, "只能逐个切" +
                                if (snapshot != null && snapshot.current >= 0) "，当前 ${snapshot.current}" else ""))
                            if (steps || !key.selectable()) {
                                if (key.back) ActionRow("上一个") { state.pressKey(mod, key, back = true) }
                                ActionRow("下一个") { state.pressKey(mod, key) }
                            }
                        }
                        else -> ActionRow(keyName(key), keyLine(key, if (snapshot?.matches == true) "已生效" else "").ifEmpty { null }) {
                            state.pressKey(mod, key)
                        }
                    }
                }
            }
        }
    }
}
