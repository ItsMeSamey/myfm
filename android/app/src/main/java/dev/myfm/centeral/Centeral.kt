package dev.myfm.centeral

import android.content.Context
import android.net.Uri
import android.os.Binder
import android.os.Bundle
import android.os.CancellationSignal
import android.provider.DocumentsContract
import java.io.DataInputStream
import java.io.DataOutputStream
import java.io.FileInputStream
import java.io.FileOutputStream
import org.json.JSONArray
import org.json.JSONObject

private const val PACKAGE = "com.smallthingz.centeral"
internal const val BLOCK = 256 * 1024
internal val accountId = Regex("[a-f0-9]{64}")

internal fun devicesTree(context: Context): Uri {
    val account = Centeral(context).account()
    return DocumentsContract.buildTreeDocumentUri(context.packageName + ".centeral", "devices_$account")
}

internal interface Folders {
    fun account(): String
    fun list(id: String?): JSONArray
    fun stat(id: String, signal: CancellationSignal? = null): JSONObject
    fun read(id: String, offset: Long, length: Int, signal: CancellationSignal?): ByteArray
    fun thumbnail(id:String, version:String, signal:CancellationSignal?):ByteArray =
        throw UnsupportedOperationException("Remote thumbnail unavailable")
    fun change(op: String, id: String, fields: JSONObject.() -> Unit = {}): JSONObject
}

internal class Centeral(private val context: Context) : Folders {
    private val uri = Uri.parse("content://$PACKAGE.folders")
    private val resolver = context.contentResolver

    private inline fun <T> connected(block: () -> T): T {
        val identity = Binder.clearCallingIdentity()
        try {
            val pm = context.packageManager
            check(pm.resolveContentProvider(uri.authority!!, 0)?.packageName == PACKAGE) { "Centeral is required" }
            return block()
        } finally { Binder.restoreCallingIdentity(identity) }
    }

    fun shares(remove: String? = null, account: String? = null): Bundle = connected {
        val args = if (remove == null) null else Bundle().apply {
            require(account != null && accountId.matches(account))
            putString("account", account)
        }
        requireNotNull(resolver.call(uri, if (remove == null) "local" else "remove", remove, args))
    }

    override fun account() = connected {
        requireNotNull(resolver.call(uri,"identity",null,null)?.getString("account")).also { require(accountId.matches(it)) }
    }

    // Centeral accepts one length-prefixed JSON request per socket. Reads return raw bytes.
    private fun exchange(request: JSONObject, signal: CancellationSignal? = null, limit: Int = 800000,
        cancelRead:Boolean = false) = connected {
        signal?.throwIfCanceled()
        val payload = request.toString().toByteArray()
        require(payload.size in 1 until 600000)
        requireNotNull(resolver.openFileDescriptor(Uri.withAppendedPath(uri, "request"), "rw", signal)).use {
            if(cancelRead)signal?.setOnCancelListener {
                runCatching { android.system.Os.shutdown(it.fileDescriptor,android.system.OsConstants.SHUT_RDWR) }
                runCatching { it.close() }
            }
            try {
            val output = DataOutputStream(FileOutputStream(it.fileDescriptor))
            output.writeInt(payload.size)
            output.write(payload)
            val input = DataInputStream(FileInputStream(it.fileDescriptor))
            val length = input.readInt()
            require(length in 0..limit)
            ByteArray(length).also { bytes ->
                input.readFully(bytes)
                signal?.throwIfCanceled()
            }
            } finally { if(cancelRead)signal?.setOnCancelListener(null) }
        }
    }

    private fun request(op: String, id: String) = JSONObject().put("op", op).put("id", id)

    override fun list(id: String?): JSONArray {
        val query = if (id == null) JSONObject().put("op", "roots") else request("list", id)
        return JSONArray(exchange(query).decodeToString()).also { require(it.length() <= 1024) }
    }

    override fun stat(id: String, signal: CancellationSignal?) =
        JSONObject(exchange(request("stat", id), signal).decodeToString()).also { require(it.getString("id") == id) }

    override fun read(id: String, offset: Long, length: Int, signal: CancellationSignal?): ByteArray {
        require(offset >= 0 && length in 1..BLOCK)
        return exchange(request("read", id).put("offset", offset).put("length", length), signal, length)
    }

    override fun thumbnail(id:String, version:String, signal:CancellationSignal?):ByteArray {
        require(version.matches(Regex("[a-f0-9]{64}")))
        val png=exchange(request("thumbnail",id).put("edge",128).put("version",version),signal,96*1024,true)
        require(png.size>=33 && png.copyOfRange(0,8).contentEquals(byteArrayOf(0x89.toByte(),80,78,71,13,10,26,10)))
        val header=java.nio.ByteBuffer.wrap(png)
        require(header.getInt(8)==13 && header.getInt(12)==0x49484452 &&
            header.getInt(16) in 1..128 && header.getInt(20) in 1..128)
        return png
    }

    override fun change(op: String, id: String, fields: JSONObject.() -> Unit) =
        JSONObject(exchange(request(op, id).apply(fields)).decodeToString()).also {
            if (it.optString("error") == "desktop_review") error("Review this file on the PC")
            check(!it.has("error")) { "Device declined the operation" }
        }
}
