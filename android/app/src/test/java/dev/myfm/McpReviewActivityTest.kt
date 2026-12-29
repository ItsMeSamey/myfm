package dev.myfm

import android.content.Context
import android.os.Bundle
import android.os.Looper
import android.view.View
import android.view.ViewGroup
import androidx.core.view.descendants
import app.smallthingz.mcp.provider.McpApproval
import app.smallthingz.mcp.provider.McpProviderService
import java.time.Duration
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.atomic.AtomicInteger
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.annotation.Implementation
import org.robolectric.annotation.Implements
import org.robolectric.shadows.ShadowToast
import smallthingz.ui.reverb.ReverbConfirmationSheet

/** Fabricated inventory only. Never opens a real SDK grant database or grants a permission. */
@Implements(value=McpProviderService::class,isInAndroidSdk=false)
class OwnedMcpReviewInventory {
    companion object {
        val rows=CopyOnWriteArrayList<McpApproval>()
        val revoked=CopyOnWriteArrayList<String>()
        val reads=AtomicInteger()
        @Volatile var fail=false
        @Volatile var readFail=false
        @Volatile var revokeGate:java.util.concurrent.CountDownLatch?=null
        @Volatile var revokeStarted:java.util.concurrent.CountDownLatch?=null
        @JvmStatic @Implementation fun approvedClients(context:Context,service:Class<out McpProviderService>):List<McpApproval> {
            check(service==MyFmProvider::class.java)
            reads.incrementAndGet()
            if(readFail) error("fixture inventory read failure")
            return rows.toList()
        }
        @JvmStatic @Implementation fun revokeClient(context:Context,service:Class<out McpProviderService>,key:String) {
            check(service==MyFmProvider::class.java)
            if(fail) error("fixture storage failure")
            revokeStarted?.countDown()
            revokeGate?.let { check(it.await(5,java.util.concurrent.TimeUnit.SECONDS)) }
            revoked+=key
            rows.removeAll { it.installationKey==key }
        }
    }
}

@RunWith(RobolectricTestRunner::class)
@Config(sdk=[35],qualifiers="w390dp-h844dp-mdpi",shadows=[OwnedMcpReviewInventory::class],
    instrumentedPackages=["app.smallthingz.mcp.provider"])
class McpReviewActivityTest {
    private val main get()=shadowOf(Looper.getMainLooper())
    private fun <T:Any> await(label:String,read:()->T?):T {
        val until=System.nanoTime()+5_000_000_000L
        while(System.nanoTime()<until) { read()?.let { return it }; repeat(8){main.runOneTask()};Thread.sleep(10) }
        error("Timed out: $label")
    }
    private fun approval(pkg:String,scope:String):McpApproval =
        McpApproval::class.java.getDeclaredConstructor(String::class.java,Long::class.javaPrimitiveType,List::class.java)
            .apply{isAccessible=true}.newInstance("11234:$pkg:1:${"a".repeat(64)}",1L,listOf(scope))
    private fun text(view:View):String? {
        val node=view.createAccessibilityNodeInfo()
        return node?.text?.toString() ?: node?.contentDescription?.toString()
    }
    private fun click(root:ViewGroup,label:String) {
        val row=await("menu/settings $label"){
            root.descendants.firstOrNull { text(it)==label }?.let { target ->
                generateSequence(target){it.parent as? View}.firstOrNull { it.isClickable&&it.isEnabled }
            }
        }
        assertTrue("Actual enabled row $label",row.performClick())
    }
    private fun modeledWindowFocus(sheet:ReverbConfirmationSheet) {
        // Same host-only focus model as the shared UI's NativePermissionDialogTest.
        // No production checks are bypassed and no physical-window admission is claimed.
        val decor=requireNotNull(sheet.window).decorView
        val attachInfo=await("attached dialog decor") {
            org.robolectric.util.ReflectionHelpers.getField<Any?>(decor,"mAttachInfo")
        }
        org.robolectric.util.ReflectionHelpers.setField(attachInfo,"mHasWindowFocus",true)
        sheet.window?.callback?.onWindowFocusChanged(true)
        await("shared sheet focused admission"){Unit.takeIf{sheet.canRespond}}
    }
    @Test fun recordedReviewAndOwnerRefreshAfterMockRevocation() {
        val a=approval("fixture.copy","copy_files");val b=approval("fixture.move","move_files")
        OwnedMcpReviewInventory.rows.clear();OwnedMcpReviewInventory.rows+=listOf(a,b)
        OwnedMcpReviewInventory.revoked.clear();OwnedMcpReviewInventory.reads.set(0)
        OwnedMcpReviewInventory.fail=false;OwnedMcpReviewInventory.readFail=false
        OwnedMcpReviewInventory.revokeGate=null;OwnedMcpReviewInventory.revokeStarted=null
        val app=RuntimeEnvironment.getApplication()
        app.getSharedPreferences("browser",0).edit().clear().putInt("intro",3).commit()
        val c=Robolectric.buildActivity(MainActivity::class.java).setup(Bundle().apply{putBoolean("settings",true)})
        try {
            val activity=c.get();val decor=activity.window.decorView;val dm=activity.resources.displayMetrics
            decor.measure(View.MeasureSpec.makeMeasureSpec(dm.widthPixels,View.MeasureSpec.EXACTLY),View.MeasureSpec.makeMeasureSpec(dm.heightPixels,View.MeasureSpec.EXACTLY));decor.layout(0,0,dm.widthPixels,dm.heightPixels)
            main.idleFor(Duration.ofMillis(450))
            val root=activity.findViewById<ViewGroup>(android.R.id.content)
            val modal=MainActivity::class.java.getDeclaredField("modal").apply{isAccessible=true}
            click(root.getChildAt(1) as ViewGroup,"Connected apps")
            val menu=await("review menu"){modal.get(activity) as? ViewGroup}
            click(menu,a.packageName)
            val sheet=await("review sheet"){modal.get(activity) as? ReverbConfirmationSheet}
            val body=sheet.javaClass.getDeclaredField("body").apply{isAccessible=true}.get(sheet) as View
            val rendered=(body as smallthingz.ui.text.view.ParagraphView).getText()
            assertTrue("Recorded copy label: $rendered",rendered.contains("Copy between Download and linked folders (keep originals)"))
            assertFalse("Move was not granted",rendered.contains("Move between"))
            modeledWindowFocus(sheet)
            assertTrue("Actual shared confirmation admission",sheet.respond(true))
            val refreshed=await("refreshed menu after revoke"){modal.get(activity) as? ViewGroup}
            assertEquals(listOf(a.installationKey),OwnedMcpReviewInventory.revoked)
            assertEquals(2,OwnedMcpReviewInventory.reads.get())
            assertTrue(refreshed.descendants.any{text(it)==b.packageName})
            assertFalse(refreshed.descendants.any{text(it)==a.packageName})
            click(refreshed,b.packageName)
            val failureSheet=await("second review sheet"){modal.get(activity) as? ReverbConfirmationSheet}
            OwnedMcpReviewInventory.fail=true
            modeledWindowFocus(failureSheet)
            assertTrue(failureSheet.respond(true))
            await("specific mock revoke failure"){ShadowToast.getTextOfLatestToast()?.takeIf{it.contains("fixture storage failure")}}
            assertEquals(listOf(a.installationKey),OwnedMcpReviewInventory.revoked)
            assertEquals(listOf(b),OwnedMcpReviewInventory.rows.toList())
            assertNull(modal.get(activity))
            // Failed inventory is reported, not mistaken for a successful empty inventory.
            OwnedMcpReviewInventory.readFail=true
            click(root.getChildAt(1) as ViewGroup,"Connected apps")
            await("specific read failure"){ShadowToast.getTextOfLatestToast()?.takeIf{it.contains("fixture inventory read failure")}}
            assertNull(modal.get(activity))
            OwnedMcpReviewInventory.readFail=false;OwnedMcpReviewInventory.fail=false
            // Confirmation remains authorized even if settings closes while storage is writing,
            // but its completion must not reopen a stale menu in the browser.
            click(root.getChildAt(1) as ViewGroup,"Connected apps")
            val pendingMenu=await("menu before leaving settings"){modal.get(activity) as? ViewGroup}
            click(pendingMenu,b.packageName)
            val pendingSheet=await("pending review sheet"){modal.get(activity) as? ReverbConfirmationSheet}
            val gate=java.util.concurrent.CountDownLatch(1);val started=java.util.concurrent.CountDownLatch(1)
            OwnedMcpReviewInventory.revokeGate=gate;OwnedMcpReviewInventory.revokeStarted=started
            modeledWindowFocus(pendingSheet);assertTrue(pendingSheet.respond(true))
            assertTrue(started.await(5,java.util.concurrent.TimeUnit.SECONDS))
            activity.onBackPressedDispatcher.onBackPressed();main.idleFor(Duration.ofMillis(450))
            assertEquals(1,root.childCount)
            val reads=OwnedMcpReviewInventory.reads.get()
            gate.countDown()
            await("mock revoke completes after leaving settings"){Unit.takeIf{OwnedMcpReviewInventory.revoked.size==2}}
            main.idleFor(Duration.ofMillis(300))
            assertNull(modal.get(activity));assertEquals(reads,OwnedMcpReviewInventory.reads.get())
        }finally{
            OwnedMcpReviewInventory.revokeGate?.countDown();OwnedMcpReviewInventory.revokeGate=null
            c.pause().stop().destroy();OwnedMcpReviewInventory.rows.clear();OwnedMcpReviewInventory.revoked.clear()
        }
    }
}
