package dev.myfm

import android.Manifest
import android.app.AppOpsManager
import android.app.usage.StorageStatsManager
import android.content.Context
import android.content.pm.PackageManager
import android.os.Process
import android.os.storage.StorageManager
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.ensureActive
import java.io.IOException

data class AppUsage(val name: String, val id: String, val bytes: Long, val data: Long, val cache: Long)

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

    @Suppress("DEPRECATION")
    suspend fun scan(context: Context): List<AppUsage> {
        if (!allowed(context)) throw SecurityException("Usage access required")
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
                if (!allowed(context)) throw e
                continue
            }
            // Android includes cache in dataBytes. Display each byte only once.
            val data = stats.dataBytes.coerceAtLeast(0)
            val cache = stats.cacheBytes.coerceIn(0, data)
            val total = stats.appBytes.coerceAtLeast(0) + data
            results += AppUsage(app.loadLabel(pm).toString(), id, total, data - cache, cache)
        }
        job.ensureActive()
        if (results.isEmpty()) throw IOException("No app sizes available")
        return results.sortedByDescending { it.bytes }
    }
}
