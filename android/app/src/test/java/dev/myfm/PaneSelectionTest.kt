package dev.myfm

import org.junit.Assert.*
import org.junit.Test

class PaneSelectionTest {
    private data class Pane(val route: String)
    private data class Item(val key: FileSelectionKey,val name:String,val copyable:Boolean=true)

    private fun file(name:String,folder:Boolean=false) = Item(FileSelectionKey("file:Local","/source/$name",folder),name)
    private fun remote(provider:String,id:String) = Item(FileSelectionKey("remote","content://$provider/document/$id",false),id)
    private fun snapshot(vararg items:Item) = items.asSequence().map { it.key to it }

    @Test fun iconToggleMultiSelectionAndSeparatePaneOwners() {
        val a = Pane("/source")
        val b = Pane("/source") // duplicated pane: equal route but different owner
        val left = PaneSelection<Pane,FileSelectionKey,Item>()
        val right = PaneSelection<Pane,FileSelectionKey,Item>()
        val f = file("file")
        val folder = file("folder",true)
        left.bind(a); right.bind(b)
        assertEquals(true,left.toggle(a,f.key,f))
        assertEquals(true,left.toggle(a,folder.key,folder))
        assertEquals(2,left.size)
        assertEquals(true,right.toggle(b,folder.key,folder))
        assertEquals(1,right.size)
        // Neither pane switch calls close/retire on the other selection.
        left.bind(a); right.bind(b); left.bind(a)
        assertTrue(left.contains(a,f.key))
        assertTrue(left.contains(a,folder.key))
        assertFalse(right.contains(b,f.key))
        assertEquals(false,left.toggle(a,f.key,f))
        assertFalse(left.contains(a,f.key))
        assertTrue(left.contains(a,folder.key))
        left.clear(a)
        assertEquals(0,left.size)
        assertTrue(right.contains(b,folder.key))
    }

    @Test fun routeReplacementCloseAndLateClickCannotCrossOwners() {
        val original=Pane("/source")
        val other=Pane("/other")
        val selection=PaneSelection<Pane,FileSelectionKey,Item>()
        val f=file("file")
        selection.bind(original)
        selection.toggle(original,f.key,f)
        selection.bind(other)
        assertEquals(0,selection.size)
        assertNull(selection.toggle(original,f.key,f))
        assertFalse(selection.contains(other,f.key))
        selection.toggle(other,f.key,f)
        assertFalse(selection.reconcile(original,emptySequence()) { false })
        selection.clear(original)
        assertTrue(selection.contains(other,f.key))
        selection.close()
        assertEquals(0,selection.size)
        assertNull(selection.toggle(other,f.key,f))
    }

    @Test fun completeListingsPruneMissingButSearchAndHiddenDoNotLoseSelection() {
        val owner=Pane("/source")
        val selection=PaneSelection<Pane,FileSelectionKey,Item>()
        val visible=file("visible")
        val hidden=file(".secret")
        val removed=file("removed")
        selection.bind(owner)
        for (item in listOf(visible,hidden,removed)) selection.toggle(owner,item.key,item)
        // A loading placeholder, cached preview or search result is not an authoritative listing.
        selection.bind(owner)
        assertEquals(3,selection.size)
        val updated=visible.copy(name="visible")
        assertTrue(selection.reconcile(owner,snapshot(updated)) { it.name.startsWith('.') })
        assertFalse(selection.contains(owner,removed.key))
        assertTrue(selection.contains(owner,hidden.key))
        assertEquals(2,selection.size)
        assertNull(selection.available(owner)) // hidden item omitted; do not silently copy subset
        assertFalse(selection.reconcile(owner,snapshot(hidden,updated)) { false })
        assertEquals(listOf(updated,hidden),selection.available(owner))
        val changedType=visible.copy(key=visible.key.copy(directory=true))
        assertTrue(selection.reconcile(owner,snapshot(changedType,hidden)) { false })
        assertEquals(listOf(hidden),selection.available(owner))
    }

    @Test fun remoteIdentitiesAndAllOrNothingCopyAdmission() {
        val owner=Pane("linked")
        val selection=PaneSelection<Pane,FileSelectionKey,Item>()
        val one=remote("host-one","same")
        val two=remote("host-two","same").copy(copyable=false)
        selection.bind(owner)
        selection.toggle(owner,one.key,one)
        selection.toggle(owner,two.key,two)
        assertEquals(2,selection.size)
        assertNull(selection.mapAvailable(owner) { it.name.takeIf { _ -> it.copyable } })
        selection.toggle(owner,two.key,two)
        assertEquals(listOf(one.name),selection.mapAvailable(owner) { it.name.takeIf { _ -> it.copyable } })
        selection.reconcile(owner,emptySequence()) { false }
        assertEquals(0,selection.size)
        assertNull(selection.available(owner))
    }
}
