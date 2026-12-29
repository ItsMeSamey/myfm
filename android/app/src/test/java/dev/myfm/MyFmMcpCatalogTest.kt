package dev.myfm

import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class MyFmMcpCatalogTest {
    @Test fun discoveryUsesDescribedV2ProviderAndPrivateSharedConsentTheme() {
        val app=RuntimeEnvironment.getApplication()
        val pm=app.packageManager
        val provider=pm.getServiceInfo(android.content.ComponentName(app,MyFmProvider::class.java),
            android.content.pm.PackageManager.GET_META_DATA)
        assertTrue(provider.exported)
        assertEquals(2,provider.metaData.getInt("app.smallthingz.mcp.android.v1.ACCESS_CONTROL_VERSION"))
        val description=pm.getText(provider.packageName,provider.descriptionRes,provider.applicationInfo).toString()
        assertTrue(description.contains("Download"));assertTrue(description.contains("separately permit"))
        val consent=pm.getActivityInfo(android.content.ComponentName(app,"app.smallthingz.mcp.provider.McpConsentActivity"),0)
        assertFalse(consent.exported)
        assertEquals(provider.processName,consent.processName)
        val theme=app.resources.getIdentifier("McpConsentTheme","style",app.packageName)
        assertTrue(theme!=0);assertEquals(theme,consent.theme)
    }

    @Test fun recordedScopeLabelsDescribeOnlyExactStoredToolNames() {
        val exact=listOf("list_mounts","copy_files","move_files","status","retired_tool")
        assertEquals(listOf("View Download and linked device names","Copy between Download and linked folders (keep originals)",
            "Move between Download and linked folders (delete verified originals)","Check your own transfer status","Recorded tool: retired_tool"),
            exact.map(::recordedMcpScopeLabel))
        assertEquals("Browse names and sizes in Download and linked folders",recordedMcpScopeLabel("list_files"))
        assertEquals(listOf("Copy between Download and linked folders (keep originals)"),listOf("copy_files").map(::recordedMcpScopeLabel))
        assertEquals(emptyList<String>(),emptyList<String>().map(::recordedMcpScopeLabel))
    }

    @Test fun copyAndDeleteAreIndependentExplicitPermissions() {
        val tools = MyFmTools(RuntimeEnvironment.getApplication()).tools().associateBy { it.name }
        assertEquals(setOf("list_mounts","list_files","copy_files","move_files","status"), tools.keys)
        assertFalse(tools.containsKey("transfer"))
        assertTrue(tools.getValue("copy_files").scope.contains("without deleting"))
        assertTrue(tools.getValue("move_files").scope.contains("deleting the verified source"))
    }
}
