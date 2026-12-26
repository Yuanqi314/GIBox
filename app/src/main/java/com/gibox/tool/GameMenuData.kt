package com.gibox.tool

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.util.JsonReader
import org.json.JSONArray
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.io.File
import java.net.URL
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import javax.net.ssl.HttpsURLConnection

/** Reads only the headers of deployed packages. Never scan the user's source library in the game. */
internal class GameMenuData(val pkg: String) {
    data class Mod(val dir: File, val ids: Set<Int>, val stamp: String) {
        val name = dir.name
    }

    private val control = File(Control.shared(pkg), "control.json")
    fun read(): JSONObject {
        check(control.length() in 1..(8L shl 20))
        return JSONObject(control.readText())
    }

    fun selected(doc: JSONObject): MutableSet<String> {
        val list = doc.optJSONArray("selected") ?: return linkedSetOf()
        return (0 until list.length()).mapTo(linkedSetOf()) { list.getString(it) }
    }

    private fun header(part: File, ids: MutableSet<Int>): File {
        val file = listOf("model.json", TextureMod.FILE, LoadingImages.FILE, LoadingImages.Profile.FILE)
            .map { File(part, it) }.first { it.isFile }
        if (file.name == LoadingImages.FILE || file.name == LoadingImages.Profile.FILE) {
            ids.add(Characters.LOADING)
            return file
        }
        JsonReader(file.bufferedReader()).use { reader ->
            reader.beginObject()
            while (reader.hasNext()) {
                if (reader.nextName() != "character") {
                    reader.skipValue()
                    continue
                }
                reader.beginObject()
                while (reader.hasNext()) when (reader.nextName()) {
                    "id" -> reader.nextInt().takeIf { it > 0 }?.let(ids::add)
                    "lodTargets" -> {
                        reader.beginArray()
                        while (reader.hasNext()) {
                            reader.beginObject()
                            while (reader.hasNext()) {
                                if (reader.nextName() == "id") reader.nextInt().takeIf { it > 0 }?.let(ids::add)
                                else reader.skipValue()
                            }
                            reader.endObject()
                        }
                        reader.endArray()
                    }
                    else -> reader.skipValue()
                }
                break
            }
        }
        return file
    }

    private fun entry(dir: File): Mod {
        check(dir.isDirectory && !Files.isSymbolicLink(dir.toPath()))
        val parts = if (File(dir, ModelManifest.BUNDLE).isFile) ModelManifest.bundleParts(dir) else listOf(dir)
        val ids = linkedSetOf<Int>()
        val mark = File(dir, ".shared-generation")
        val stamp = buildString {
            if (mark.length() in 1..100) append(mark.readText())
            for (part in parts) {
                val file = header(part, ids)
                append('/').append(file.lastModified()).append('-').append(file.length())
            }
        }
        if (ids.isEmpty()) {
            val learned = File(dir, "learned.json")
            if (learned.length() in 1..65536) runCatching {
                JSONObject(learned.readText()).optInt("id").takeIf { it > 0 }?.let(ids::add)
            }
        }
        if (ids.isEmpty()) ids.add(0)
        return Mod(dir, ids, stamp)
    }

    fun scan() = Control.models(pkg).listFiles().orEmpty().asSequence()
        .filter { !it.name.startsWith('.') && ModelManifest.exists(it) }
        .mapNotNull { runCatching { entry(it) }.getOrNull() }
        .sortedBy { it.name.lowercase() }.toList()

    fun save(mod: Mod?, release: Boolean = false, selection: Boolean = true, update: (JSONObject) -> Unit): JSONObject {
        // Re-read instead of writing an old snapshot after the app changed settings.
        if (mod != null && !release) check(entry(mod.dir) == mod) { "模组已变更，请刷新" }
        val doc = read()
        update(doc)
        if (selection) doc.put("gameMenuEdit", System.currentTimeMillis())
        Control.save(pkg, doc)
        return doc
    }

    fun switch(mod: Mod, on: Boolean, others: Set<String>) = save(mod) { doc ->
        val names = selected(doc)
        if (on) {
            names.removeAll(others)
            names.add(mod.name)
            doc.put("enabled", true)
        } else names.remove(mod.name)
        doc.put("selected", JSONArray(names))
    }

    fun key(mod: Mod, key: ModelManifest.Key, back: Boolean, select: Int, hold: String?) {
        save(mod, release = hold == "up", selection = false) { doc ->
            check(hold == "up" || doc.optBoolean("enabled") && mod.name in selected(doc)) { "请先启用模组" }
            val seq = Control.queueKey(doc, mod.name, key.file, key.section, back, select, hold)
            doc.put("gameMenuKeySeq", seq)
        }
    }
}

/** Match Enka API-docs/store/characters.json SideIconName without the Side component.
 * The existing character table supplies the same stems, so opening the menu needs no
 * catalog download. Only built-in names may go into a request, never manifest strings. */
internal class MenuPortraits(private val cache: File) {
    private fun portraitName(id: Int): String? {
        val stem = Characters.byId(id)?.model?.firstOrNull() ?: return null
        return when (stem) {
            "playerboy" -> "PlayerBoy"
            "playergirl" -> "PlayerGirl"
            "skirknew" -> "SkirkNew"
            "marionettenew" -> "MarionetteNew"
            "littleidolboy" -> "LittleIdolBoy"
            "littleidolgirl" -> "LittleIdolGirl"
            "aethershadow" -> "AetherShadow"
            "lumineshadow" -> "LumineShadow"
            else -> stem.replaceFirstChar { it.uppercaseChar() }
        }
    }

    private fun get(url: String, limit: Int): ByteArray {
        check(!Thread.currentThread().isInterrupted)
        val connection = URL(url).openConnection() as HttpsURLConnection
        return try {
            connection.connectTimeout = 4000
            connection.readTimeout = 5000
            connection.instanceFollowRedirects = false
            connection.setRequestProperty("User-Agent", "GIBox/1.5 (Android; https://github.com/Yuanqi314/GIBox)")
            check(connection.responseCode == 200 && connection.contentLength <= limit)
            val out = ByteArrayOutputStream()
            connection.inputStream.use { input ->
                val bytes = ByteArray(8192)
                while (true) {
                    check(!Thread.currentThread().isInterrupted)
                    val n = input.read(bytes)
                    if (n < 0) break
                    check(out.size() + n <= limit)
                    out.write(bytes, 0, n)
                }
            }
            out.toByteArray()
        } finally { connection.disconnect() }
    }

    private fun store(file: File, bytes: ByteArray) {
        cache.mkdirs()
        val temp = File.createTempFile("icon", ".tmp", cache)
        try {
            temp.writeBytes(bytes)
            Files.move(temp.toPath(), file.toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING)
        } finally { temp.delete() }
    }

    fun load(id: Int): Bitmap? {
        if (id !in 10000000..10001999) return null
        val icon = File(cache, "$id.png")
        val options = BitmapFactory.Options().apply { inSampleSize = 2 }
        if (icon.length() in 1..524288) BitmapFactory.decodeFile(icon.path, options)?.let { return it }
        val name = portraitName(id) ?: return null
        val bytes = get("https://enka.network/ui/UI_AvatarIcon_$name.png", 524288)
        val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeByteArray(bytes, 0, bytes.size, bounds)
        check(bounds.outWidth in 1..512 && bounds.outHeight in 1..512)
        val bitmap = BitmapFactory.decodeByteArray(bytes, 0, bytes.size, options) ?: return null
        runCatching { store(icon, bytes) }
        return bitmap
    }
}
