package dev.myfm

import android.app.Activity
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.pm.PackageInstaller
import android.content.pm.PackageInstaller.SessionParams
import android.net.Uri
import android.os.Build
import android.provider.Settings
import android.widget.Toast
import java.io.File
import java.io.InputStream
import java.util.zip.ZipEntry
import java.util.zip.ZipFile

internal fun selectApks(entries: List<ZipEntry>, supportedAbis: List<String>): List<ZipEntry> {
    val apks = entries.filter { it.name.endsWith(".apk", true) }
    apks.firstOrNull { it.name.equals("universal.apk", true) }?.let { return listOf(it) }
    val splits = apks.filter { it.name.startsWith("splits/") }.ifEmpty { apks }
    require(splits.isNotEmpty()) { "No APK in package" }
    require(splits.none { it.name.startsWith("standalones/") } || splits.size == 1) {
        "Multiple standalone APK variants"
    }
    val abiPattern = Regex("""[.-](arm64_v8a|armeabi_v7a|armeabi|x86_64|x86|riscv64)\.apk$""")
    fun abi(entry: ZipEntry) = abiPattern.find(entry.name)?.groupValues?.get(1)
    val included = splits.mapNotNull(::abi).toSet()
    if (included.isEmpty()) return splits
    val selected = supportedAbis.map { it.replace('-', '_') }.firstOrNull { it in included }
        ?: error("Package does not support this CPU")
    return splits.filter { abi(it) == null || abi(it) == selected }
}

internal fun installPackage(activity: Activity, file: File) {
    if (!activity.packageManager.canRequestPackageInstalls()) {
        activity.runOnUiThread {
            activity.startActivity(Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                Uri.parse("package:${activity.packageName}")))
        }
        error("Allow installs from MyFm, then retry")
    }
    val installer = activity.packageManager.packageInstaller
    val id = installer.createSession(SessionParams(SessionParams.MODE_FULL_INSTALL))
    try {
        installer.openSession(id).use { session ->
            fun stage(index: Int, size: Long, source: InputStream) {
                source.use {
                    session.openWrite("$index.apk", 0, size).use { out ->
                        source.copyTo(out, 128 * 1024)
                        session.fsync(out)
                    }
                }
            }
            if (file.extension.equals("apk", true)) stage(0, file.length(), file.inputStream())
            else ZipFile(file).use { zip ->
                val entries = selectApks(zip.entries().toList(), Build.SUPPORTED_ABIS.toList())
                entries.forEachIndexed { i, entry -> stage(i, entry.size, zip.getInputStream(entry)) }
            }
            val flags = if (Build.VERSION.SDK_INT >= 31) PendingIntent.FLAG_MUTABLE else 0
            val callback = PendingIntent.getBroadcast(activity, id,
                Intent(activity, InstallReceiver::class.java), flags or PendingIntent.FLAG_UPDATE_CURRENT)
            session.commit(callback.intentSender)
        }
    } catch (error: Throwable) {
        runCatching { installer.abandonSession(id) }
        throw error
    }
}

class InstallReceiver : BroadcastReceiver() {
    @Suppress("DEPRECATION")
    override fun onReceive(context: Context, intent: Intent) {
        val status = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE)
        if (status == PackageInstaller.STATUS_PENDING_USER_ACTION) {
            val prompt = intent.getParcelableExtra<Intent>(Intent.EXTRA_INTENT) ?: return
            context.startActivity(prompt.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
            return
        }
        val message = when (status) {
            PackageInstaller.STATUS_SUCCESS -> "App installed"
            PackageInstaller.STATUS_FAILURE_ABORTED -> "Install canceled"
            else -> intent.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE) ?: "Install failed"
        }
        Toast.makeText(context, message, Toast.LENGTH_LONG).show()
    }
}
