package com.gibox.tool

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.util.JsonReader
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.nio.file.Files
import java.util.zip.ZipFile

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

    // Only use explicit covers beside the deployed manifest. Arbitrary mod textures
    // can be very large and are not screenshots of the selected outfit.
    fun preview(mod: Mod): Bitmap? {
        val covers = setOf("preview", "cover", "预览图", "封面")
        val formats = setOf("webp", "png", "jpg", "jpeg")
        val file = mod.dir.listFiles()?.firstOrNull {
            it.nameWithoutExtension.lowercase() in covers &&
                it.extension.lowercase() in formats &&
                !Files.isSymbolicLink(it.toPath()) && it.isFile && it.length() in 1..(8L shl 20)
        } ?: return null
        val options = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeFile(file.path, options)
        val side = maxOf(options.outWidth, options.outHeight)
        if (side !in 1..8192) return null
        options.inJustDecodeBounds = false
        options.inSampleSize = 1
        while (side / options.inSampleSize > 384) options.inSampleSize *= 2
        return BitmapFactory.decodeFile(file.path, options)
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

/** The Activity belongs to the game. Read the module's APK on the portrait worker
 * instead of resolving its assets from the host or depending on a network cache. */
internal class MenuPortraits(private val apk: String) : java.io.Closeable {
    private var archive: ZipFile? = null

    fun load(id: Int): Bitmap? {
        // TPS variants share the two Traveler portraits from Enka.
        val face = when (id) {
            10000134 -> 10000005
            10000135 -> 10000007
            else -> id
        }
        val zip = archive ?: ZipFile(apk).also { archive = it }
        val entry = zip.getEntry("assets/menu-portraits/$face.webp") ?: return null
        return zip.getInputStream(entry).use { BitmapFactory.decodeStream(it) }
    }

    override fun close() {
        archive?.close()
        archive = null
    }
}
