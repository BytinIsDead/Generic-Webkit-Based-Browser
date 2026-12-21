package com.webkitbrowser.android.extensions

import android.content.res.AssetManager
import org.json.JSONObject
import java.io.File
import java.util.Locale

class ExtensionRecord(
    val dir: File,
    val dirName: String,
    var manifest: ExtensionManifest,
    var enabled: Boolean = true,
    var installedAt: Long = 0L
) {
    val id: String get() = manifest.id
}

/**
 * Unpacked Manifest V2 extensions stored in filesDir/extensions/<directory>. Mirrors
 * browser::ExtensionStore from core/src/extensions.cpp: the id comes from the directory name, and the
 * enabled state lives in extensions-state.json as {"extensions": {id: {"enabled": bool, ...}}}.
 */
class ExtensionStore(private val extDir: File, private val stateFile: File) {
    val records = mutableListOf<ExtensionRecord>()
    private val enabledStates = mutableMapOf<String, Boolean>()

    init {
        loadAll()
    }

    fun loadAll() {
        extDir.mkdirs()
        loadState()
        records.clear()
        val dirs = extDir.listFiles { f -> f.isDirectory }?.sortedBy { it.name.lowercase(Locale.US) } ?: emptyList()
        for (dir in dirs) {
            val manifestFile = File(dir, "manifest.json")
            if (!manifestFile.isFile) continue
            val id = ManifestParser.extensionIdForDirectory(dir.name)
            try {
                val root = JSONObject(manifestFile.readText())
                val locale = if (root.has("default_locale") && !root.isNull("default_locale")) root.optString("default_locale", "") else ""
                var messages = JSONObject()
                if (locale.isNotEmpty()) {
                    val mf = File(File(File(dir, "_locales"), locale), "messages.json")
                    if (mf.isFile) messages = JSONObject(mf.readText())
                }
                val manifest = ManifestParser.parseWithMessages(root, dir.absolutePath, id, locale, messages)
                if (!manifest.valid) continue
                val record = ExtensionRecord(dir, dir.name, manifest, enabledStates[id] ?: true, manifestFile.lastModified())
                records.add(record)
            } catch (_: Exception) {
                // Unreadable extension directories are skipped, like in the core.
            }
        }
    }

    fun list(): List<ExtensionRecord> = records

    fun find(id: String): ExtensionRecord? = records.firstOrNull { it.id == id }

    fun enabledManifest(id: String): ExtensionManifest? = records.firstOrNull { it.id == id && it.enabled }?.manifest

    fun isEnabled(id: String): Boolean = records.firstOrNull { it.id == id }?.enabled == true

    fun setEnabled(id: String, enabled: Boolean) {
        val record = find(id) ?: return
        record.enabled = enabled
        enabledStates[id] = enabled
        saveState()
    }

    private fun loadState() {
        enabledStates.clear()
        if (!stateFile.isFile) return
        try {
            val root = JSONObject(stateFile.readText())
            val ext = root.optJSONObject("extensions") ?: return
            for (key in ext.keys()) {
                val o = ext.optJSONObject(key) ?: continue
                enabledStates[key] = o.optBoolean("enabled", true)
            }
        } catch (_: Exception) {
        }
    }

    fun saveState() {
        try {
            val ext = JSONObject()
            for (r in records) {
                ext.put(r.id, JSONObject().apply {
                    put("enabled", r.enabled)
                    put("installedAt", r.installedAt)
                    put("name", r.manifest.name)
                    put("version", r.manifest.version)
                })
            }
            stateFile.writeText(JSONObject().put("extensions", ext).toString())
        } catch (_: Exception) {
        }
    }

    /** Reads a file inside an extension directory; rejects paths that escape the directory. */
    fun readBytes(dir: File, rel: String): ByteArray? {
        val safe = ManifestParser.safeRelativePath(rel)
        if (safe.isEmpty()) return null
        val file = File(dir, safe)
        return try {
            val canonicalDir = dir.canonicalPath + File.separator
            if (!file.canonicalPath.startsWith(canonicalDir)) return null
            if (!file.isFile) null else file.readBytes()
        } catch (_: Exception) {
            null
        }
    }

    fun readText(dir: File, rel: String): String? = readBytes(dir, rel)?.toString(Charsets.UTF_8)

    /**
     * Copies the bundled sample extensions (assets/extensions/<name>) into the extension directory
     * when they are not installed yet. Returns the number of newly installed extensions.
     */
    fun installFromAssets(assets: AssetManager): Int {
        extDir.mkdirs()
        var installed = 0
        val names = try {
            assets.list("extensions")?.toList() ?: emptyList()
        } catch (_: Exception) {
            emptyList()
        }
        for (name in names) {
            val target = File(extDir, name)
            if (File(target, "manifest.json").isFile) continue
            if (copyAssetDir(assets, "extensions/$name", target)) installed++
        }
        loadAll()
        saveState()
        return installed
    }

    private fun copyAssetDir(assets: AssetManager, assetPath: String, target: File): Boolean {
        val children = try {
            assets.list(assetPath) ?: return false
        } catch (_: Exception) {
            return false
        }
        if (children.isEmpty()) {
            // Leaf asset: copy the file.
            return try {
                target.parentFile?.mkdirs()
                assets.open(assetPath).use { input -> target.outputStream().use { output -> input.copyTo(output) } }
                true
            } catch (_: Exception) {
                false
            }
        }
        target.mkdirs()
        for (child in children) {
            copyAssetDir(assets, "$assetPath/$child", File(target, child))
        }
        return true
    }
}
