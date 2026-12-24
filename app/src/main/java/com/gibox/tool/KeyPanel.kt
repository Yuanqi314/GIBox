package com.gibox.tool

import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.widthIn
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.unit.dp
import com.itos.coui.effect.couiButtonFeedback
import com.itos.coui.menu.couiMenuAnchor
import com.itos.coui.menu.rememberCouiMenuAnchor
import com.itos.coui.text.CouiTextKind
import com.itos.coui.text.Text
import com.itos.coui.theme.CouiTheme
import kotlinx.coroutines.delay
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

// Preserve negative modifiers in the identity even when the display label omits them.
private fun shortcut(key: ModelManifest.Key) = key.binds.firstOrNull().orEmpty()
    .lowercase().split(' ', '\t').filter(String::isNotEmpty).distinct().sorted()

@Composable
private fun KeyAction(label: String, modifier: Modifier = Modifier, click: () -> Unit) {
    val source = remember { MutableInteractionSource() }
    Text(text = label, kind = CouiTextKind.ItemValue, color = CouiTheme.colorScheme.accent,
        modifier = modifier.couiButtonFeedback(interactionSource = source)
            .clickable(source, null, role = Role.Button, onClick = click)
            .padding(horizontal = 8.dp, vertical = 10.dp))
}

@Composable
private fun ShortcutMenu(keys: List<ModelManifest.Key>, press: (ModelManifest.Key) -> Unit) {
    val options = remember(keys) {
        keys.filter { it.type != "hold" && bindLabel(it).isNotEmpty() }
            .sortedByDescending { it.controlsGuards }
            .groupBy(::shortcut).values.map { group ->
                val entry = group.first()
                entry to if (group.size == 1) "${keyName(entry)} · ${bindLabel(entry)}" else bindLabel(entry)
            }
    }
    if (options.isEmpty()) return
    val anchor = rememberCouiMenuAnchor()
    var open by remember { mutableStateOf(false) }
    Box {
        KeyAction("触发快捷键", Modifier.couiMenuAnchor(anchor)) { anchor.open { open = true } }
        ChoiceMenu(open, { open = false }, null, options, anchor) {
            open = false
            press(it)
        }
    }
}

@Composable
private fun keyFeedback(state: AppState, name: String): String? {
    val request = state.keyRequest?.takeIf { it.model == name && it.game == state.game } ?: return null
    val seq = request.sequence
    val result = if (seq > 0 && state.status.keySequences[name] == seq) state.status.keyResults[name] else null
    if (result != null) LaunchedEffect(request, seq, result) {
        delay(1800L)
        state.clearRequest(request)
    }
    return when (result) {
        "applied" -> "已执行"
        "blocked" -> "当前不满足 MOD 的切换条件"
        "expired" -> "按键已过期，请重新操作"
        "rejected" -> "当前按键不可执行"
        else -> if (seq == 0L) "正在发送…" else "等待游戏响应…"
    }
}

@Composable
private fun CycleRow(state: AppState, mod: Importer.Mod, entry: ModelManifest.Key,
                     snapshot: Control.KeyState?, steps: Boolean) {
    val count = entry.directChoices(snapshot?.choices ?: -1)
    val title = keyName(entry)
    val current = snapshot?.current?.takeIf { it >= 0 }
    val pending = state.pendingKey(mod.name, entry)?.takeIf { it.select >= 0 }
    val summary = keyLine(entry, when {
        pending != null -> "正在切换到 ${pending.select}"
        snapshot?.available == 0 -> "条件未满足"
        count < 2 && current != null -> "当前 $current"
        else -> ""
    }).ifEmpty { null }
    if (count < 2) {
        ActionRow(title, summary, trailing = {
            Row {
                if (entry.back) KeyAction("上一个") { state.pressKey(mod, entry, true) }
                KeyAction(if (count == 1) "触发" else "下一个") { state.pressKey(mod, entry) }
            }
        })
    } else {
        val items = remember(count, steps, entry.back) {
            buildList {
                addAll(0 until count)
                if (steps && entry.back) add(-2)
                if (steps) add(-1)
            }
        }
        ActionRow(title, summary, trailing = {
            NumberedChipStrip(
                items, ModelManifest.Key.selectedChoice(snapshot?.current, count),
                Modifier.widthIn(max = 184.dp), 0.dp,
                label = { when (it) { -2 -> "上一个"; -1 -> "下一个"; else -> it.toString() } },
            ) { index ->
                if (index < 0) state.pressKey(mod, entry, index == -2)
                else state.selectKey(mod, entry, index)
            }
        })
    }
}

@Composable
internal fun KeyPanel(state: AppState, mod: Importer.Mod, manifest: ModelManifest, steps: Boolean, enabled: Boolean) {
    val keys = manifest.keys
    val states by remember(state, mod.name, enabled) {
        derivedStateOf(structuralEqualityPolicy()) { if (enabled) state.status.keys[mod.name] else null }
    }
    val snapshots = remember(states, keys) {
        val named = states.orEmpty().associateBy { it.file to it.section.lowercase() }
        keys.mapIndexed { i, k -> named[k.file to k.section.lowercase()]
            ?: states?.getOrNull(i)?.takeIf { it.file < 0 && it.section == k.section } }
    }
    val rows = remember(keys) { keyRows(keys) }
    var more by rememberSaveable(state.game, mod.name) { mutableStateOf(false) }
    val primary = remember(rows, snapshots) {
        // Do not remove a held control from composition when an INI guard changes.
        val (holds, other) = rows.partition { it is Single && it.key.type == "hold" }
        val (switches, rest) = other.partition { it is Single && it.key.controlsGuards }
        val available = rest.filterNot { it is Single && snapshots[it.index]?.available == 0 }
        val (ready, unknown) = available.partition { it !is Single || snapshots[it.index]?.available == 1 }
        (holds + switches + ready + unknown).take(4)
    }
    val shown = if (more) primary + rows.filterNot { it in primary } else primary
    val feedback = if (enabled) keyFeedback(state, mod.name) else "启用 MOD 后可操作"
    Group(title = "数字切换", footer = feedback, headerActions = {
        ShortcutMenu(keys) { state.pressKey(mod, it) }
    }) {
        shown.forEachIndexed { i, row ->
            if (i != 0) Divider()
            key(row) {
                when (row) {
                    is Choice -> {
                        val title = row.members.first().second.presets[0].values.keys.sorted().joinToString("、") { it.removePrefix("$") }
                        val selected = row.members.firstOrNull { snapshots[it.first]?.matches == true }?.first
                        ChoiceRow(title, selected, row.members.map { (id, k) -> id to bindLabel(k).ifEmpty { keyName(k) } }) {
                            state.pressKey(mod, keys[it])
                        }
                    }
                    is Single -> {
                        val entry = row.key
                        val snapshot = snapshots[row.index]
                        when (entry.type) {
                            "cycle" -> CycleRow(state, mod, entry, snapshot, steps)
                            "toggle" -> ToggleRow(keyName(entry), snapshot?.active == true, keyLine(entry, "")) {
                                state.pressKey(mod, entry)
                            }
                            "hold" -> {
                                val press by rememberUpdatedState<(Boolean) -> Unit> { state.holdKey(mod, entry, it) }
                                ActionRow(keyName(entry), keyLine(entry, if (snapshot?.active == true) "已按住" else "按住"),
                                    modifier = Modifier.pointerInput(mod.name, entry.file, entry.section) {
                                        detectTapGestures(onPress = {
                                            press(true)
                                            try { tryAwaitRelease() } finally { press(false) }
                                        })
                                    })
                            }
                            else -> ActionRow(keyName(entry), keyLine(entry, if (snapshot?.matches == true) "已生效" else "").ifEmpty { null }) {
                                state.pressKey(mod, entry)
                            }
                        }
                    }
                }
            }
        }
        if (primary.size < rows.size) {
            if (shown.isNotEmpty()) Divider()
            ActionRow(if (more) "收起" else "更多控制", if (shown.isEmpty()) "当前没有满足条件的按键" else null) { more = !more }
        }
    }
}
