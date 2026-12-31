package dev.myfm

import java.io.File
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class ExportBudgetTest {
    @get:Rule val temp = TemporaryFolder()
    private val budget = ExportBudget(10)
    private fun export(name: String, size: Int) = budget.write(temp.root, size.toLong()) {
        File(temp.newFolder(name), "file").writeBytes(ByteArray(size))
    }

    @Test fun reusesAccountingWhileExportsFit() {
        val cache = object : File(temp.root.path) {
            var scans = 0
            override fun listFiles(): Array<File>? {
                scans++
                return super.listFiles()
            }
        }
        repeat(10) { i ->
            budget.write(cache, 1) { File(temp.newFolder("$i"), "file").writeBytes(byteArrayOf(1)) }
        }
        assertEquals(1, cache.scans)
    }

    @Test fun countsExistingFilesAndEvictsOldestOnlyUnderPressure() {
        val old = temp.newFolder("old")
        File(old, "file").writeBytes(ByteArray(4))
        assertTrue(old.setLastModified(10000))
        export("next", 6)
        assertTrue(old.exists())
        export("last", 4)
        assertFalse(old.exists())
        assertTrue(File(temp.root, "next/file").exists())
    }

    @Test fun systemCleanupDoesNotCauseUnnecessaryEviction() {
        export("first", 5)
        export("second", 5)
        assertTrue(File(temp.root, "second").deleteRecursively())
        export("third", 5)
        assertTrue(File(temp.root, "first/file").exists())
    }

    @Test fun failedCopyIsIncludedInNextScan() {
        export("first", 1)
        assertThrows(IllegalStateException::class.java) {
            budget.write(temp.root, 9) {
                File(temp.newFolder("partial"), "file").writeBytes(ByteArray(8))
                error("interrupted")
            }
        }
        export("last", 5)
        assertFalse(File(temp.root, "partial").exists())
    }
}
