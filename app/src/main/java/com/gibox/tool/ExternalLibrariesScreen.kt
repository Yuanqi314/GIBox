package com.gibox.tool

import android.content.ContentResolver
import android.net.Uri
import android.provider.DocumentsContract
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import com.itos.coui.layout.Divider
import com.itos.coui.layout.Group
import java.io.File
import java.io.FileOutputStream

@Composable
internal fun ExternalLibrariesScreen(state: AppState) {
    var update by rememberSaveable { mutableStateOf<String?>(null) }
    val document = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) state.importLibrary(uri, false, update)
        update = null
    }
    val folder = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        if (uri != null) state.importLibrary(uri, true, update)
        update = null
    }
    val choose: (String?, Boolean) -> Unit = { name, directory ->
        if (!state.storage) state.needStorage()
        else {
            update = name
            // Android providers assign different MIME types to INI files.
            if (directory) folder.launch(null) else document.launch(arrayOf("*/*"))
        }
    }
    PreferencePage("第三方公共库", state::back) {
        Group {
            ActionRow("内置公共库", "已包含 TexFX 和 ORFix，无需重复安装。镜头靠近时角色消失，可在辅助功能中开启「取消角色渐隐」。")
            Divider()
            ActionRow("导入 INI 或 ZIP", "单文件库可直接选择 INI。含贴图或着色器的库请导入完整压缩包或文件夹。") { choose(null, false) }
            Divider()
            ActionRow("导入文件夹") { choose(null, true) }
        }
        for (name in state.externalLibraryNames) {
            Group {
                ActionRow(name)
                Divider()
                ActionRow("从 INI 或 ZIP 更新") { choose(name, false) }
                Divider()
                ActionRow("从文件夹更新") { choose(name, true) }
                Divider()
                ActionRow("删除公共库") { state.deleteLibrary(name) }
            }
        }
    }
}

/** Copies the document tree while its transient URI permission is available. */
internal class LibraryFolder(private val resolver: ContentResolver, private val tree: Uri) {
    private val root = DocumentsContract.getTreeDocumentId(tree)
    private val visited = HashSet<String>()
    private var bytes = 0L

    fun name(): String {
        val uri = DocumentsContract.buildDocumentUriUsingTree(tree, root)
        val columns = arrayOf(DocumentsContract.Document.COLUMN_DISPLAY_NAME)
        return resolver.query(uri, columns, null, null, null)?.use {
            if (it.moveToFirst()) it.getString(0) else null
        } ?: error("无法读取公共库文件夹名")
    }

    fun copyTo(target: File) { copyDirectory(root, target, 0) }

    private fun copyDirectory(id: String, directory: File, depth: Int) {
        check(depth <= 16 && visited.add(id) && visited.size <= 5000) { "公共库目录过深、重复或文件过多" }
        check(directory.mkdir()) { "无法创建公共库目录" }
        val children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, id)
        val columns = arrayOf(DocumentsContract.Document.COLUMN_DOCUMENT_ID,
            DocumentsContract.Document.COLUMN_DISPLAY_NAME, DocumentsContract.Document.COLUMN_MIME_TYPE)
        val rows = resolver.query(children, columns, null, null, null) ?: error("无法读取公共库目录")
        rows.use {
            while (it.moveToNext()) {
                val child = it.getString(0)
                val file = File(directory, DocumentPaths.name(it.getString(1)))
                if (it.getString(2) == DocumentsContract.Document.MIME_TYPE_DIR) copyDirectory(child, file, depth + 1)
                else {
                    check(visited.add(child) && visited.size <= 5000 && file.createNewFile()) { "公共库文件过多或路径重复" }
                    val uri = DocumentsContract.buildDocumentUriUsingTree(tree, child)
                    val input = resolver.openInputStream(uri) ?: error("无法读取 ${file.name}")
                    input.use { source ->
                        FileOutputStream(file).use { output ->
                            val buffer = ByteArray(65536)
                            while (true) {
                                val n = source.read(buffer)
                                if (n < 0) break
                                bytes += n
                                check(bytes <= (2L shl 30)) { "公共库文件总大小超过 2 GB" }
                                output.write(buffer, 0, n)
                            }
                        }
                    }
                }
            }
        }
    }
}
