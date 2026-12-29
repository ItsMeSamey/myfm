package dev.myfm

import java.nio.file.Files
import java.nio.file.attribute.FileTime
import kotlinx.coroutines.CancellationException
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class DirectFolderCountTest {
    @get:Rule val tmp=TemporaryFolder()
    @Test fun directChildrenOnlyAndExactEmpty() {
        val root=tmp.newFolder("owned").canonicalFile
        assertEquals(DirectFolderCount(0,true),DirectFolderCounts.count(root,requireNotNull(LocalFileReceipt.read(root)),{false}))
        root.resolve("regular").writeText("file")
        root.resolve("nested/deep/sub").mkdirs();root.resolve("nested/deep/sub/file").writeText("nested")
        root.resolve(".hidden").writeText("hidden")
        root.resolve(".MyFM-Trash").mkdir()
        Files.createSymbolicLink(root.resolve("link").toPath(),root.resolve("nested").toPath())
        val expected=requireNotNull(LocalFileReceipt.read(root))
        assertEquals(DirectFolderCount(4,true),DirectFolderCounts.count(root,expected,{false}))
        assertEquals("4 items",DirectFolderCount(4,true).label());assertEquals("1 item",DirectFolderCount(1,true).label())
    }
    @Test fun actualBoundedPrefixAndCancel() {
        val root=tmp.newFolder("wide").canonicalFile
        repeat(30){root.resolve("item-$it").writeText("")}
        val expected=requireNotNull(LocalFileReceipt.read(root))
        val start=System.nanoTime()
        assertEquals(DirectFolderCount(30,true),DirectFolderCounts.count(root,expected,{false}))
        println("actual 30 direct entries observed in ${(System.nanoTime()-start)/1000}us; bounded prefix follows")
        val result=DirectFolderCounts.count(root,expected,{false},maxEntries=7)
        assertEquals(DirectFolderCount(7,false),result);assertEquals("≥ 7 items",result!!.label())
        var calls=0
        assertThrows(CancellationException::class.java){DirectFolderCounts.count(root,expected,{++calls>5})}
        assertNull(DirectFolderCounts.count(root,expected,{false},budgetNanos=1,now={(++calls).toLong()}))
    }
    @Test fun replacedDirectoryAndConcurrentStampRejected() {
        val root=tmp.newFolder("old").canonicalFile;root.resolve("a").writeText("a")
        val old=requireNotNull(LocalFileReceipt.read(root))
        Files.move(root.toPath(),tmp.root.resolve("held").toPath());assertTrue(root.mkdir())
        root.resolve("foreign").writeText("foreign")
        assertNull(DirectFolderCounts.count(root,old,{false}))
        val expected=requireNotNull(LocalFileReceipt.read(root));var clockCalls=0
        val result=DirectFolderCounts.count(root,expected,{false},now={
            if(++clockCalls==2) Files.setLastModifiedTime(root.toPath(),FileTime.fromMillis(expected.modified.toMillis()+10_000))
            clockCalls.toLong()
        })
        assertNull(result);assertEquals("foreign",root.resolve("foreign").readText())
    }
}
