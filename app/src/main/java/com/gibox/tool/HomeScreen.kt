package com.gibox.tool

import android.os.Build
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.consumeWindowInsets
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.MutableState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.graphics.ColorFilter
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.unit.dp
import com.itos.coui.effect.CouiFloatingRenderer
import com.itos.coui.effect.couiButtonFeedback
import com.itos.coui.floatingactionbutton.CouiFabColor
import com.itos.coui.floatingactionbutton.CouiFabDefaults
import com.itos.coui.floatingactionbutton.Fab
import com.itos.coui.icons.CouiIcons
import com.itos.coui.layout.Divider
import com.itos.coui.layout.Footer
import com.itos.coui.layout.Group
import com.itos.coui.scroll.rememberCouiOverscrollEffect
import com.itos.coui.segmentbutton.SegmentedControl
import com.itos.coui.text.CouiTextKind
import com.itos.coui.text.Text
import com.itos.coui.theme.CouiTheme

private val categories = listOf("角色 MOD", "场景 MOD", "其他")

@Composable
internal fun ModManagementScreen(
    state: AppState,
    openFeature: ((Feature) -> Unit)? = null,
    searchState: MutableState<Boolean> = rememberSaveable { mutableStateOf(false) },
    pickZip: (() -> Unit)? = null,
) {
    var category by rememberSaveable { mutableIntStateOf(0) }
    var searching by searchState
    var query by rememberSaveable { mutableStateOf("") }
    val listState = rememberLazyListState()
    val searchList = rememberLazyListState()
    val selectCategory: (Int) -> Unit = {
        if (category != it) {
            listState.requestScrollToItem(0)
            category = it
        }
    }
    val groups = state.groups()
    val filter = query.trim()
    val results = remember(groups, searching, filter, category) {
        groups.filter { group ->
            if (searching) filter.isNotEmpty() && (group.title.contains(filter, true) || group.id.toString().contains(filter) || group.mods.any { state.matchesMod(it, filter) })
            else category == when {
                Characters.isLoading(group.id) -> 2
                Characters.isScene(group.id) -> 1
                else -> 0
            }
        }
    }
    val flatMods = remember(results) { results.flatMap { it.mods }.distinctBy { it.name } }
    val home = openFeature != null
    val showFloatingImport = pickZip != null && state.libraryReady && !searching
    Page("模组管理", toolbar = {
        SearchToolbar("模组管理", if (home) "搜索功能、模组、角色或衣装" else "搜索模组、分类、角色或衣装", query, { query = it }, searching, {
            searching = it
            if (!it) query = ""
        }, back = if (home) null else state::back,
            leadingAction = if (home) ({ ToolbarAction(Glyph.Log, "运行日志") { state.open(Screen.Log) } }) else null)
    }, floatingActionButton = if (showFloatingImport) ({
        ImportModButton(Modifier.align(Alignment.BottomEnd).padding(16.dp)) {
            if (state.storage) pickZip() else state.needStorage()
        }
    }) else null
    ) { padding ->
        LazyColumn(Modifier.fillMaxSize().consumeWindowInsets(padding),
            contentPadding = PaddingValues(
                top = padding.calculateTopPadding(),
                bottom = padding.calculateBottomPadding() + if (showFloatingImport) 80.dp else 8.dp,
            ),
            state = if (searching) searchList else listState,
            overscrollEffect = rememberCouiOverscrollEffect(),
        ) {
            if (home && !searching) item(key = "activation") { ModuleActivation(state) }
            if (searching && openFeature != null) item(key = "features") {
                FeatureResults(state, query) { feature ->
                    searching = false
                    query = ""
                    if (feature.page == Screen.Home || feature.page == Screen.Mods) listState.requestScrollToItem(0)
                    openFeature(feature)
                }
            }
            if (!searching) {
                item {
                    Group {
                        ToggleRow("全局模型替换", state.enabled,
                            if (state.enabled) "在游戏里替换已启用的 MOD" else "在游戏里显示原模型",
                            enabled = state.libraryReady, change = state::setReplacement)
                        Divider()
                        ActionRow("刷新", click = state::refreshInBackground)
                        Divider()
                        ActionRow("第三方公共库", showNext = true) { state.open(Screen.ExternalLibraries) }
                    }
                }
                item {
                    if (Build.VERSION.SDK_INT >= 34) {
                        SegmentedControl(modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 12.dp),
                            labels = categories, selectedIndex = category, onSelected = selectCategory)
                    } else Group {
                        ChoiceRow("MOD 分类", category, categories.mapIndexed { i, label -> i to label }, change = selectCategory)
                    }
                }
            }
            if (!state.libraryReady) item { Footer(text = "正在读取模组…") }
            if (state.libraryReady && results.isEmpty() && (!searching || query.isNotBlank())) item {
                Footer(text = when {
                    searching && query.isNotBlank() -> "没有找到“${query.trim()}”"
                    category == 2 -> "还没有加载图片、头像、名片或其他 MOD。"
                    category == 1 -> "还没有 NPC、怪物、武器或风之翼 MOD。"
                    else -> "还没有角色 MOD。点右下角的加号，选择 MOD 的 .zip 压缩包。"
                })
            }
            if (!searching && category != 0) {
                items(flatMods, key = { it.name }) { mod -> Group { ModRow(state, mod) } }
            } else items(results, key = { it.id }) { group ->
                Group {
                    ActionRow(group.title, showNext = true, trailing = {
                        Text(text = "${group.mods.size} 个", kind = CouiTextKind.ItemValue, color = CouiTheme.colorScheme.onSurfaceVariant)
                    }) { state.open(Screen.Character(group.id)) }
                }
            }
        }
    }
}

@Composable
internal fun ImportModButton(modifier: Modifier = Modifier, click: () -> Unit) {
    val dark = CouiTheme.isDark
    val color = CouiFabDefaults.containerColor(CouiFabColor.InfraredRemote, dark)
    val shape = CouiFabDefaults.circleShape
    val icon: @Composable () -> Unit = {
        Image(CouiIcons.Outlined.Add, "导入 MOD", Modifier.size(24.dp),
            colorFilter = ColorFilter.tint(CouiFabDefaults.contentColor))
    }
    if (Build.VERSION.SDK_INT >= 34) {
        val renderer = remember { runCatching { CouiFloatingRenderer.standalone() }.getOrNull() }
        if (renderer != null) {
            val material = remember(color, dark) { CouiFabDefaults.material(color, dark) }
            Fab(modifier = modifier, renderer = renderer, onClick = click,
                shape = shape, material = material, content = icon)
            return
        }
    }
    val interaction = remember { MutableInteractionSource() }
    Box(modifier.size(56.dp).shadow(6.dp, shape).clip(shape).background(color)
        .couiButtonFeedback(interactionSource = interaction)
        .clickable(interaction, indication = null, role = Role.Button, onClick = click),
        contentAlignment = Alignment.Center, content = { icon() })
}
