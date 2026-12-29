package dev.myfm

import android.app.Activity
import android.content.Intent
import android.graphics.Rect
import android.os.SystemClock
import android.view.InputDevice
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.widget.TextView
import androidx.core.view.descendants
import androidx.recyclerview.widget.RecyclerView
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import app.smallthingz.trash.SharedTrash
import app.smallthingz.trash.TrashPath
import app.smallthingz.trash.TrashNative
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import java.util.UUID
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream
import java.util.zip.ZipFile

/** Only run against distinct explicitly isolated test application. */
@RunWith(AndroidJUnit4::class)
class SelectionRangeDeviceTest {
    private val runner=InstrumentationRegistry.getInstrumentation()
    private val app=runner.targetContext
    private lateinit var activeActivity: Activity
    private fun onlyFixture(){org.junit.Assume.assumeTrue("Owned fixture only",app.packageName=="dev.myfm.ownedselection")}
    private fun settle(){runner.waitForIdleSync();SystemClock.sleep(180)}
    private fun <T:Any> await(label:String,block:()->T?):T {
        val end=SystemClock.elapsedRealtime()+8000
        while(SystemClock.elapsedRealtime()<end){var found:T?=null;runner.runOnMainSync{found=block()};if(found!=null)return found!!;settle()}
        error("Owned fixture could not find $label")
    }
    private fun pane(file:File,trash:Boolean=false)=JSONObject().put("dir",file.path).put("mode","Local").put("apps",false).put("q","").put("scroll",0).put("sort",0).put("trash",trash)
    private fun launch(first:File,second:File,trash:Boolean=false):Activity {
        app.getSharedPreferences("browser",0).edit().clear().putInt("intro",3).putBoolean("thumbnails",false)
            .putBoolean("remoteThumbnails",false).putString("panes",JSONArray().put(pane(first,trash)).put(pane(second)).toString()).putInt("index",0).commit()
        val activity=runner.startActivitySync(Intent().setClassName(app.packageName,"dev.myfm.MainActivity").addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK))
        activeActivity=activity;settle();runner.runOnMainSync{activity.window.addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);deck(activity).show(false)};settle();return activity
    }
    private fun deck(activity:Activity)=activity.findViewById<ViewGroup>(android.R.id.content).getChildAt(0) as Panes
    private fun row(activity:Activity,name:String):ViewGroup=await(name){
        val list=deck(activity).page.descendants.filterIsInstance<RecyclerView>().firstOrNull{it.isEnabled}
        list?.let{l->(0 until l.childCount).asSequence().map{l.getChildAt(it)}.filterIsInstance<ViewGroup>().firstOrNull{r->r.descendants.filterIsInstance<TextView>().any{it.text.toString()==name}}}
    }
    private fun selected(activity:Activity,name:String):Boolean {val r=row(activity,name);var result=false;runner.runOnMainSync{result=r.isSelected};return result}
    private fun touch(x:Float,y:Float,hold:Long=45){val down=SystemClock.uptimeMillis();for(action in listOf(MotionEvent.ACTION_DOWN,MotionEvent.ACTION_UP)){
        val e=MotionEvent.obtain(down,SystemClock.uptimeMillis(),action,x,y,0);e.source=InputDevice.SOURCE_TOUCHSCREEN
        try{runner.sendPointerSync(e)}finally{e.recycle()};if(action==MotionEvent.ACTION_DOWN)SystemClock.sleep(hold)
    };settle()}
    private fun hit(view:View,icon:Boolean=false,hold:Long=45){val location=IntArray(2);var x=0f;var y=0f;runner.runOnMainSync{view.getLocationOnScreen(location);x=location[0]+if(icon)25*app.resources.displayMetrics.density else view.width*.55f;y=location[1]+view.height*.5f};touch(x,y,hold)}
    private fun toolbar(activity:Activity,label:String):View=await(label){deck(activity).page.descendants.firstOrNull{it.isShown&&it.contentDescription==label}}
    private fun menu(label:String){
        val end=SystemClock.elapsedRealtime()+5000;var diagnostic="none"
        while(SystemClock.elapsedRealtime()<end){
            var hit:Pair<Float,Float>?=null
            runner.runOnMainSync {
                val modal=MainActivity::class.java.getDeclaredField("modal").apply{isAccessible=true}.get(activeActivity)
                val view=when(modal){is ViewGroup->modal;is smallthingz.ui.reverb.ReverbConfirmationSheet->modal.window?.decorView as? ViewGroup;else->null}
                val base=activeActivity.window.decorView as ViewGroup
                val views=if(view!=null) sequenceOf(view)+view.descendants else sequenceOf(base)+base.descendants
                val labels=ArrayList<String>()
                for(v in views){
                    if(!v.isShown||v.width<=0||v.height<=0)continue
                    val info=v.createAccessibilityNodeInfo();val names=listOfNotNull(v.contentDescription?.toString(),info?.text?.toString(),info?.contentDescription?.toString()).distinct()
                    if(names.isNotEmpty())labels.addAll(names)
                    if(label in names && hit==null){val bounds=IntArray(2);v.getLocationOnScreen(bounds);hit=(bounds[0]+v.width/2f) to (bounds[1]+v.height/2f)}
                }
                diagnostic="modal=${modal?.javaClass?.simpleName} labels=${labels.distinct()}"
            }
            if(hit!=null){val p=hit!!;android.util.Log.i("MyFMOwnedSelection","Real modal action $label $diagnostic");touch(p.first,p.second);return}
            val root=runner.uiAutomation.rootInActiveWindow
            if(root!=null){val nodes=root.findAccessibilityNodeInfosByText(label);val matching=nodes.filter{it.isVisibleToUser&&(it.text?.toString()==label||it.contentDescription?.toString()==label)};val n=matching.firstOrNull{it.isClickable}?:matching.lastOrNull()
                if(n!=null){val r=Rect();n.getBoundsInScreen(r);if(!r.isEmpty){touch(r.exactCenterX(),r.exactCenterY());return}}}
            settle()
        };error("Missing actual popup action: $label; $diagnostic")
    }
    private fun files(root:File){root.resolve("Folder").mkdir();root.resolve("Folder/inside.txt").writeText("nested");root.resolve("alpha.txt").writeText("alpha");root.resolve("zeta.txt").writeText("zeta");ZipOutputStream(root.resolve("bundle.zip").outputStream()).use{z->z.putNextEntry(ZipEntry("inside.txt"));z.write("archive".toByteArray());z.closeEntry()}}
    private fun ownedRoot():File {onlyFixture();return app.getExternalFilesDir(null)!!.resolve("Selection-${UUID.randomUUID()}").canonicalFile.apply{check(mkdir())}}
    private fun ownedUiRoot():File {onlyFixture();return app.cacheDir.resolve("Selection-${UUID.randomUUID()}").canonicalFile.apply{check(mkdir())}}
    private fun swipe(activity:Activity,direction:Int){
        val root=activity.window.decorView;val down=SystemClock.uptimeMillis()
        fun send(action:Int,t:Float){val x=root.width*(.5f+direction*(.31f-.62f*t));val y=root.height*.61f
            val event=MotionEvent.obtain(down,SystemClock.uptimeMillis(),action,x,y,0);event.source=InputDevice.SOURCE_TOUCHSCREEN;try{runner.sendPointerSync(event)}finally{event.recycle()}}
        send(MotionEvent.ACTION_DOWN,0f)
        for(i in 1..24){SystemClock.sleep(10);send(MotionEvent.ACTION_MOVE,i/24f)}
        send(MotionEvent.ACTION_UP,1f);SystemClock.sleep(350);settle()
    }
    @Test fun physicalSelectionRangeSingleHeaderGroupCompressAndPane(){val root=ownedUiRoot();files(root);val second=root.resolve("Other").apply{mkdir()};val activity=launch(root,second)
        try {
            hit(row(activity,"alpha.txt"),true);assertTrue(selected(activity,"alpha.txt"));hit(row(activity,"Folder"));assertTrue(selected(activity,"Folder"));hit(row(activity,"bundle.zip"));assertTrue(selected(activity,"bundle.zip"));hit(row(activity,"zeta.txt"));assertTrue(selected(activity,"zeta.txt"))
            assertTrue(toolbar(activity,"Clear selection").isShown);runner.runOnMainSync{assertFalse(deck(activity).page.descendants.any{it.isShown&&it.contentDescription=="Up"})}
            hit(row(activity,"Folder"),hold=650);runner.sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK);SystemClock.sleep(350);settle();for(name in listOf("Folder","alpha.txt","bundle.zip","zeta.txt"))assertTrue(selected(activity,name));hit(row(activity,"Folder"),hold=650);menu("Compress");menu("zip")
            val end=SystemClock.elapsedRealtime()+8000;while(!root.resolve("Archive.zip").exists()&&SystemClock.elapsedRealtime()<end)settle()
            val output=root.resolve("Archive.zip");val finished=SystemClock.elapsedRealtime()+8000;while(SystemClock.elapsedRealtime()<finished&&!runCatching{ZipFile(output).use{it.size()==5}}.getOrDefault(false))settle()
            ZipFile(output).use{z->assertEquals(setOf("alpha.txt","Folder/","Folder/inside.txt","bundle.zip","zeta.txt"),z.entries().asSequence().map{it.name}.toSet());assertEquals("nested",z.getInputStream(z.getEntry("Folder/inside.txt")).reader().readText())}
            hit(toolbar(activity,"Clear selection"));hit(row(activity,"Folder"),true);hit(row(activity,"zeta.txt"),hold=650)
            for(name in listOf("Folder","Other","alpha.txt","Archive.zip","bundle.zip","zeta.txt"))assertTrue("range $name",selected(activity,name))
            swipe(activity,1);runner.runOnMainSync{assertFalse(deck(activity).page.descendants.any{it.isShown&&it.contentDescription=="Clear selection"})};swipe(activity,-1);assertTrue(selected(activity,"Folder"));hit(toolbar(activity,"Clear selection"))
            hit(toolbar(activity,"Search"));val search=await("search field"){deck(activity).page.descendants.filterIsInstance<android.widget.EditText>().firstOrNull{it.isShown}};runner.runOnMainSync{search.setText("alpha")};settle();hit(row(activity,"alpha.txt"),true);assertFalse(search.isShown);hit(toolbar(activity,"Clear selection"));assertTrue(search.isShown);assertEquals("alpha",search.text.toString());hit(toolbar(activity,"Close search"));hit(row(activity,"Folder"));row(activity,"inside.txt")
        }finally{runner.runOnMainSync{activity.finish()};settle();root.deleteRecursively()}
    }
    @Test fun physicalSixGroupArchiveFormatsAndOwnedTrashSnapshot(){val root=ownedRoot();try{
        files(root);val selected=listOf(root.resolve("Folder"),root.resolve("alpha.txt"),root.resolve("bundle.zip"));val receipt=selected.map{requireNotNull(LocalFileReceipt.read(it))}
        for(format in Archives.writers){val out=Archives.compressGroup(selected,format,receipt);val tree=ArchiveTree(out);assertEquals(setOf("Folder","alpha.txt","bundle.zip"),tree.list("").map{it.file.path}.toSet());val copy=tree.materialize("Folder",root);assertEquals("nested",copy.resolve("inside.txt").readText());copy.parentFile!!.deleteRecursively();if(format=="tar.zst")assertTrue("Unpadded tiny zstd stream",out.length()<10240);android.util.Log.i("MyFMOwnedSelection","GROUP_FORMAT $format bytes=${out.length()} exact roundtrip") }
        val first=root.resolve("Folder");val firstId=SharedTrash.put(root,first);val other=root.resolve("alpha.txt");SharedTrash.put(root,other)
        val top=SharedTrash.displayed(root);assertEquals(2,top.size);assertTrue(top.all{it.receipt!=null});val dir=top.single{it.id==firstId}
        val child=SharedTrash.children(root,TrashPath(root,dir.id,"",dir.originalName)).single();assertEquals("inside.txt",child.originalName);SharedTrash.restoreChecked(child);assertEquals("nested",first.resolve("inside.txt").readText());assertTrue(dir.file.isDirectory)
        val snapshot=SharedTrash.displayed(root);val late=root.resolve("zeta.txt");val lateId=SharedTrash.put(root,late);val unknown=root.resolve(".MyFM-Trash/unknown-owned-marker").apply{writeText("preserve")}
        SharedTrash.emptyChecked(snapshot);assertEquals(listOf(lateId),SharedTrash.displayed(root).map{it.id});assertEquals("preserve",unknown.readText());assertEquals("nested",first.resolve("inside.txt").readText())
        SharedTrash.deleteChecked(SharedTrash.displayed(root).single());assertTrue(unknown.delete())
    }finally{root.deleteRecursively()}}
    @Test fun physicalNestedTrashRangeRestoreAndEmptyCancelConfirm(){
        val root=ownedUiRoot();val folder=root.resolve("Folder").apply{mkdir()};folder.resolve("alpha.txt").writeText("alpha");folder.resolve("beta.txt").writeText("beta");folder.resolve("Deep/Sub").mkdirs();folder.resolve("Deep/Sub/leaf.txt").writeText("deep");root.resolve("old.txt").writeText("old")
        SharedTrash.put(root,folder);SharedTrash.put(root,root.resolve("old.txt"));val unknown=root.resolve(".MyFM-Trash/owned-unknown-marker").apply{writeText("retain")}
        app.getSharedPreferences("owned-fixture",0).edit().putString("root",root.path).commit()
        val other=root.resolve("Other").apply{mkdir()};val destination=other.resolve("Moved").apply{mkdir()};val activity=launch(root,other,true)
        try {
            hit(row(activity,"Folder"));hit(row(activity,"Deep"));hit(row(activity,"Sub"));row(activity,"leaf.txt")
            val originalRecord=SharedTrash.displayed(root).single{it.originalName=="Folder"};val originalReceipt=originalRecord.receipt!!;val metadata=originalReceipt.infoText
            val sibling=SharedTrash.children(root,TrashPath(root,originalRecord.id,"","Folder")).single{it.originalName=="alpha.txt"}
            val leaf=SharedTrash.children(root,TrashPath(root,originalRecord.id,"Deep/Sub","Folder")).single()
            hit(row(activity,"leaf.txt"),true);hit(toolbar(activity,"Copy selected"));swipe(activity,1);row(activity,"Moved");hit(toolbar(activity,"More options"));menu("Paste leaf.txt")
            val copied=other.resolve("leaf.txt");val copyEnd=SystemClock.elapsedRealtime()+8000;while(!runCatching{copied.readText()=="deep"}.getOrDefault(false)&&SystemClock.elapsedRealtime()<copyEnd)settle()
            assertEquals("deep",copied.readText());assertTrue(leaf.file.exists());assertEquals(leaf.receipt,SharedTrash.children(root,TrashPath(root,originalRecord.id,"Deep/Sub","Folder")).single().receipt);val afterCopy=SharedTrash.displayed(root).single{it.id==originalRecord.id}.receipt!!;assertEquals(metadata,afterCopy.infoText);assertEquals(originalReceipt.info,afterCopy.info);assertEquals(originalReceipt.root,afterCopy.root)
            swipe(activity,-1);assertTrue(selected(activity,"leaf.txt"));hit(row(activity,"leaf.txt"),hold=650);menu("Move");swipe(activity,1);hit(row(activity,"Moved"));hit(toolbar(activity,"More options"));menu("Paste leaf.txt")
            val moved=destination.resolve("leaf.txt");val moveEnd=SystemClock.elapsedRealtime()+8000;while(!moved.exists()&&SystemClock.elapsedRealtime()<moveEnd)settle()
            assertEquals("deep",moved.readText());assertFalse(leaf.file.exists());assertTrue(originalRecord.file.resolve("alpha.txt").exists());assertEquals(sibling.receipt,SharedTrash.children(root,TrashPath(root,originalRecord.id,"","Folder")).single{it.originalName=="alpha.txt"}.receipt);val afterMove=SharedTrash.displayed(root).single{it.id==originalRecord.id}.receipt!!;assertEquals(metadata,afterMove.infoText);assertEquals(originalReceipt.info,afterMove.info);assertEquals(originalReceipt.root,afterMove.root)
            swipe(activity,-1);runner.sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK);settle();runner.sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK);settle();hit(row(activity,"alpha.txt"),true);hit(row(activity,"beta.txt"),hold=650);assertTrue(selected(activity,"alpha.txt"));assertTrue(selected(activity,"beta.txt"));hit(row(activity,"alpha.txt"),hold=650);menu("Restore")
            val end=SystemClock.elapsedRealtime()+8000;while((!folder.resolve("alpha.txt").exists()||!folder.resolve("beta.txt").exists())&&SystemClock.elapsedRealtime()<end)settle()
            assertEquals("alpha",folder.resolve("alpha.txt").readText());assertEquals("beta",folder.resolve("beta.txt").readText());assertEquals(2,SharedTrash.displayed(root).size)
            // Still inside Folder: whole-Trash Empty must be explicit and affect other records too.
            row(activity,"Deep");val beforeCancel=SharedTrash.displayed(root).associate{it.id to it.receipt};hit(toolbar(activity,"Empty Trash"));menu("Cancel");assertEquals(beforeCancel,SharedTrash.displayed(root).associate{it.id to it.receipt});assertEquals(2,SharedTrash.displayed(root).size)
            hit(toolbar(activity,"Empty Trash"));menu("Empty Trash")
            val done=SystemClock.elapsedRealtime()+8000;while(SharedTrash.displayed(root).isNotEmpty()&&SystemClock.elapsedRealtime()<done)settle()
            assertTrue(SharedTrash.displayed(root).isEmpty());assertEquals("retain",unknown.readText());assertEquals("alpha",folder.resolve("alpha.txt").readText())
        }finally{runner.runOnMainSync{activity.finish()};settle();app.getSharedPreferences("owned-fixture",0).edit().clear().commit();root.deleteRecursively()}
    }
    @Test fun actualOwnedGenericSharedTrashDescriptorCapabilities(){
        onlyFixture();check(android.os.Environment.isExternalStorageManager())
        val download=android.os.Environment.getExternalStoragePublicDirectory(android.os.Environment.DIRECTORY_DOWNLOADS).canonicalFile
        val root=download.resolve("MyFMSelectionFixture-${UUID.randomUUID()}");check(root.mkdir());val rootId=TrashNative.stamp(root.path).substringBefore('|')
        android.util.Log.i("MyFMOwnedSelection","Owned generic root ${root.name} identity $rootId")
        // On any uncertainty leave the exact synthetic nonce root for inspection; never path-only cleanup.
        val folder=root.resolve("Folder").apply{check(mkdir())};val a=folder.resolve("alpha.txt").apply{writeText("alpha")};val aid=TrashNative.stamp(a.path).substringBefore('|');folder.resolve("beta.txt").writeText("beta");folder.resolve("Deep/Sub").mkdirs();folder.resolve("Deep/Sub/leaf.txt").writeText("deep")
        val archive=Archives.compressGroup(listOf(a,folder.resolve("beta.txt")),"zip");ZipFile(archive).use{assertEquals(setOf("alpha.txt","beta.txt"),it.entries().asSequence().map{e->e.name}.toSet())};val id=SharedTrash.put(root,folder);val bin=root.resolve(".MyFM-Trash");val binId=TrashNative.stamp(bin.path).substringBefore('|')
        val item=SharedTrash.displayed(root).single();assertEquals(id,item.id);assertNotNull(item.receipt)
        val deep=SharedTrash.children(root,TrashPath(root,id,"Deep/Sub","Folder")).single();assertEquals("deep",SharedTrash.readable(deep).readText());val children=SharedTrash.children(root,TrashPath(root,id,"","Folder"));SharedTrash.restoreChecked(children.single{it.originalName=="alpha.txt"});SharedTrash.deleteChecked(children.single{it.originalName=="beta.txt"})
        assertEquals("alpha",a.readText());assertEquals(aid,TrashNative.stamp(a.path).substringBefore('|'));val folderId=TrashNative.stamp(folder.path).substringBefore('|');SharedTrash.deleteChecked(SharedTrash.displayed(root).single())
        assertEquals(aid,TrashNative.stamp(a.path).substringBefore('|'));assertTrue(a.delete());assertEquals(folderId,TrashNative.stamp(folder.path).substringBefore('|'));assertEquals(emptyList<File>(),folder.listFiles()!!.toList());assertTrue(folder.delete())
        assertEquals(binId,TrashNative.stamp(bin.path).substringBefore('|'));assertEquals(emptyList<File>(),bin.listFiles()!!.toList());assertTrue(bin.delete())
        assertEquals(rootId,TrashNative.stamp(root.path).substringBefore('|'));assertEquals(emptyList<File>(),root.listFiles()!!.toList());assertTrue(root.delete());assertFalse(root.exists())
    }
    @Test fun physicalLocalMultipleMoveOneClipboardGroup(){
        val root=ownedUiRoot();root.resolve("one.txt").writeText("one");root.resolve("two.txt").writeText("two");val destination=root.resolve("Destination").apply{mkdir()};val activity=launch(root,destination)
        try {
            hit(row(activity,"one.txt"),true);hit(row(activity,"two.txt"));assertTrue(selected(activity,"one.txt"));assertTrue(selected(activity,"two.txt"))
            hit(toolbar(activity,"Selected actions"));menu("Move");swipe(activity,1);hit(toolbar(activity,"More options"));menu("Paste 2 items")
            val deadline=SystemClock.elapsedRealtime()+8000;while((!destination.resolve("one.txt").exists()||!destination.resolve("two.txt").exists())&&SystemClock.elapsedRealtime()<deadline)settle()
            assertEquals("one",destination.resolve("one.txt").readText());assertEquals("two",destination.resolve("two.txt").readText());assertFalse(root.resolve("one.txt").exists());assertFalse(root.resolve("two.txt").exists())
        }finally{runner.runOnMainSync{activity.finish()};settle();root.deleteRecursively()}
    }
    @Test fun physicalVisiblePasteCopyRepeatCutAndPane() {
        val root = ownedUiRoot(); files(root)
        val dest = root.resolve("Other").apply { check(mkdir()) }
        val nested = dest.resolve("Nested").apply { check(mkdir()) }
        val activity = launch(root,dest)
        fun noPaste() { runner.runOnMainSync { assertFalse(deck(activity).page.descendants.any { it.isShown && it.contentDescription == "Paste" }) } }
        fun fileEquals(file: File, value: String) {
            val deadline=SystemClock.elapsedRealtime()+8000
            while(!file.isFile && SystemClock.elapsedRealtime()<deadline) settle()
            assertEquals(value,file.readText())
        }
        try {
            row(activity,"alpha.txt"); noPaste()
            hit(row(activity,"alpha.txt"),true); hit(toolbar(activity,"Copy selected"))
            swipe(activity,1); row(activity,"Nested")
            runner.runOnMainSync { assertFalse(deck(activity).page.descendants.any { it.isShown && it.contentDescription == "Clear selection" }) }
            hit(toolbar(activity,"Paste")); fileEquals(dest.resolve("alpha.txt"),"alpha")
            row(activity,"alpha.txt")
            var searchAction:View?=null;runner.runOnMainSync{searchAction=deck(activity).page.descendants.firstOrNull{it.isShown&&it.contentDescription=="Search"}}
            if(searchAction!=null) hit(searchAction!!) else {hit(toolbar(activity,"More options"));menu("Search")}
            assertTrue(toolbar(activity,"Paste").isShown);hit(toolbar(activity,"Close search"))
            hit(row(activity,"Nested")); hit(toolbar(activity,"Paste")); fileEquals(nested.resolve("alpha.txt"),"alpha")
            assertTrue(root.resolve("alpha.txt").isFile)
            swipe(activity,-1); assertTrue(selected(activity,"alpha.txt")); hit(toolbar(activity,"Clear selection"))
            hit(row(activity,"bundle.zip"));row(activity,"inside.txt");noPaste()
            hit(toolbar(activity,"Up"));row(activity,"zeta.txt");assertTrue(toolbar(activity,"Paste").isShown)
            hit(row(activity,"zeta.txt"),true); hit(toolbar(activity,"Selected actions")); menu("Move")
            swipe(activity,1); row(activity,"alpha.txt"); hit(toolbar(activity,"Paste")); fileEquals(nested.resolve("zeta.txt"),"zeta")
            row(activity,"zeta.txt"); assertFalse(root.resolve("zeta.txt").exists()); noPaste()
        } finally { runner.runOnMainSync { activity.finish() }; settle(); root.deleteRecursively() }
    }

    @Test fun physicalPartialPasteRetainsOnlyUnconsumedCopy() {
        val root=ownedUiRoot();files(root);val dest=root.resolve("Other").apply{check(mkdir())};val activity=launch(root,dest)
        try {
            hit(row(activity,"alpha.txt"),true);hit(row(activity,"zeta.txt"));hit(toolbar(activity,"Copy selected"))
            // Deliberate owned source replacement after the exact selection receipt, before Paste.
            root.resolve("zeta.txt").writeText("changed after Copy")
            swipe(activity,1);hit(toolbar(activity,"Paste"));row(activity,"alpha.txt")
            assertEquals("alpha",dest.resolve("alpha.txt").readText());assertFalse(dest.resolve("zeta.txt").exists())
            hit(toolbar(activity,"Paste"));settle();assertEquals(setOf("alpha.txt"),dest.list()!!.toSet())
            assertTrue(toolbar(activity,"Paste").isShown);hit(toolbar(activity,"More options"));menu("Clear clipboard")
            runner.runOnMainSync{assertFalse(deck(activity).page.descendants.any{it.isShown&&it.contentDescription=="Paste"})}
        }finally{runner.runOnMainSync{activity.finish()};settle();root.deleteRecursively()}
    }

    private fun editActualSheet(value:String) {
        fun field(node:android.view.accessibility.AccessibilityNodeInfo?):android.view.accessibility.AccessibilityNodeInfo? {
            if(node==null)return null
            if(node.isVisibleToUser && node.isEditable)return node
            for(i in 0 until node.childCount) {val result=field(node.getChild(i));if(result!=null)return result}
            return null
        }
        val end=SystemClock.elapsedRealtime()+5000
        while(SystemClock.elapsedRealtime()<end) {
            val node=field(runner.uiAutomation.rootInActiveWindow)
            if(node!=null) {
                val bounds=Rect();node.getBoundsInScreen(bounds);assertFalse(bounds.isEmpty)
                touch(bounds.exactCenterX(),bounds.exactCenterY())
                // The actual merged editable sheet owns standard platform accessibility input.
                val active=field(runner.uiAutomation.rootInActiveWindow) ?: node
                assertTrue(active.performAction(android.view.accessibility.AccessibilityNodeInfo.ACTION_SET_TEXT,android.os.Bundle().apply {
                    putCharSequence(android.view.accessibility.AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE,value)
                }));settle();return
            }
            settle()
        }
        error("Missing actual owned rename/create editable sheet")
    }

    /** Locate the real separately owned rename Dialog button; never call its action or callback. */
    private fun sheetButton(label:String) {
        fun modal():Any?=MainActivity::class.java.getDeclaredField("modal").apply{isAccessible=true}.get(activeActivity)
        val button=await("actual sheet $label button") {
            val sheet=modal() as? smallthingz.ui.reverb.ReverbRecordingRenameSheet ?: return@await null
            fun get(name:String)=sheet.javaClass.getDeclaredField(name).apply{isAccessible=true}.get(sheet)
            val title=get("title") as String;val cancel=get("cancelLabel") as String
            assertTrue("Actual sheet label $title / $cancel",label==title||label==cancel)
            val dialog=get("dialog") as android.app.Dialog
            val view=get(if(label==cancel)"cancel" else "confirm") as View
            val bounds=Rect()
            if(!dialog.isShowing || view.rootView!==dialog.window?.decorView?.rootView || !view.isShown || !view.getGlobalVisibleRect(bounds) || bounds.isEmpty)null
            else view
        }
        android.util.Log.i("MyFMOwnedSelection","Physical rename/create sheet button $label ${button.width}x${button.height}")
        hit(button)
        await("actual sheet dismissed") { if(modal() !is smallthingz.ui.reverb.ReverbRecordingRenameSheet) true else null }
    }

    private fun assertPopupActions(present:Set<String>,absent:Set<String>) {
        val end=SystemClock.elapsedRealtime()+5000
        while(SystemClock.elapsedRealtime()<end) {
            val labels=linkedSetOf<String>()
            runner.runOnMainSync {
                val modal=MainActivity::class.java.getDeclaredField("modal").apply{isAccessible=true}.get(activeActivity)
                if(modal is ViewGroup) for(v in sequenceOf(modal)+modal.descendants) {
                    val info=v.createAccessibilityNodeInfo();labels.addAll(listOfNotNull(v.contentDescription?.toString(),info?.text?.toString(),info?.contentDescription?.toString()))
                }
            }
            if(labels.containsAll(present)) {assertTrue("Unexpected singleton menu $labels",labels.intersect(absent).isEmpty());return}
            settle()
        }
        error("Expected actual menu labels $present")
    }

    @Test fun physicalSingleSelectedRenameExtractAndDirectNew() {
        val root=ownedUiRoot();files(root);val dest=root.resolve("Other").apply{check(mkdir())};root.resolve("owned-test.apk").writeText("not an installable package")
        val activity=launch(root,dest)
        fun settledWrite() {await("owned worker settled") {val writing=MainActivity::class.java.getDeclaredField("writing").apply{isAccessible=true}.getBoolean(activity);if(!writing && deck(activity).page.descendants.filterIsInstance<RecyclerView>().any{it.isEnabled}) true else null}}
        try {
            val alpha=row(activity,"alpha.txt");val amount=android.text.format.Formatter.formatShortFileSize(activity,5L)
            await("file size below name"){alpha.descendants.filterIsInstance<TextView>().firstOrNull{it.isShown&&it.text.toString()==amount}}
            val folder=row(activity,"Folder");await("direct count"){folder.descendants.filterIsInstance<TextView>().firstOrNull{it.isShown&&it.text.toString()=="1 item"}}
            hit(alpha,true);hit(toolbar(activity,"Selected actions"));assertPopupActions(setOf("Rename","Open with","Copy","Compress"),setOf("Install","Extract"))
            menu("Rename");editActualSheet("renamed.txt");sheetButton("Rename");row(activity,"renamed.txt");assertEquals("alpha",root.resolve("renamed.txt").readText());assertFalse(root.resolve("alpha.txt").exists())
            hit(row(activity,"renamed.txt"),true);hit(toolbar(activity,"Selected actions"));menu("Rename");editActualSheet("wrong.txt")
            root.resolve("renamed.txt").writeText("changed after prompt")
            sheetButton("Rename");settledWrite();row(activity,"renamed.txt");assertFalse(root.resolve("wrong.txt").exists());assertEquals("changed after prompt",root.resolve("renamed.txt").readText())
            // Return to a clean selection without forcing a popup action on additional rows.
            var clear:View?=null;runner.runOnMainSync{clear=deck(activity).page.descendants.firstOrNull{it.isShown&&it.contentDescription=="Clear selection"}};clear?.let{hit(it)}
            hit(row(activity,"bundle.zip"),true);hit(toolbar(activity,"Selected actions"));assertPopupActions(setOf("Rename","Extract","Extract with password","Open in new pane","Open with"),setOf("Install"));menu("Extract")
            val limit=SystemClock.elapsedRealtime()+8000;while(!root.resolve("bundle/inside.txt").exists()&&SystemClock.elapsedRealtime()<limit)settle()
            assertEquals("archive",root.resolve("bundle/inside.txt").readText())
            row(activity,"bundle"); var selectedClear:View?=null;runner.runOnMainSync{selectedClear=deck(activity).page.descendants.firstOrNull{it.isShown&&it.contentDescription=="Clear selection"}};selectedClear?.let{hit(it)}
            hit(row(activity,"owned-test.apk"),true);hit(toolbar(activity,"Selected actions"));assertPopupActions(setOf("Install","Rename","Open with"),emptySet());runner.sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK);settle();hit(toolbar(activity,"Clear selection"))
            hit(row(activity,"Folder"),true);hit(row(activity,"bundle.zip"));hit(toolbar(activity,"Selected actions"));assertPopupActions(setOf("Copy","Compress"),setOf("Rename","Open with","Extract","Open in new pane"));runner.sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK);settle();hit(toolbar(activity,"Clear selection"))
            swipe(activity,1);hit(toolbar(activity,"New"));menu("Folder");editActualSheet("cancelled");sheetButton("Cancel");assertFalse(dest.resolve("cancelled").exists())
            hit(toolbar(activity,"New"));menu("Folder");editActualSheet("created");sheetButton("Folder");row(activity,"created");assertTrue(dest.resolve("created").isDirectory)
            hit(row(activity,"created"));hit(toolbar(activity,"New"));menu("File");editActualSheet("new.txt");sheetButton("File");row(activity,"new.txt");assertTrue(dest.resolve("created/new.txt").isFile)
            dest.resolve("created/new.txt").writeText("keep existing")
            hit(toolbar(activity,"More options"));menu("New");menu("File");editActualSheet("new.txt");sheetButton("File");settledWrite();assertEquals("keep existing",dest.resolve("created/new.txt").readText())
        }finally{runner.runOnMainSync{activity.finish()};settle();root.deleteRecursively()}
    }

    @Test fun physicalOrdinaryRowsNeverRestartExplicitRecursiveScan() {
        val root=ownedUiRoot();files(root);val other=root.resolve("Other").apply{check(mkdir())}
        val wide=root.resolve("Wide").apply{check(mkdir())};repeat(128){check(wide.resolve("owned-$it").createNewFile())}
        val launched=SystemClock.elapsedRealtime();val activity=launch(root,other)
        // Observe the actual existing scanner-entry flag in the isolated app, not a fake implementation.
        val observed=Class.forName("dev.myfm.MainActivityKt").getDeclaredField("scannerUsed").apply{isAccessible=true}.get(null) as java.util.concurrent.atomic.AtomicBoolean
        try {
            observed.set(false)
            val folder=row(activity,"Folder");await("initial direct metadata"){folder.descendants.filterIsInstance<TextView>().firstOrNull{it.isShown&&it.text.toString()=="1 item"}}
            assertFalse(observed.get())
            val wideRow=row(activity,"Wide");await("wide direct count"){wideRow.descendants.filterIsInstance<TextView>().firstOrNull{it.isShown&&it.text.toString()=="128 items"}}
            android.util.Log.i("MyFMOwnedSelection","Direct counts available on first mounted page at ${SystemClock.elapsedRealtime()-launched}ms (128 children, no recursion)")
            val analysisStart=SystemClock.elapsedRealtime();hit(toolbar(activity,"More options"));menu("Scan sizes")
            val amount=android.text.format.Formatter.formatShortFileSize(activity,6L+root.resolve("Folder").length())
            await("explicit analysis entered"){if(observed.get()) true else null}
            val scanned=row(activity,"Folder");await("explicit scanned folder size"){scanned.descendants.filterIsInstance<TextView>().firstOrNull{it.isShown&&it.text.toString()==amount}}
            android.util.Log.i("MyFMOwnedSelection","Explicit analysis folder size available at ${SystemClock.elapsedRealtime()-analysisStart}ms")
            observed.set(false)
            val normalStart=SystemClock.elapsedRealtime();hit(toolbar(activity,"More options"));menu("File view")
            val normal=row(activity,"Folder");await("normal count after prior analysis"){normal.descendants.filterIsInstance<TextView>().firstOrNull{it.isShown&&it.text.toString()=="1 item"}}
            assertFalse("Ordinary view must not restart Scanner with history",observed.get())
            android.util.Log.i("MyFMOwnedSelection","Normal direct count after analysis history at ${SystemClock.elapsedRealtime()-normalStart}ms")
            val switchStart=SystemClock.elapsedRealtime();swipe(activity,1);swipe(activity,-1);row(activity,"Folder");assertFalse(observed.get())
            android.util.Log.i("MyFMOwnedSelection","Two physical pane switches and current folder at ${SystemClock.elapsedRealtime()-switchStart}ms")
            hit(toolbar(activity,"Pane 1 of 2"));SystemClock.sleep(350);settle();runner.sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK);SystemClock.sleep(350);settle()
            val returned=row(activity,"Folder");await("count after overview return"){returned.descendants.filterIsInstance<TextView>().firstOrNull{it.isShown&&it.text.toString()=="1 item"}}
            assertFalse(observed.get())
        }finally{runner.runOnMainSync{activity.finish()};settle();root.deleteRecursively()}
    }

}
