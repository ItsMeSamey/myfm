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
    @Test fun copyAndDeleteAreIndependentExplicitPermissions() {
        val tools = MyFmTools(RuntimeEnvironment.getApplication()).tools().associateBy { it.name }
        assertEquals(setOf("list_mounts","list_files","copy_files","move_files","status"), tools.keys)
        assertFalse(tools.containsKey("transfer"))
        assertTrue(tools.getValue("copy_files").scope.contains("without deleting"))
        assertTrue(tools.getValue("move_files").scope.contains("deleting the verified source"))
    }
}
