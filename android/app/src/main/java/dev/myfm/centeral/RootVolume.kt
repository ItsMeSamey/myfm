package dev.myfm.centeral

import android.content.*
import android.content.pm.PackageManager
import android.net.Uri
import android.os.*
import android.os.Process
import java.io.File
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit

// Only the same-signer Centeral host can use the current MyFM root session.
// File names and requests go over stdin, never through shell arguments.
class RootVolume : ContentProvider() {
    companion object {
        @Volatile var enabled = false
        private val timeout by lazy { Executors.newSingleThreadScheduledExecutor() }
    }
    override fun onCreate() = true
    override fun call(method: String, arg: String?, extras: Bundle?): Bundle {
        if (Build.VERSION.SDK_INT < 34) throw UnsupportedOperationException("Centeral requires Android 14")
        val host = "com.smallthingz.centeral"
        val pm = requireNotNull(context).packageManager
        check(callingPackage == host && pm.checkSignatures(Process.myUid(),Binder.getCallingUid()) == PackageManager.SIGNATURE_MATCH)
        if (method == "status") return Bundle().apply { putBoolean("enabled",enabled) }
        check(enabled && method == "volume")
        val data = requireNotNull(extras?.getByteArray("request"))
        require(data.size <= 640000)
        val key = Binder.clearCallingIdentity()
        try {
            val binary = File(pm.getApplicationInfo(host,0).nativeLibraryDir,"libcenteral-folders.so")
            check(binary.isFile && binary.canonicalFile == binary && !binary.path.contains("'"))
            val user = Environment.getExternalStorageDirectory().name.toInt()
            check(user >= 0)
            val child = ProcessBuilder("su","-c","exec '${binary.path}' --root-volume $user")
                .redirectError(ProcessBuilder.Redirect.to(File("/dev/null"))).start()
            val alarm = timeout.schedule({ child.destroyForcibly() },12,TimeUnit.SECONDS)
            try {
                child.outputStream.use { it.write(data) }
                val out = child.inputStream.use { it.readNBytes(700001) }
                check(enabled && out.size in 1..700000 && child.waitFor(1,TimeUnit.SECONDS) && child.exitValue()==0)
                return Bundle().apply { putByteArray("reply",out) }
            } finally {
                alarm.cancel(false)
                if (child.isAlive) child.destroyForcibly()
            }
        } finally { Binder.restoreCallingIdentity(key) }
    }
    override fun query(uri: Uri, columns: Array<out String>?, where: String?, args: Array<out String>?, sort: String?) = null
    override fun insert(uri: Uri, values: ContentValues?) = null
    override fun update(uri: Uri, values: ContentValues?, where: String?, args: Array<out String>?) = 0
    override fun delete(uri: Uri, where: String?, args: Array<out String>?) = 0
    override fun getType(uri: Uri) = null
}
