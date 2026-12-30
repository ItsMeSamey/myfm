package dev.myfm

import android.os.Bundle
import android.os.Environment
import android.os.Looper
import android.provider.DocumentsContract as Docs
import android.view.View
import android.view.ViewGroup
import com.smallthingz.mysync.client.Identity
import dev.myfm.centeral.linkedTreeId
import kotlinx.coroutines.Job
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowEnvironment
import java.io.File
import java.nio.file.Files
import java.time.Duration

/** Real activity routes in an isolated Android sandbox without a MySync service.
 * The visible publication is the explicit unavailable result; no physical peer
 * or native network traffic is simulated by this fixture. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk=[35],qualifiers="w360dp-h800dp-mdpi",shadows=[OwnedSelectionEnvironment::class])
class PeerRosterVisibilityTest {
    private val main get()=shadowOf(Looper.getMainLooper())
    private fun call(owner:Any,name:String,vararg args:Any):Any? {
        val types=args.map { if(it is Boolean)Boolean::class.javaPrimitiveType!! else it.javaClass }.toTypedArray()
        return owner.javaClass.getDeclaredMethod(name,*types).apply{isAccessible=true}.invoke(owner,*args)
    }
    private fun host(a:MainActivity)=call(a,"getLinkedHost") as ViewGroup
    private fun job(a:MainActivity)=call(a,"getPeerLoad") as Job?
    private fun await(label:String,ready:()->Boolean) {
        val end=System.nanoTime()+10_000_000_000L
        while(System.nanoTime()<end) {
            if(ready())return
            repeat(8){main.runOneTask()};Thread.sleep(5)
        }
        error("Timed out: $label")
    }
    private fun settle()=main.idleFor(Duration.ofMillis(650))
    private fun nextVisibleResult(a:MainActivity,old:View?):View {
        await("fresh roster produced a new visible result"){
            job(a)==null && host(a).childCount==1 && host(a).getChildAt(0)!==old
        }
        return host(a).getChildAt(0)
    }
    private fun scenario(linked:Boolean,run:(MainActivity,Panes,()->Unit)->Unit) {
        val app=RuntimeEnvironment.getApplication()
        val root=Files.createTempDirectory(app.cacheDir.toPath(),"owned-roster-").toFile().canonicalFile
        root.resolve("owned").writeText("local")
        OwnedSelectionEnvironment.owned=root
        ShadowEnvironment.setExternalStorageDirectory(root.toPath())
        ShadowEnvironment.setExternalStorageState(Environment.MEDIA_MOUNTED)
        val pane=JSONObject().put("dir",root.path).put("mode","Local").put("apps",false)
            .put("q","").put("scroll",0).put("sort",0).put("offset",0)
        if(linked) {
            val identity=Identity("a".repeat(64),"b".repeat(64),"c".repeat(64))
            val tree=Docs.buildTreeDocumentUri(app.packageName+".centeral",linkedTreeId(identity))
            val uri=Docs.buildDocumentUriUsingTree(tree,identity.account+"_"+"d".repeat(64))
            pane.put("device",DevicePath(tree,listOf(Location(uri,"Owned unavailable device"))).encode())
        }
        val prefs=app.getSharedPreferences("browser",0)
        prefs.edit().clear().putInt("intro",3).putString("panes",JSONArray().put(pane).toString())
            .putBoolean("thumbnails",false).putBoolean("remoteThumbnails",false).commit()
        val c=Robolectric.buildActivity(MainActivity::class.java)
            .setup(Bundle().apply{putBoolean("home",false)})
        try {
            val a=c.get()
            val deck=a.findViewById<ViewGroup>(android.R.id.content).getChildAt(0) as Panes
            val decor=a.window.decorView
            val dm=a.resources.displayMetrics
            decor.measure(View.MeasureSpec.makeMeasureSpec(dm.widthPixels,View.MeasureSpec.EXACTLY),
                View.MeasureSpec.makeMeasureSpec(dm.heightPixels,View.MeasureSpec.EXACTLY))
            decor.layout(0,0,dm.widthPixels,dm.heightPixels)
            run(a,deck){
                c.pause().stop()
                assertNull(job(a))
                // Robolectric4.15.1 SDK35 restart calls performRestart(true),
                // which already invokes the actual Activity start transition.
                c.restart().resume()
            }
        } finally {
            c.pause().stop().destroy()
            prefs.edit().clear().commit()
            OwnedSelectionEnvironment.owned=null
            root.deleteRecursively()
        }
    }

    @Test fun localAndLinkedHiddenResumesDoNotAdmitRosterButOverviewDoes() {
        for(linked in listOf(false,true)) scenario(linked){a,deck,resume->
            assertFalse(deck.expanded)
            assertNull(job(a));assertEquals(0,host(a).childCount)
            resume();assertNull(job(a));settle()
            assertEquals(0,host(a).childCount)
            deck.show(true);settle()
            assertTrue(deck.expanded)
            val initial=nextVisibleResult(a,null)
            resume();val fresh=nextVisibleResult(a,initial)
            deck.show(false);settle()
            assertFalse(deck.expanded)
            resume();assertNull(job(a));settle()
            assertSame(fresh,host(a).getChildAt(0))
            deck.show(true);settle()
            nextVisibleResult(a,fresh)
        }
    }

    @Test fun ordinarySettingsHiddenThenDevicesAndExplicitRefreshStayFresh()=scenario(false){a,deck,resume->
        deck.show(true);settle()
        val initial=nextVisibleResult(a,null)
        call(a,"showPreferences");settle()
        resume();assertNull(job(a));settle()
        assertSame(initial,host(a).getChildAt(0))
        call(a,"hidePreferences");settle()
        val returned=nextVisibleResult(a,initial)
        call(a,"showDevices");settle()
        val devices=nextVisibleResult(a,returned)
        resume();val fresh=nextVisibleResult(a,devices)
        val preferences=a.javaClass.getDeclaredField("preferences").apply{isAccessible=true}.get(a)
        // Same exact forced-refresh method used by the Devices pull gesture.
        call(preferences,"refresh",true)
        nextVisibleResult(a,fresh)
    }
}
