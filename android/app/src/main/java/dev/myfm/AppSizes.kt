package dev.myfm

import android.Manifest
import android.app.AppOpsManager
import android.app.usage.StorageStatsManager
import android.content.Context
import android.content.pm.PackageManager
import android.os.Process
import android.os.storage.StorageManager
import android.os.SystemClock
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.ensureActive
import java.io.IOException

data class AppUsage(val name: String, val id: String, val bytes: Long, val data: Long, val cache: Long,
                    val iconSource: String = "")

object AppSizes {
    @Suppress("DEPRECATION")
    fun allowed(context: Context): Boolean {
        val ops = context.getSystemService(AppOpsManager::class.java) ?: return false
        return when (ops.checkOpNoThrow(AppOpsManager.OPSTR_GET_USAGE_STATS, Process.myUid(), context.packageName)) {
            AppOpsManager.MODE_ALLOWED -> true
            AppOpsManager.MODE_DEFAULT -> context.checkSelfPermission(Manifest.permission.PACKAGE_USAGE_STATS) ==
                PackageManager.PERMISSION_GRANTED
            else -> false
        }
    }

    private val lock = Mutex()
    @Volatile private var snapshot = emptyList<AppUsage>()
    private var expires = 0L

    private fun permitted(context: Context): Boolean {
        if (allowed(context)) return true
        snapshot = emptyList()
        return false
    }

    // IO thread. A preview must never wait for an in-flight StorageStats scan.
    fun cached(context: Context): List<AppUsage> {
        if (!permitted(context)) return emptyList()
        return snapshot
    }

    suspend fun scan(context: Context, force: Boolean = false): List<AppUsage> = lock.withLock {
        if (!permitted(context)) throw SecurityException("Usage access required")
        val recent = snapshot
        if (!force && recent.isNotEmpty() && SystemClock.elapsedRealtime() < expires) return@withLock recent
        val rows = collect(context)
        currentCoroutineContext().ensureActive()
        if (!permitted(context)) throw SecurityException("Usage access required")
        snapshot = rows
        expires = SystemClock.elapsedRealtime() + 60_000
        if (!permitted(context)) throw SecurityException("Usage access required")
        rows
    }

    @Suppress("DEPRECATION")
    private suspend fun collect(context: Context): List<AppUsage> {
        val manager = context.getSystemService(StorageStatsManager::class.java) ?: error("Storage stats unavailable")
        val pm = context.packageManager
        val user = Process.myUserHandle()
        val job = currentCoroutineContext()
        val results = mutableListOf<AppUsage>()
        for (app in pm.getInstalledApplications(0)) {
            job.ensureActive()
            val id = app.packageName
            val stats = try {
                manager.queryStatsForPackage(app.storageUuid ?: StorageManager.UUID_DEFAULT, id, user)
            } catch (_: PackageManager.NameNotFoundException) {
                continue
            } catch (_: IOException) {
                continue
            } catch (e: SecurityException) {
                if (!permitted(context)) throw e
                continue
            }
            // Android includes cache in dataBytes. Display each byte only once.
            val data = stats.dataBytes.coerceAtLeast(0)
            val cache = stats.cacheBytes.coerceIn(0, data)
            val total = stats.appBytes.coerceAtLeast(0) + data
            results += AppUsage(app.loadLabel(pm).toString(), id, total, data - cache, cache, app.sourceDir.orEmpty())
        }
        job.ensureActive()
        if (results.isEmpty()) throw IOException("No app sizes available")
        return results.sortedByDescending { it.bytes }
    }
}
