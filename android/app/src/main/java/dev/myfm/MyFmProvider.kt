package dev.myfm

import android.Manifest
import android.content.Context
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.os.Environment
import app.smallthingz.mcp.provider.McpCall
import app.smallthingz.mcp.provider.McpInputs
import app.smallthingz.mcp.provider.McpProviderService
import app.smallthingz.mcp.provider.McpTool
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.security.MessageDigest
import java.util.UUID
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.ThreadPoolExecutor
import java.util.concurrent.TimeUnit

class MyFmProvider : McpProviderService() {
    override fun registeredTools() = MyFmTools(applicationContext).tools()
}

/** Presentation only: recorded history is not a claim that a tool is presently authorized. */
internal fun recordedMcpScopeLabel(name: String): String = when (name) {
    "list_mounts" -> "View Download and linked device names"
    "list_files" -> "Browse names and sizes in Download and linked folders"
    "copy_files" -> "Copy between Download and linked folders (keep originals)"
    "move_files" -> "Move between Download and linked folders (delete verified originals)"
    "status" -> "Check your own transfer status"
    else -> "Recorded tool: $name"
}

private const val DOWNLOAD = "download"
private fun hash(text: String) = MessageDigest.getInstance("SHA-256").digest(text.toByteArray())
    .joinToString("") { (it.toInt() and 255).toString(16).padStart(2, '0') }

internal fun relativeParts(path: String): List<String> {
    if (path.isEmpty()) return emptyList()
    require(path.length <= 4096)
    return path.split('/').also { parts ->
        require(parts.size <= 128 && parts.all { part ->
            part.isNotBlank() && part != "." && part != ".." && part.length <= 255 &&
                part.none { it == '\\' || it.isISOControl() }
        })
    }
}

internal fun downloadChild(root: File, path: String): File {
    require(root.isAbsolute && root == root.canonicalFile && root.isDirectory)
    return relativeParts(path).fold(root) { dir, part ->
        val file = dir.resolve(part)
        require(file == file.canonicalFile && (file.isDirectory || file.isFile))
        file
    }
}

internal class MyFmTools(private val context: Context) {
    // Tool names, not caller-controlled flags, own the two different effect scopes.
    private enum class TransferMode(val move: Boolean) { COPY(false), MOVE(true) }

    private fun transferInputs() = McpInputs.none().string("request_id","Unique ID, reuse only for retries")
        .string("source_mount","Source ID from list_mounts").string("source_path","Relative file or folder path")
        .string("destination_mount","Other ID from list_mounts").string("destination_path","Relative destination folder, empty for root")
    private val resolver = context.contentResolver
    private val receipts by lazy { context.getSharedPreferences("mcp_transfers",Context.MODE_PRIVATE) }
    private val provider = MyFmProvider::class.java
    private val downloads get() = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS)

    private fun downloadsAllowed() = if (Build.VERSION.SDK_INT >= 30) Environment.isExternalStorageManager()
        else context.checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED

    private fun mounts() = try {
        DeviceCatalog(context).all().associateBy { hash(it.current.uri.toString()) }
    } catch (_: Exception) { emptyMap() }

    private fun resolve(files: RemoteFiles, id: String, path: String): Any {
        if (id == DOWNLOAD) {
            if (!downloadsAllowed()) throw SecurityException("Downloads unavailable")
            return downloadChild(downloads,path)
        }
        val mount = mounts()[id] ?: throw SecurityException("Device unavailable")
        return relativeParts(path).fold(mount.current.uri) { dir, part ->
            files.list(dir).singleOrNull { it.name == part }?.uri ?: throw IOException("Entry unavailable")
        }
    }

    private fun listMounts(call: McpCall): JSONObject {
        val rows = JSONArray()
        if (downloadsAllowed() && downloads.isDirectory && downloads == downloads.canonicalFile)
            rows.put(JSONObject().put("id",DOWNLOAD).put("name","Download").put("writable",true))
        for ((id,mount) in mounts()) rows.put(JSONObject().put("id",id)
            .put("name",mount.current.name.take(255)).put("writable",false))
        call.requireAccess()
        return McpTool.result("Available locations",JSONObject().put("mounts",rows))
    }

    private fun listFiles(call: McpCall, args: McpInputs.Values): JSONObject {
        val offset = args.integer("offset")
        if (offset !in 0L..Int.MAX_VALUE.toLong()) throw McpTool.InvalidArguments()
        val files = RemoteFiles(resolver,call::requireAccess)
        val rows = JSONArray()
        fun row(name: String, dir: Boolean, size: Long) {
            rows.put(JSONObject().put("name",name).put("directory",dir).put("size",if (dir) -1 else size))
        }
        val first = offset.toInt()
        val total = when (val dir = resolve(files,args.string("mount"),args.string("path"))) {
            is File -> {
                val items = dir.listFiles()?.filter { it.canonicalFile == it && (it.isFile || it.isDirectory) }
                    ?.sortedBy { it.name } ?: throw IOException("Cannot list folder")
                items.asSequence().drop(first).take(32).forEach { row(it.name,it.isDirectory,it.length()) }
                items.size
            }
            is Uri -> {
                val items = files.list(dir).sortedBy { it.name }
                items.asSequence().drop(first).take(32).forEach { row(it.name,it.directory,it.size) }
                items.size
            }
            else -> error("Invalid mount")
        }
        call.requireAccess()
        val page = JSONObject().put("items",rows).put("total",total)
        if (first < total - rows.length()) page.put("next_offset",first + rows.length())
        return McpTool.result("Folder entries",page)
    }

    fun tools() = listOf(
        McpTool.action("list_mounts","View available Download and linked device names.","2",
            McpInputs.none()) { call,_ -> listMounts(call) },
        McpTool.action("list_files","Browse file and folder names and sizes in Download or linked folders.","2",
            McpInputs.none().string("mount","ID from list_mounts").string("path","Relative folder path, empty for root")
                .integer("offset","Start at zero, then use next_offset")) { call,args ->
            try { listFiles(call,args) }
            catch (_: IllegalArgumentException) { throw McpTool.InvalidArguments() }
            catch (_: IOException) { McpTool.error("Check the folder and its connection.","folder_unavailable") }
        },
        McpTool.action("copy_files","Copy files between Download and linked folders, without deleting the source.","2",
            transferInputs()) { call,args -> enqueue(call,args,TransferMode.COPY) },
        McpTool.action("move_files","Move files between Download and linked folders, deleting the verified source.","2",
            transferInputs()) { call,args -> enqueue(call,args,TransferMode.MOVE) },
        McpTool.action("status","Check the status of your own queued transfers.","2",
            McpInputs.none().string("request_id","ID supplied to transfer")) { call,args ->
            val id = args.string("request_id")
            val record = receipt(key(call,id))
            call.requireAccess()
            if (record == null) McpTool.error("Unknown transfer.","not_found") else reply(id,record)
        }
    )

    private fun key(call: McpCall, id: String): String {
        if (id.length !in 1..128 || id.isBlank() || id.any { it.isISOControl() }) throw McpTool.InvalidArguments()
        val caller = call.caller
        return hash("${caller.uid}:${caller.packageName}:${caller.firstInstallTime}:${caller.signerSha256}:$id")
    }

    private fun save(key: String, record: JSONObject) {
        check(receipts.edit().putString(key,record.toString()).commit()) { "Cannot record transfer" }
    }

    private fun reply(id: String, record: JSONObject): JSONObject {
        val state = record.getString("state")
        return McpTool.result("Transfer $state",JSONObject().put("request_id",id).put("state",state))
    }

    // The SDK serializes calls per provider. Workers survive service unbinding, never process death.
    private fun receipt(key: String): JSONObject? {
        if (!reconciled) {
            for ((k,value) in receipts.all) {
                val record = JSONObject(value as String)
                if (record.has("instance")) {
                    if (record.getString("state") in listOf("queued","running","starting"))
                        record.put("state","interrupted")
                    retire(k,record)
                }
            }
            reconciled = true
        }
        return receipts.getString(key,null)?.let { JSONObject(it) }
    }

    private fun retire(key: String, record: JSONObject) {
        save(key,record)
        if (record.has("reference"))
            McpProviderService.releaseJobAccess(context,provider,key,record.getString("reference"))
        else McpProviderService.releaseAbandonedJobAccess(context,provider,key,record.getString("instance"))
        record.remove("reference")
        record.remove("instance")
        save(key,record)
    }

    private fun enqueue(call: McpCall, args: McpInputs.Values, mode: TransferMode): JSONObject {
        val id = args.string("request_id")
        val key = key(call,id)
        val from = args.string("source_mount")
        val source = args.string("source_path")
        val to = args.string("destination_mount")
        val destination = args.string("destination_path")
        val move = mode.move
        try {
            require(from != to && relativeParts(source).isNotEmpty())
            relativeParts(destination)
        } catch (_: IllegalArgumentException) { throw McpTool.InvalidArguments() }
        val fingerprint = hash(JSONArray().put(from).put(source).put(to).put(destination).put(move).toString())
        receipt(key)?.let {
            return if (it.getString("plan") == fingerprint) reply(id,it)
                else McpTool.error("Request ID already used for another transfer.","conflict")
        }
        val available = mounts()
        if (listOf(from,to).any { if (it == DOWNLOAD) !downloadsAllowed() else it !in available })
            return McpTool.error("Check device access.","mount_unavailable")

        // Centeral enforces peer and folder access at each operation.
        fun checkMounts() {
            if ((from == DOWNLOAD || to == DOWNLOAD) && !downloadsAllowed()) throw SecurityException()
        }
        val instance = UUID.randomUUID().toString()
        val record = JSONObject().put("plan",fingerprint).put("instance",instance).put("state","starting")
        call.requireAccess()
        save(key,record)
        try {
            val reference = call.captureForJob(key,instance)
            save(key,record.put("reference",reference).put("state","queued"))
            val result = reply(id,record)
            worker.execute {
                fun checkGrant() {
                    McpProviderService.requireJobAccess(context,provider,key,reference)
                    checkMounts()
                }
                val state = try {
                    checkGrant()
                    save(key,record.put("state","running"))
                    val files = RemoteFiles(resolver,::checkGrant)
                    val input = resolve(files,from,source)
                    val output = resolve(files,to,destination)
                    files.paste(input,output,move)
                    "completed"
                } catch (error: Exception) {
                    when {
                        generateSequence<Throwable>(error) { it.cause }.any { it is SecurityException } -> "access_lost"
                        error.message?.startsWith("Copy verified.") == true -> "move_incomplete"
                        error.message?.contains("partial files") == true -> "partial"
                        else -> "failed"
                    }
                }
                try {
                    retire(key,record.put("state",state))
                } catch (_: Exception) {
                    // Keep the durable instance for reconciliation after restart.
                    android.util.Log.w("MyFm","Transfer receipt cleanup pending")
                }
            }
            return result
        } catch (e: Exception) {
            retire(key,record.put("state","not_queued"))
            throw e
        }
    }

    companion object {
        private var reconciled = false
        private val worker = ThreadPoolExecutor(1,1,15,TimeUnit.SECONDS,ArrayBlockingQueue(8)) {
            Thread(it,"MyFm transfer")
        }.apply { allowCoreThreadTimeOut(true) }
    }
}
