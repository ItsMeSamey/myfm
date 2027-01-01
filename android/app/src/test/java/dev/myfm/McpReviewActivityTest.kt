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

/** Only this existing IPC inspection is substituted; no personal device/provider is contacted. */
@Implements(className="dev.myfm.centeral.CenteralKt",isInAndroidSdk=false)
class OwnedLinkedIdentityInspection {
    companion object {
        @Volatile var gate:java.util.concurrent.CountDownLatch?=null
        @Volatile var started:java.util.concurrent.CountDownLatch?=null
        @Volatile var finished:java.util.concurrent.CountDownLatch?=null
        @JvmStatic @Implementation fun inspectLinkedIdentity(context:Context,signal:android.os.CancellationSignal?):com.smallthingz.mysync.client.Identity {
            started?.countDown()
            gate?.let { check(it.await(5,java.util.concurrent.TimeUnit.SECONDS)) }
            finished?.countDown()
            return com.smallthingz.mysync.client.Identity("1".repeat(64),"2".repeat(64),"3".repeat(64))
        }
    }
}

@RunWith(RobolectricTestRunner::class)
@org.robolectric.annotation.GraphicsMode(org.robolectric.annotation.GraphicsMode.Mode.NATIVE)
@Config(sdk=[35],qualifiers="w390dp-h844dp-mdpi",shadows=[OwnedMcpReviewInventory::class,OwnedLinkedIdentityInspection::class],
    instrumentedPackages=["app.smallthingz.mcp.provider","dev.myfm.centeral"])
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
    private fun click(root:ViewGroup,label:String):View {
        val row=await("menu/settings $label"){
            root.descendants.firstOrNull { text(it)==label }?.let { target ->
                generateSequence(target){it.parent as? View}.firstOrNull { it.isClickable&&it.isEnabled }
            }
        }
        if(row is smallthingz.ui.components.NativeSettingsRow) {
            row.requestRectangleOnScreen(android.graphics.Rect(0,0,row.width,row.height),true)
            main.idleFor(Duration.ofMillis(100))
        }
        assertOwnedPopupInputAnchor(row)
        assertTrue("Actual enabled row $label",row.performClick())
        return row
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
    @Test fun actualConnectionRowsAnchorSeparatelyAndRenderInstalledAppIdentity() {
        val app=RuntimeEnvironment.getApplication()
        val pm=shadowOf(app.packageManager)
        val pkg="fixture.installed.app"
        val signer=android.content.pm.Signature("fixture-signer".toByteArray())
        val signatureInfo=android.content.pm.SigningInfo().apply { shadowOf(this).setSignatures(arrayOf(signer)) }
        val fixture=android.content.pm.PackageInfo().apply {
            packageName=pkg;firstInstallTime=1234L;signingInfo=signatureInfo
            applicationInfo=android.content.pm.ApplicationInfo().apply {
                packageName=pkg;uid=11235;enabled=true;nonLocalizedLabel="Owned fixture app"
            }
        }
        pm.installPackage(fixture)
        pm.setApplicationIcon(pkg,android.graphics.drawable.ColorDrawable(android.graphics.Color.MAGENTA))
        val providerApp=android.content.pm.ApplicationInfo().apply {
            packageName="com.smallthingz.centeral";enabled=true;uid=11236
        }
        val provider=android.content.pm.PackageInfo().apply {
            packageName="com.smallthingz.centeral";applicationInfo=providerApp
            providers=arrayOf(android.content.pm.ProviderInfo().apply {
                packageName="com.smallthingz.centeral";name="OwnedProvider";authority="com.smallthingz.centeral.ipc"
                applicationInfo=providerApp;enabled=true;exported=true
            })
        }
        pm.installPackage(provider)
        val digest=java.security.MessageDigest.getInstance("SHA-256").digest(signer.toByteArray())
            .joinToString(""){"%02x".format(it)}
        fun approvalKey(key:String):McpApproval =
            McpApproval::class.java.getDeclaredConstructor(String::class.java,Long::class.javaPrimitiveType,List::class.java)
                .apply{isAccessible=true}.newInstance(key,1L,listOf("copy_files"))
        val current=approvalKey("11235:$pkg:1234:$digest")
        val stale=approvalKey("11235:$pkg:1234:${"a".repeat(64)}")
        OwnedMcpReviewInventory.rows.clear();OwnedMcpReviewInventory.rows+=listOf(current,stale)
        OwnedMcpReviewInventory.readFail=false;OwnedMcpReviewInventory.fail=false
        app.getSharedPreferences("browser",0).edit().clear().putInt("intro",3).commit()
        app.getSharedPreferences("linked-folder-grants",0).edit().clear().commit()
        val c=Robolectric.buildActivity(MainActivity::class.java).setup(Bundle().apply{putBoolean("settings",true)}).windowFocusChanged(true)
        try {
            val activity=c.get();val decor=activity.window.decorView;val dm=activity.resources.displayMetrics
            decor.measure(View.MeasureSpec.makeMeasureSpec(dm.widthPixels,View.MeasureSpec.EXACTLY),View.MeasureSpec.makeMeasureSpec(dm.heightPixels,View.MeasureSpec.EXACTLY))
            decor.layout(0,0,dm.widthPixels,dm.heightPixels);main.idleFor(Duration.ofMillis(450))
            val root=activity.findViewById<ViewGroup>(android.R.id.content)
            val settings=root.getChildAt(1) as ViewGroup
            val modal=MainActivity::class.java.getDeclaredField("modal").apply{isAccessible=true}
            fun anchor(menu:View)=menu.javaClass.getDeclaredField("anchor").apply{isAccessible=true}.get(menu) as View
            fun closeMenu(){MainActivity::class.java.getDeclaredMethod("dismissModal").apply{isAccessible=true}.invoke(activity);main.idleFor(Duration.ofMillis(200))}
            val deviceRow=click(settings,"Device access")
            val folderMenu=await("actual device access menu"){modal.get(activity) as? ViewGroup}
            assertSame(deviceRow,anchor(folderMenu));assertTrue(folderMenu.descendants.any{text(it)=="Read only"})
            closeMenu()
            val appsRow=click(settings,"Connected apps")
            val appMenu=await("actual connected apps menu"){modal.get(activity) as? ViewGroup}
            assertSame(appsRow,anchor(appMenu));assertNotSame(deviceRow,appsRow)
            assertTrue(appMenu.descendants.any{text(it)=="Owned fixture app ($pkg)"})
            assertTrue(appMenu.descendants.any{text(it)==pkg})
            val color=android.graphics.Color.MAGENTA
            assertEquals("Only current verified install gets the full-color PackageManager icon",1,
                appMenu.descendants.filterIsInstance<android.widget.ImageView>().count{
                    (it.drawable as? android.graphics.drawable.ColorDrawable)?.color==color && it.imageTintList==null
                })
            closeMenu()
            // A delayed provider result from the first row must not replace a newer
            // connected-app popup even when both rows belong to the same settings page.
            val gate=java.util.concurrent.CountDownLatch(1)
            val started=java.util.concurrent.CountDownLatch(1)
            val finished=java.util.concurrent.CountDownLatch(1)
            OwnedLinkedIdentityInspection.gate=gate;OwnedLinkedIdentityInspection.started=started
            OwnedLinkedIdentityInspection.finished=finished
            click(settings,"Device access")
            assertTrue(started.await(5,java.util.concurrent.TimeUnit.SECONDS))
            click(settings,"Connected apps")
            val newer=await("newer actual app popup"){modal.get(activity) as? ViewGroup}
            assertSame(appsRow,anchor(newer))
            gate.countDown();assertTrue(finished.await(5,java.util.concurrent.TimeUnit.SECONDS))
            repeat(20){main.runOneTask();Thread.sleep(5)}
            assertSame("Late device-access response cannot replace newer popup",newer,modal.get(activity))
            closeMenu()
        }finally{
            OwnedLinkedIdentityInspection.gate?.countDown()
            OwnedLinkedIdentityInspection.gate=null;OwnedLinkedIdentityInspection.started=null;OwnedLinkedIdentityInspection.finished=null
            c.pause().stop().destroy()
            OwnedMcpReviewInventory.rows.clear()
        }
    }

    @Test fun recordedReviewAndOwnerRefreshAfterMockRevocation() {
        val a=approval("fixture.copy","copy_files");val b=approval("fixture.move","move_files")
        OwnedMcpReviewInventory.rows.clear();OwnedMcpReviewInventory.rows+=listOf(a,b)
        OwnedMcpReviewInventory.revoked.clear();OwnedMcpReviewInventory.reads.set(0)
        OwnedMcpReviewInventory.fail=false;OwnedMcpReviewInventory.readFail=false
        OwnedMcpReviewInventory.revokeGate=null;OwnedMcpReviewInventory.revokeStarted=null
        val app=RuntimeEnvironment.getApplication()
        app.getSharedPreferences("browser",0).edit().clear().putInt("intro",3).commit()
        val c=Robolectric.buildActivity(MainActivity::class.java).setup(Bundle().apply{putBoolean("settings",true)}).windowFocusChanged(true)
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
