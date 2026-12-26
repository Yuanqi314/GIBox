package com.gibox.tool

import android.annotation.SuppressLint
import android.app.Activity
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.Shader
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.graphics.drawable.GradientDrawable
import android.os.Handler
import android.os.Looper
import android.text.TextUtils
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.WindowInsets
import android.widget.*
import java.lang.ref.WeakReference
import java.text.SimpleDateFormat
import java.util.*
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.ThreadPoolExecutor
import java.util.concurrent.TimeUnit
import kotlin.math.roundToInt

/** A non-focusable child of the game window. Android routes only touches inside
 * this window to us, leaving the game's input callback and INI menus intact. */
internal class GameMenu private constructor(private val activity: Activity, private val apk: String) {
    companion object {
        private val windows = WeakHashMap<Activity, WeakReference<GameMenu>>()
        private const val MATCH = -1
        private const val WRAP = -2
        private const val DEFAULT_SCALE = 0.90f
        private const val WHITE = -0x70803
        private val muted = 0xffb0b2b6.toInt()
        private val accent = 0xff72b8ff.toInt()
        private val line = 0x806e6e80.toInt()
        private val subtle = 0x302f4055
        private val selected = 0x604296fa
        private val enabledColor = 0xff86ddb1.toInt()
        private fun worker() = ThreadPoolExecutor(0, 1, 6, TimeUnit.SECONDS, LinkedBlockingQueue()) {
            Thread(it, "GIBox-menu").apply { isDaemon = true }
        }
        private val controls by lazy { worker() }

        @JvmStatic fun install(activity: Activity, apk: String) {
            if (activity.isDestroyed || windows[activity]?.get() != null) return
            val menu = GameMenu(activity, apk)
            windows[activity] = WeakReference(menu)
            menu.attach()
        }
    }

    private val decor = activity.window.decorView
    private val main = Handler(Looper.getMainLooper())
    private val data = GameMenuData(activity.packageName)
    private val popup = PopupWindow(activity).apply {
        isFocusable = false
        isTouchable = true
        isOutsideTouchable = false
        isTouchModal = false
        setIsLaidOutInScreen(true)
        animationStyle = 0
        setBackgroundDrawable(ColorDrawable(Color.TRANSPARENT))
    }
    private var unit = 1f
    private var left = 0
    private var top = 0
    private var width = 0
    private var height = 0
    private var xRatio = 0.03f
    private var yRatio = 0.31f
    private var open = false
    @Volatile private var revision = 0
    private var group: Int? = null
    private var focus: String? = null
    private var panel: Panel? = null
    private val menuPrefs by lazy { activity.getSharedPreferences("gibox_game_menu", Activity.MODE_PRIVATE) }
    private fun px(n: Int) = (unit * n).roundToInt().coerceAtLeast(1)

    private fun attach() {
        val listener = View.OnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> resize() }
        val focusListener = android.view.ViewTreeObserver.OnWindowFocusChangeListener {
            if (!it) panel?.releaseHold()
        }
        decor.viewTreeObserver.addOnWindowFocusChangeListener(focusListener)
        decor.addOnLayoutChangeListener(listener)
        decor.addOnAttachStateChangeListener(object : View.OnAttachStateChangeListener {
            override fun onViewAttachedToWindow(v: View) = resize()
            override fun onViewDetachedFromWindow(v: View) {
                decor.viewTreeObserver.removeOnWindowFocusChangeListener(focusListener)
                decor.removeOnLayoutChangeListener(listener)
                decor.removeOnAttachStateChangeListener(this)
                windows.remove(activity)
                dismiss()
            }
        })
        decor.post { resize() }
    }

    private fun resize() {
        if (!decor.isAttachedToWindow || activity.isDestroyed || activity.isFinishing) return
        val safe = decor.rootWindowInsets?.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
        val pos = IntArray(2)
        decor.getLocationOnScreen(pos)
        val x = pos[0] + (safe?.left ?: 0)
        val y = pos[1] + (safe?.top ?: 0)
        val w = decor.width - (safe?.left ?: 0) - (safe?.right ?: 0)
        val h = decor.height - (safe?.top ?: 0) - (safe?.bottom ?: 0)
        if (w <= 0 || h <= 0 || (popup.isShowing && w == width && h == height && x == left && y == top)) return
        left = x; top = y; width = w; height = h
        unit = minOf(decor.resources.displayMetrics.density, minOf(w, h) / 330f)
        show(open)
    }

    private fun dismiss() {
        revision++
        panel?.close()
        panel = null
        popup.dismiss()
        popup.contentView = null
    }

    private fun show(expanded: Boolean) {
        dismiss()
        open = expanded
        if (!decor.isAttachedToWindow || activity.isDestroyed || activity.isFinishing) return
        val side = px(34)
        try {
            val window = if (expanded) {
                val w = (width * 0.78f).roundToInt().coerceIn(px(530), px(720)).coerceAtMost((width * 0.90f).roundToInt())
                val h = (height * 0.80f).roundToInt().coerceAtMost(px(470))
                val content = Panel(w).also { panel = it }.build()
                ScaledPanel(content, w, h)
            } else null
            popup.contentView = window ?: launcher()
            popup.width = window?.scaledWidth ?: side
            popup.height = window?.scaledHeight ?: side
            popup.showAtLocation(decor, Gravity.TOP or Gravity.LEFT,
                left + if (expanded) (width - popup.width) / 2 else (xRatio * (width - side)).roundToInt(),
                top + if (expanded) (height - popup.height) / 2 else (yRatio * (height - side)).roundToInt())
            panel?.load()
        } catch (e: RuntimeException) {
            android.util.Log.w("GIBox", "游戏窗口暂时不可用", e)
            dismiss()
        }
    }

    // Keep the layout at its original resolution. Android maps touch coordinates through
    // the child's scale, while the popup only intercepts the visible rectangle.
    private inner class ScaledPanel(private val content: View, private val w: Int, private val h: Int) :
        FrameLayout(activity) {
        private val screen = this@GameMenu
        private val maxScale = minOf(screen.width.toFloat() / w, screen.height.toFloat() / h) * 0.98f
        private var zoom = menuPrefs.getFloat("scale", DEFAULT_SCALE).coerceIn(0.55f, maxScale)
        val scaledWidth get() = (w * zoom).roundToInt()
        val scaledHeight get() = (h * zoom).roundToInt()

        init {
            content.pivotX = 0f
            content.pivotY = 0f
            content.scaleX = zoom
            content.scaleY = zoom
            addView(content, LayoutParams(w, h))
            // Keep the grip easy to grab even at minimum zoom.
            addView(Grip(), LayoutParams(px(23), px(23), Gravity.BOTTOM or Gravity.RIGHT))
        }

        private fun resizeTo(value: Float) {
            val next = value.coerceIn(0.55f, maxScale)
            if (next == zoom || popup.contentView !== this) return
            zoom = next
            content.scaleX = zoom
            content.scaleY = zoom
            popup.update(screen.left + (screen.width - scaledWidth) / 2,
                screen.top + (screen.height - scaledHeight) / 2, scaledWidth, scaledHeight)
        }

        private inner class Grip : View(activity) {
            private val pen = Paint(Paint.ANTI_ALIAS_FLAG).apply {
                color = accent
                strokeWidth = px(2).toFloat()
            }
            private var startX = 0f
            private var startY = 0f
            private var startZoom = 1f
            private var dragging = false
            init {
                contentDescription = "拖动缩放，点击恢复默认大小"
                setOnClickListener {
                    resizeTo(DEFAULT_SCALE)
                    menuPrefs.edit().remove("scale").apply()
                }
            }

            override fun onDraw(canvas: Canvas) {
                val x = width - px(3).toFloat()
                val y = height - px(3).toFloat()
                for (length in 4..14 step 5) canvas.drawLine(x - px(length), y, x, y - px(length), pen)
            }

            override fun onTouchEvent(event: MotionEvent): Boolean {
                when (event.actionMasked) {
                    MotionEvent.ACTION_DOWN -> {
                        startX = event.rawX
                        startY = event.rawY
                        startZoom = zoom
                        dragging = false
                    }
                    MotionEvent.ACTION_MOVE -> {
                        val dx = event.rawX - startX
                        val dy = event.rawY - startY
                        if (!dragging && dx * dx + dy * dy < px(3) * px(3)) return true
                        dragging = true
                        // The center stays fixed, so the corner moves half the total size change.
                        resizeTo(startZoom + 2f * (dx * w + dy * h) / (w * w + h * h))
                    }
                    MotionEvent.ACTION_UP -> if (dragging) {
                        menuPrefs.edit().putFloat("scale", zoom).apply()
                    } else performClick()
                    MotionEvent.ACTION_CANCEL -> resizeTo(startZoom)
                }
                return true
            }
        }
    }

    @SuppressLint("ClickableViewAccessibility")
    private fun launcher() = label("GI", 15, WHITE, true).apply {
        contentDescription = "打开模组管理，拖动可移动"
        gravity = Gravity.CENTER
        typeface = Typeface.DEFAULT_BOLD
        background = tile(0xeb294a7a.toInt(), line)
        setOnClickListener { show(true) }
        var dx = 0f; var dy = 0f
        var startX = 0f; var startY = 0f
        var dragging = false
        setOnTouchListener { button, e ->
            when (e.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    startX = e.rawX; startY = e.rawY; dx = e.x; dy = e.y; dragging = false
                }
                MotionEvent.ACTION_MOVE -> {
                    if (kotlin.math.abs(e.rawX - startX) + kotlin.math.abs(e.rawY - startY) > px(6)) dragging = true
                    if (dragging) {
                        val w = (this@GameMenu.width - button.width).coerceAtLeast(1)
                        val h = (this@GameMenu.height - button.height).coerceAtLeast(1)
                        xRatio = ((e.rawX - dx - this@GameMenu.left) / w).coerceIn(0f, 1f)
                        yRatio = ((e.rawY - dy - this@GameMenu.top) / h).coerceIn(0f, 1f)
                        popup.update(this@GameMenu.left + (xRatio*w).roundToInt(), this@GameMenu.top + (yRatio*h).roundToInt(), -1, -1)
                    }
                }
                MotionEvent.ACTION_UP -> if (!dragging) button.performClick()
            }
            true
        }
    }

    private fun tile(fill: Int, border: Int = line) = GradientDrawable().apply {
        setColor(fill)
        setStroke(px(1), border)
    }
    private fun box(horizontal: Boolean = false) = LinearLayout(activity).apply {
        orientation = if (horizontal) LinearLayout.HORIZONTAL else LinearLayout.VERTICAL
        if (horizontal) gravity = Gravity.CENTER_VERTICAL
    }
    private fun label(title: String, size: Int = 13, color: Int = WHITE, bold: Boolean = false) =
        TextView(activity).apply {
            text = title
            setTextColor(color)
            setTextSize(android.util.TypedValue.COMPLEX_UNIT_PX, px(size).toFloat())
            if (bold) typeface = Typeface.DEFAULT_BOLD
            includeFontPadding = false
            gravity = Gravity.CENTER_VERTICAL
        }
    private fun action(title: String, active: Boolean = false, click: () -> Unit) =
        label(title, 11).apply {
            gravity = Gravity.CENTER
            setPadding(px(5), 0, px(5), 0)
            minHeight = px(22)
            background = android.graphics.drawable.StateListDrawable().apply {
                addState(intArrayOf(android.R.attr.state_pressed), ColorDrawable(0xff0f87fa.toInt()))
                addState(intArrayOf(), tile(if (active) selected else 0x28ffffff, if (active) accent else line))
            }
            setOnClickListener { click() }
        }
    private fun LinearLayout.item(v: View, w: Int = MATCH, h: Int = WRAP, weight: Float = 0f, gap: Int = 0) {
        val spec = LinearLayout.LayoutParams(w, h, weight)
        if (gap > 0) {
            if (orientation == LinearLayout.HORIZONTAL) spec.leftMargin = px(gap) else spec.topMargin = px(gap)
        }
        addView(v, spec)
    }

    private inner class Panel(panelWidth: Int) {
        private val token = revision
        private val pictures = worker()
        private val icons = MenuPortraits(apk)
        private val loaded = mutableMapOf<Int, Bitmap?>()
        private val pending = mutableSetOf<Int>()
        private var mods = emptyList<GameMenuData.Mod>()
        private var groups = emptyList<Int>()
        private var names = emptySet<String>()
        private var enabled = false
        private var filtered = false
        private var busy = false
        @Volatile private var detailsId = 0
        private var release: (() -> Unit)? = null
        private val master = action("模组总开关") { edit { data.save(null) { it.put("enabled", !it.optBoolean("enabled")) } } }
        private val title = label("模组管理", 12).apply { setSingleLine(); ellipsize = TextUtils.TruncateAt.END }
        private val avatars = GridView(activity)
        private val list = box()
        private val info = box()
        private val listScroll = ScrollView(activity).apply { addView(list) }
        private val infoScroll = ScrollView(activity).apply {
            // Allow the last row to scroll clear of the resize grip.
            info.setPadding(0, 0, 0, px(32))
            addView(info)
        }
        private val filter = action("全部") { filtered = !filtered; render() }
        private val narrow = panelWidth < px(490)
        private val inlineKeys = if (narrow) panelWidth >= px(360) else panelWidth >= px(540)
        fun releaseHold() { release?.invoke() }
        fun close() {
            releaseHold()
            // Close the APK after the in-flight decode, without blocking the game UI.
            pictures.queue.clear()
            if (loaded.isNotEmpty() || pending.isNotEmpty()) pictures.execute { runCatching { icons.close() } }
            pictures.shutdown()
            loaded.clear()
            pending.clear()
        }
        private fun column(heading: String, child: View, tool: View? = null) = box().apply {
            background = tile(0x40000000)
            setPadding(px(4), px(4), px(4), px(4))
            item(box(true).apply {
                setBackgroundColor(0x17000000)
                item(label("  $heading", 12), 0, MATCH, 1f)
                if (tool != null) item(tool, WRAP, MATCH)
            }, MATCH, px(22))
            item(child, MATCH, 0, 1f, 4)
        }
        fun build(): View = box().apply {
            background = tile(0xd9080b12.toInt()).apply { cornerRadius = px(6).toFloat() }
            setPadding(px(1), px(1), px(1), px(1))
            item(box(true).apply {
                setBackgroundColor(0x50000000)
                setPadding(px(7), 0, 0, 0)
                item(label("GIBox", 17, WHITE, true).apply {
                    setTypeface(Typeface.DEFAULT, Typeface.BOLD_ITALIC)
                    setPadding(0, 0, px(3), 0)
                    paint.shader = LinearGradient(0f, 0f, paint.measureText("GIBox"), 0f,
                        intArrayOf(0xff48eaff.toInt(), accent, 0xffeb709f.toInt()), null, Shader.TileMode.CLAMP)
                }, WRAP, MATCH)
                if (!narrow) item(title, 0, MATCH, 1f, 10) else item(View(activity), 0, 1, 1f)
                item(master, WRAP, MATCH, gap = 3)
                item(action("刷新") { load() }, WRAP, MATCH, gap = 3)
                item(action("×") { show(false) }.apply {
                    contentDescription = "收起管理页"
                    setTextSize(android.util.TypedValue.COMPLEX_UNIT_PX, px(16).toFloat())
                }, px(26), MATCH, gap = 3)
            }, MATCH, px(25))
            avatars.apply {
                numColumns = if (narrow) 1 else 2
                verticalSpacing = px(4)
                horizontalSpacing = px(4)
                stretchMode = GridView.STRETCH_COLUMN_WIDTH
                selector = ColorDrawable(Color.TRANSPARENT)
            }
            item(box(true).apply {
                setPadding(px(5), px(5), px(5), px(5))
                item(column(if (narrow) "角色" else "角色头像", avatars), px(if (narrow) 64 else 124), MATCH)
                val right = box(!narrow)
                right.item(column(if (narrow) "模组" else "MOD 信息", listScroll, filter), if (narrow) MATCH else 0, if (narrow) 0 else MATCH, 1f)
                right.item(column("模组属性", infoScroll), if (narrow) MATCH else 0, if (narrow) 0 else MATCH, 1.85f, 4)
                item(right, 0, MATCH, 1f, 4)
            }, MATCH, 0, 1f)
        }

        private inner class Portrait : FrameLayout(activity) {
            private val initial = label("", 22, muted, true).apply { gravity = Gravity.CENTER }
            private val image = ImageView(activity).apply { scaleType = ImageView.ScaleType.CENTER_CROP }
            private val caption = label("", 10, WHITE, true).apply {
                gravity = Gravity.CENTER
                setSingleLine()
                ellipsize = TextUtils.TruncateAt.END
                setBackgroundColor(0xaf0b1320.toInt())
            }
            init {
                layoutParams = AbsListView.LayoutParams(MATCH, px(56))
                clipToOutline = true
                addView(initial)
                addView(image)
                addView(caption, LayoutParams(MATCH, px(15), Gravity.BOTTOM))
            }
            fun bind(id: Int) {
                tag = id
                val who = Characters.nameOf(id)
                contentDescription = who
                initial.text = who.take(1)
                caption.text = who.substringBefore("（")
                background = tile(if (group == id) selected else subtle).apply { cornerRadius = px(7).toFloat() }
                foreground = tile(Color.TRANSPARENT, if (group == id) 0xffe37598.toInt() else line).apply {
                    cornerRadius = px(7).toFloat()
                }
                display(loaded[id])
                if (pictures.isShutdown || id < 10000000 || loaded.containsKey(id) || !pending.add(id)) return
                pictures.execute {
                    val icon = runCatching { icons.load(id) }.getOrNull()
                    main.post {
                        if (token != revision) return@post
                        loaded[id] = icon
                        pending.remove(id)
                        avatars.findViewWithTag<Portrait>(id)?.display(icon)
                    }
                }
            }
            private fun display(bitmap: Bitmap?) {
                initial.visibility = if (bitmap == null) View.VISIBLE else View.INVISIBLE
                image.setImageBitmap(bitmap)
            }
        }
        private val grid = object : BaseAdapter() {
            override fun getCount() = groups.size
            override fun getItem(position: Int) = groups[position]
            override fun getItemId(position: Int) = getItem(position).toLong()
            override fun getView(position: Int, convertView: View?, parent: ViewGroup): View =
                (convertView as? Portrait ?: Portrait()).apply { bind(getItem(position)) }
        }

        // Skip superseded detail reads in the queue. Writes, especially hold releases,
        // must finish even if the panel was closed or another character selected.
        private fun <T> task(work: () -> T, detail: Int? = null, done: (T) -> Unit) {
            controls.execute {
                if (detail != null && (detail != detailsId || token != revision)) return@execute
                val result = runCatching(work)
                main.post {
                    if (token == revision && (detail == null || detail == detailsId)) result.fold(done) {
                        if (detail == null) busy = false
                        title.text = "操作失败"
                        Toast.makeText(activity, it.message ?: "模组操作失败", Toast.LENGTH_SHORT).show()
                    }
                }
            }
        }
        fun load() {
            if (busy) return
            busy = true
            title.text = "读取中…"
            task({ data.scan() to data.read() }) { (result, doc) ->
                mods = result
                if (avatars.adapter == null) {
                    avatars.adapter = grid
                    avatars.setOnItemClickListener { _, _, position, _ ->
                        groups.getOrNull(position)?.let {
                            group = it
                            focus = null
                            listScroll.scrollTo(0, 0)
                            render()
                        }
                    }
                }
                update(doc)
            }
        }
        private fun update(doc: org.json.JSONObject) {
            enabled = doc.optBoolean("enabled")
            names = data.selected(doc)
            busy = false
            render()
        }
        private fun edit(work: () -> org.json.JSONObject) {
            if (busy) return
            busy = true
            task(work, done = ::update)
        }

        private fun render() {
            releaseHold()
            val visible = mods.filter { !filtered || it.name in names }
            groups = visible.flatMap { it.ids }.distinct().sortedBy { if (it < 10000000) Int.MAX_VALUE else it }
            if (group !in groups) group = groups.firstOrNull()
            val rows = visible.filter { group in it.ids }
            val current = rows.find { it.name == focus } ?: rows.firstOrNull { it.name in names } ?: rows.firstOrNull()
            focus = current?.name
            title.text = "模组管理    /    " + groups.size + " 角色    ·    " + visible.size + " 模组"
            master.text = if (enabled) "总开关  ·  开" else "总开关  ·  关"
            master.setTextColor(if (enabled) accent else muted)
            filter.text = if (filtered) "仅已选" else "全部"
            grid.notifyDataSetChanged()
            list.removeAllViews()
            if (rows.isEmpty()) list.item(label(if (filtered) "没有已选模组" else "请先在 GIBox 中转换模组", 13, muted))
            for (mod in rows) {
                val on = mod.name in names
                val active = current == mod
                list.item(box(true).apply {
                    background = tile(if (active) 0x203cb582 else subtle, if (active) enabledColor else line)
                    setPadding(px(4), px(4), px(4), px(4))
                    val status = if (on && enabled) "已启用" else if (on) "已选中" else "未启用"
                    item(label(if (on && enabled) "●" else "○", 10, if (on) enabledColor else muted).apply {
                        contentDescription = status
                    }, WRAP)
                    item(label(mod.name, 11).apply { maxLines = 2; ellipsize = TextUtils.TruncateAt.END }, 0, WRAP, 1f, 4)
                    setOnClickListener { focus = mod.name; render() }
                }, gap = if (list.childCount == 0) 0 else 3)
            }
            detailsId++
            info.removeAllViews()
            infoScroll.scrollTo(0, 0)
            if (current == null) {
                info.item(label("选择左侧角色和模组查看详情", 13, muted))
                return
            }
            val on = current.name in names
            fun heading() {
                info.item(label(current.name, 14, WHITE, true))
                info.item(label(current.ids.joinToString("  ·  ") { Characters.nameOf(it) }, 12, muted), gap = 5)
            }
            val summaryRow = box(true)
            info.item(summaryRow)
            val attributes = box().apply {
                background = tile(subtle)
                setPadding(px(5), px(4), px(5), px(4))
            }
            summaryRow.item(attributes, 0, WRAP, 1f)
            val nameRow = box(true)
            attributes.item(nameRow)
            nameRow.item(label(current.name, 12, WHITE, true).apply { maxLines = 2; ellipsize = TextUtils.TruncateAt.END }, 0, WRAP, 1f)
            nameRow.item(action(if (on) "停用模组" else "启用模组", !on) {
                val others = mods.filter { other -> other != current && other.name in names &&
                    current.ids.any { id -> id >= 10000000 && id in other.ids } }.mapTo(mutableSetOf()) { it.name }
                if (on || others.isEmpty()) edit { data.switch(current, !on, emptySet()) }
                else {
                    detailsId++
                    info.removeAllViews()
                    heading()
                    info.item(label("同一角色已选中 " + others.joinToString("、") + "。同时启用可能产生冲突。", 13, muted), gap = 12)
                    info.item(action("只开这个", true) { edit { data.switch(current, true, others) } }, gap = 6)
                    info.item(action("全部开启") { edit { data.switch(current, true, emptySet()) } }, gap = 7)
                    info.item(action("取消") { render() }, gap = 7)
                }
            }, WRAP, gap = 4)
            attributes.item(label(current.ids.joinToString("  ·  ") { Characters.nameOf(it) }, 11, muted), gap = 2)
            val request = detailsId
            task({
                val manifest = ModelManifest.readForControls(current.dir)
                val size = current.dir.walkTopDown().maxDepth(4)
                    .onEnter { !java.nio.file.Files.isSymbolicLink(it.toPath()) }
                    .filter { !java.nio.file.Files.isSymbolicLink(it.toPath()) && it.isFile }
                    .sumOf { it.length() }
                val date = SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.ROOT).format(Date(current.dir.lastModified()))
                val summary = "MOD 大小  " + android.text.format.Formatter.formatShortFileSize(activity, size) + "    更新  " + date
                Triple(manifest, summary, runCatching { data.preview(current) }.getOrNull())
            }, request) { (manifest, summary, cover) ->
                attributes.item(label(summary, 11, muted), gap = 3)
                if (cover != null) {
                    summaryRow.item(ImageView(activity).apply {
                        contentDescription = "模组预览"
                        scaleType = ImageView.ScaleType.FIT_CENTER
                        adjustViewBounds = true
                        maxHeight = px(100)
                        setImageBitmap(cover)
                    }, px(if (inlineKeys) 80 else 58), WRAP, gap = 4)
                }
                val commands = box().apply {
                    background = tile(0x30000000)
                    setPadding(px(3), px(3), px(3), px(3))
                }
                info.item(label(manifest.mainIniName.ifBlank { "切换按键" }, 12, WHITE, true), gap = 6)
                info.item(commands, gap = 3)
                if (manifest.keys.isEmpty()) commands.item(label("该模组没有可用的切换按键", 12, muted))
                else {
                    val expanded = mutableSetOf<ModelManifest.Key>()
                    var limit = 12
                    fun refresh() {
                        if (request != detailsId || token != revision || release != null) return
                        task({ Control.status(data.pkg).keys[current.name].orEmpty() }, request) stateResult@{ states ->
                            if (release != null) return@stateResult
                            commands.removeAllViews()
                            for (key in manifest.keys.take(limit)) {
                                val state = states.find { it.file == key.file && it.section.equals(key.section, true) }
                                commands.item(keyRow(current, key, state, enabled && on, expanded) {
                                    main.postDelayed({ refresh() }, 480)
                                }, gap = 5)
                            }
                            if (manifest.keys.size > limit) commands.item(action("显示更多按键") {
                                limit += 12
                                refresh()
                            }, gap = 6)
                        }
                    }
                    refresh()
                }
            }
        }

        @SuppressLint("ClickableViewAccessibility")
        private fun keyRow(mod: GameMenuData.Mod, key: ModelManifest.Key, state: Control.KeyState?,
                           live: Boolean, expanded: MutableSet<ModelManifest.Key>, after: () -> Unit): View {
            val ready = live && state?.available != 0
            val count = key.directChoices(state?.choices ?: -1)
            val current = ModelManifest.Key.selectedChoice(state?.current, count)
            fun send(back: Boolean = false, select: Int = -1, hold: String? = null) {
                task({ data.key(mod, key, back, select, hold) }) { if (hold != "down") after() }
            }
            return box().apply {
                background = tile(subtle)
                setPadding(px(3), px(3), px(3), px(3))
                val suffix = when {
                    !live -> "  ·  未启用"
                    !ready -> "  ·  条件未满足"
                    state?.active == true -> "  ·  开"
                    else -> ""
                }
                val name = key.section.removePrefix("Key").trim('_', ' ', '.').ifBlank { key.section } + suffix
                val keyLine = box(inlineKeys)
                item(keyLine)
                val caption = box().apply {
                    val binds = key.binds.joinToString(" / ")
                    if (binds.isNotEmpty() && name.length + binds.length <= 12) {
                        item(box(true).apply {
                            item(label(name, 11, WHITE, true), WRAP)
                            item(label(binds, 10, muted), WRAP, gap = 5)
                        })
                    } else {
                        item(label(name, 11, WHITE, true))
                        if (binds.isNotEmpty()) item(label(binds, 10, muted), gap = 1)
                    }
                }
                if (inlineKeys) keyLine.item(caption, 0, WRAP, 1f) else keyLine.item(caption)
                if (!ready) return@apply
                val row = box(true)
                if (key.type == "hold") {
                    val hold = action("按住") {}
                    var held = false
                    hold.setOnTouchListener { v, event ->
                        when (event.actionMasked) {
                            MotionEvent.ACTION_DOWN -> if (release == null) {
                                held = true
                                v.isPressed = true
                                send(hold = "down")
                                release = {
                                    release = null
                                    held = false
                                    v.isPressed = false
                                    send(hold = "up")
                                }
                            }
                            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> if (held) releaseHold()
                        }
                        true
                    }
                    row.item(hold, px(54))
                } else {
                    if (key.back) row.item(action("上一个") { send(back = true) }, WRAP)
                    row.item(action(if (key.type == "cycle") "下一个" else "切换") { send() },
                        WRAP, gap = if (key.back) 3 else 0)
                }
                keyLine.item(row, WRAP, gap = 3)
                if (count > 1) {
                    // Stepping is independent of the fold. Build only the visible number page.
                    val numbers = box()
                    val fold = action("") {}
                    fun updateFold() {
                        val open = key in expanded
                        fold.text = (current?.toString() ?: "–") + if (open) "  ▴" else "  ▾"
                        fold.contentDescription = (if (open) "收起" else "展开") + "款式，共 $count 个"
                        numbers.removeAllViews()
                        if (open) numbers.item(presets(count, current) { send(select = it) }, gap = 3)
                    }
                    fold.setOnClickListener {
                        if (!expanded.add(key)) expanded.remove(key)
                        updateFold()
                    }
                    fold.minWidth = px(34)
                    row.item(fold, WRAP, gap = 3)
                    item(numbers)
                    updateFold()
                }
            }
        }

        // Limit each page to twelve choices even when a cycle exposes thousands of presets.
        private fun presets(count: Int, current: Int?, select: (Int) -> Unit): View {
            val choices = box()
            var start = (current ?: 0) / 12 * 12
            fun page() {
                choices.removeAllViews()
                val end = start + minOf(12, count - start)
                val columns = if (count <= 100) 6 else 4
                for (first in start until end step columns) {
                    choices.item(box(true).apply {
                        repeat(columns) { column ->
                            val n = first + column
                            val button = if (n < end) action(n.toString(), current == n) { select(n) } else View(activity)
                            item(button, 0, WRAP, 1f, if (column == 0) 0 else 3)
                        }
                    }, gap = if (first == start) 0 else 3)
                }
                if (count > 12) choices.item(box(true).apply {
                    if (start > 0) item(action("‹") { start -= 12; page() }, px(34))
                    item(label("${start + 1}–$end / $count", 11, muted).apply { gravity = Gravity.CENTER }, 0, WRAP, 1f)
                    if (end < count) item(action("›") { start = end; page() }, px(34))
                }, gap = 3)
            }
            page()
            return choices
        }
    }
}
