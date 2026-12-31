package dev.myfm

import org.junit.Assert.*
import org.junit.Test

class PaneSelectionTest {
    private data class Pane(val route: String)
    private data class Item(val key: FileSelectionKey,val name:String,val copyable:Boolean=true)

    private fun file(name:String,folder:Boolean=false) = Item(FileSelectionKey("file:Local","/source/$name",folder),name)
    private fun remote(provider:String,id:String) = Item(FileSelectionKey("remote","content://$provider/document/$id",false),id)
    private fun snapshot(vararg items:Item) = items.asSequence().map { it.key to it }

    @Test fun refreshStopsAtLastSelectedKeyAndKeepsFirstMatch() {
        val owner = Pane("/source")
        val selection = PaneSelection<Pane,FileSelectionKey,Item> { _,item -> item.copyable }
        val first = file("one")
        val second = file("two")
        val updated = first.copy(name="updated")
        selection.bind(owner)
        selection.toggle(owner,first.key,first)
        selection.toggle(owner,second.key,second)
        val listing = sequence {
            yield(updated.key to updated)
            yield(first.key to first.copy(copyable=false))
            yield(second.key to second)
            error("A fully matched selection must not scan the tail")
        }
        assertFalse(selection.reconcile(owner,listing) { error("Nothing missing") })
        assertEquals(listOf(updated,second),selection.available(owner))
        assertTrue(selection.canMapAvailable(owner))
    }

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

    @Test fun successfulClipboardStageRetiresOnlyItsSourceAndPreservesFailure() {
        val a=Pane("/same");val b=Pane("/same")
        val one=file("one");val two=file("two");val other=file("other")
        val left=PaneSelection<Pane,FileSelectionKey,Item>();val right=PaneSelection<Pane,FileSelectionKey,Item>()
        left.bind(a);right.bind(b);left.toggle(a,one.key,one);left.toggle(a,two.key,two);right.toggle(b,other.key,other)
        var clipboard=listOf("old")
        assertFalse(left.stageAvailable(b,{it.name}) { clipboard=it })
        assertFalse(left.stageAvailable(a,{it.name.takeUnless { _ -> it==two }}) { clipboard=it })
        assertEquals(listOf("old"),clipboard);assertEquals(2,left.size)
        assertTrue(runCatching { left.stageAvailable(a,{it.name}) { error("publication failed") } }.isFailure)
        assertEquals(2,left.size);assertTrue(right.contains(b,other.key))
        assertTrue(left.stageAvailable(a,{it.name}) { clipboard=it })
        assertEquals(listOf("one","two"),clipboard);assertEquals(0,left.size)
        assertTrue(right.contains(b,other.key))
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

    @Test fun toolbarAdmissionChecksEachAdditionOnceAndNeverMaterializesClips() {
        val owner=Pane("/source")
        var eligibilityChecks=0
        var converted=0
        val n=20_000
        val selection=PaneSelection<Pane,FileSelectionKey,Item> { pane,item ->
            assertSame(owner,pane)
            eligibilityChecks++
            item.copyable
        }
        selection.bind(owner)
        assertFalse(selection.canMapAvailable(owner))
        val entries=List(n) { file("item-$it") }
        for ((i,item) in entries.withIndex()) {
            assertEquals(true,selection.toggle(owner,item.key,item))
            assertTrue(selection.canMapAvailable(owner))
            assertTrue(selection.canMapAvailable(owner))
            assertEquals(i+1,eligibilityChecks)
            assertEquals(0,converted)
        }
        val actual=selection.mapAvailable(owner) { converted++; it.name }
        assertEquals(n,actual?.size)
        assertEquals(n,converted)
        assertEquals(n,eligibilityChecks) // the explicit converter validates/materializes, not the cached predicate
        for ((i,item) in entries.withIndex()) {
            assertEquals(false,selection.toggle(owner,item.key,item))
            assertEquals(i<n-1,selection.canMapAvailable(owner))
        }
        assertEquals(n,eligibilityChecks)
        assertEquals(0,selection.size)
    }

    @Test fun eligibilityTracksHiddenRestorationMixedRowsAndExactOwners() {
        val owner=Pane("linked")
        val other=Pane("linked") // equal route, different owner
        var checks=0
        var converted=0
        val selection=PaneSelection<Pane,FileSelectionKey,Item> { _,item -> checks++; item.copyable }
        val visible=remote("host-one","visible")
        val hidden=remote("host-one",".hidden")
        val incompatible=remote("host-two","visible").copy(copyable=false)
        selection.bind(owner)
        selection.toggle(owner,visible.key,visible)
        selection.toggle(owner,hidden.key,hidden)
        assertTrue(selection.canMapAvailable(owner))
        assertFalse(selection.canMapAvailable(other))
        selection.toggle(owner,incompatible.key,incompatible)
        assertFalse(selection.canMapAvailable(owner))
        assertNull(selection.mapAvailable(owner) { converted++; it.name })
        assertEquals(0,converted)
        selection.toggle(owner,incompatible.key,incompatible)
        assertTrue(selection.canMapAvailable(owner))
        assertFalse(selection.reconcile(owner,snapshot(visible)) { it.name.startsWith('.') })
        assertTrue(selection.contains(owner,hidden.key))
        assertFalse(selection.canMapAvailable(owner))
        assertNull(selection.mapAvailable(owner) { converted++; it.name })
        assertEquals(0,converted)
        assertFalse(selection.reconcile(owner,snapshot(visible)) { it.name.startsWith('.') }) // still hidden
        assertFalse(selection.canMapAvailable(owner))
        assertFalse(selection.reconcile(owner,snapshot(visible,hidden.copy(copyable=false))) { false })
        assertFalse(selection.canMapAvailable(owner))
        assertFalse(selection.reconcile(owner,snapshot(visible,hidden)) { false })
        assertTrue(selection.canMapAvailable(owner))
        // Even a cache-admitted set must fail closed when the action-time mapping rejects a value.
        assertNull(selection.mapAvailable(owner) { converted++; if (it.key==hidden.key) null else it.name })
        assertEquals(2,converted)
        assertTrue(selection.canMapAvailable(owner))
        assertEquals(listOf(visible.name,hidden.name),selection.mapAvailable(owner) { it.name })
        val before=checks
        assertNull(selection.toggle(other,visible.key,visible))
        assertFalse(selection.reconcile(other,snapshot(incompatible)) { false })
        selection.clear(other)
        assertEquals(before,checks)
        assertTrue(selection.canMapAvailable(owner))
        // Removing a blocked unavailable item restores the surviving eligible set.
        selection.reconcile(owner,snapshot(visible)) { it.name.startsWith('.') }
        assertFalse(selection.canMapAvailable(owner))
        assertEquals(false,selection.toggle(owner,hidden.key,hidden))
        assertTrue(selection.canMapAvailable(owner))
        selection.toggle(owner,incompatible.key,incompatible)
        assertFalse(selection.canMapAvailable(owner))
        selection.clear(owner)
        assertFalse(selection.canMapAvailable(owner))
        selection.toggle(owner,visible.key,visible)
        assertTrue(selection.canMapAvailable(owner))
        selection.toggle(owner,incompatible.key,incompatible)
        selection.bind(other)
        assertFalse(selection.canMapAvailable(other))
        selection.toggle(other,visible.key,visible)
        assertTrue(selection.canMapAvailable(other))
        selection.close()
        assertFalse(selection.canMapAvailable(other))
    }
    @Test fun rangeUsesCurrentDisplayedOrderAndStableAnchor() {
        val owner=Pane("/source");val other=Pane("/other")
        val a=file("A");val b=file("B");val c=file("C",true);val d=file("D")
        val selection=PaneSelection<Pane,FileSelectionKey,Item>();selection.bind(owner)
        selection.toggle(owner,c.key,c);val originalRevision=selection.revision
        val visible=listOf(d,c,b,a)
        assertTrue(selection.extend(owner,3,visible) { it.key });assertEquals(listOf(c,b,a),selection.available(owner));assertTrue(selection.revision>originalRevision)
        assertFalse(selection.extend(other,0,visible) { it.key });assertFalse(selection.extend(owner,2,visible) { it.key })
        assertTrue(selection.extend(owner,0,visible) { it.key });assertEquals(listOf(c,b,a,d),selection.available(owner))
        selection.clear(owner);selection.toggle(owner,c.key,c)
        // Hidden anchor never refers to an old displayed position.
        assertTrue(selection.extend(owner,2,listOf(d,b,a)) { it.key });assertEquals(listOf(c,a),selection.available(owner))
        selection.toggle(owner,a.key,a);assertEquals(listOf(c),selection.available(owner));selection.bind(other);assertEquals(0,selection.size)
    }
    @Test fun replacedTrashReceiptCannotInheritSelectedPathOrRangeAnchor() {
        val pane=Pane("trash");val selection=PaneSelection<Pane,FileSelectionKey,Item>();selection.bind(pane)
        val old=Item(FileSelectionKey("trash","volume/id/leaf",false,"root|original-info|original-leaf"),"leaf")
        val sibling=Item(FileSelectionKey("trash","volume/id/sibling",false,"root|original-info|sibling-leaf"),"sibling")
        selection.toggle(pane,sibling.key,sibling);selection.toggle(pane,old.key,old)
        val changed=old.copy(key=old.key.copy(receipt="root|changed-info|replacement-leaf"))
        assertTrue(selection.reconcile(pane,snapshot(changed,sibling)){false})
        assertFalse(selection.contains(pane,changed.key));assertEquals(listOf(sibling),selection.available(pane))
        assertTrue(selection.extend(pane,1,listOf(sibling,changed)) { it.key });assertEquals(listOf(sibling,changed),selection.available(pane))
    }

    @Test fun shortRangeSkipsHeadersAndNeverProjectsTheWholeListing() {
        val pane = Any()
        val selection = PaneSelection<Any,Int,Int>()
        selection.bind(pane)
        selection.toggle(pane,1,1)
        val rows = List(100000) { it }
        var calls = 0
        fun key(row: Int): Int? { calls++; return row.takeUnless { it == 2 } }
        assertFalse(selection.extend(pane,-1,rows,::key))
        assertFalse(selection.extend(pane,2,rows,::key))
        assertTrue(selection.extend(pane,4,rows,::key))
        assertEquals(listOf(1,3,4),selection.available(pane))
        assertTrue(calls < 12)
        selection.clear(pane)
        selection.toggle(pane,99995,99995)
        calls = 0
        assertTrue(selection.extend(pane,99998,rows,::key))
        assertTrue(calls < 12)
    }
}
