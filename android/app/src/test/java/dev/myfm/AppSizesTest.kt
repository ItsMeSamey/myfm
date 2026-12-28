package dev.myfm

import android.app.AppOpsManager
import android.app.usage.StorageStats
import android.app.usage.StorageStatsManager
import android.os.Process
import android.os.storage.StorageManager
import kotlinx.coroutines.runBlocking
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.util.ReflectionHelpers

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class AppSizesTest {
    private val app = RuntimeEnvironment.getApplication()

    private fun access(mode: Int) {
        shadowOf(app.getSystemService(AppOpsManager::class.java))
            .setMode(AppOpsManager.OPSTR_GET_USAGE_STATS,Process.myUid(),app.packageName,mode)
    }

    @Test fun previewIsRevalidatedAndForceBypassesMemory() {
        access(AppOpsManager.MODE_ALLOWED)
        val manager = shadowOf(app.getSystemService(StorageStatsManager::class.java))
        fun setSize(bytes: Long) {
            val stats = ReflectionHelpers.newInstance(StorageStats::class.java)
            ReflectionHelpers.setField(stats,"codeBytes",bytes)
            ReflectionHelpers.setField(stats,"dataBytes",30L)
            ReflectionHelpers.setField(stats,"cacheBytes",10L)
            manager.addStorageStats(app.applicationInfo.storageUuid ?: StorageManager.UUID_DEFAULT,
                app.packageName, Process.myUserHandle(),stats)
        }
        setSize(100)
        val first = runBlocking { AppSizes.scan(app) }.single()
        assertEquals(130L,first.bytes)
        assertEquals(20L,first.data)
        assertEquals(10L,first.cache)
        setSize(200)
        assertEquals(first,runBlocking { AppSizes.scan(app) }.single())
        val fresh = runBlocking { AppSizes.scan(app,true) }
        assertEquals(230L,fresh.single().bytes)
        assertEquals(fresh,AppSizes.cached(app))
        access(AppOpsManager.MODE_IGNORED)
        assertTrue(AppSizes.cached(app).isEmpty())
        assertThrows(SecurityException::class.java) { runBlocking { AppSizes.scan(app) } }
    }

}
