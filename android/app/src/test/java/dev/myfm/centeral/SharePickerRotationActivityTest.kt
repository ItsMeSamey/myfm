// SPDX-License-Identifier: MIT
package dev.myfm.centeral

import android.os.Bundle
import android.os.Environment
import com.smallthingz.mysync.client.Identity
import dev.myfm.MainActivity
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import org.robolectric.annotation.Implementation
import org.robolectric.annotation.Implements
import org.robolectric.shadows.ShadowEnvironment
import java.io.File

@Implements(Environment::class)
class OwnedSharePickerEnvironment:ShadowEnvironment(){
    companion object{
        var owned:File?=null
        @JvmStatic @Implementation(minSdk=30)
        fun isExternalStorageManager(path:File):Boolean=path.canonicalFile==owned?.canonicalFile
    }
}
@RunWith(RobolectricTestRunner::class)
@Config(sdk=[35],qualifiers="w360dp-h800dp-mdpi",shadows=[OwnedSharePickerEnvironment::class])
class SharePickerRotationActivityTest{
    @Test fun actualActivityRestoresExactPendingPickerOwnerWithoutGrant(){
        val app=RuntimeEnvironment.getApplication()
        val root=File(app.cacheDir,"owned-picker-rotation-${System.nanoTime()}").apply{check(mkdir())}.canonicalFile
        root.resolve("Download").mkdir()
        OwnedSharePickerEnvironment.owned=root
        ShadowEnvironment.setExternalStorageDirectory(root.toPath())
        ShadowEnvironment.setExternalStorageState(Environment.MEDIA_MOUNTED)
        app.getSharedPreferences("browser",0).edit().clear().putInt("intro",3).putBoolean("showThumbnails",false).commit()
        app.contentResolver.persistedUriPermissions.clear()
        val field=MainActivity::class.java.getDeclaredField("pendingShare").apply{isAccessible=true}
        val pending=SafShareSelection(Identity("a".repeat(64),"b".repeat(64),"c".repeat(64)),true)
        val state=Bundle()
        val original=Robolectric.buildActivity(MainActivity::class.java).setup()
        try{
            // Model only the already-present pending picker selection. No
            // actual picker, result, provider, or user permission is invoked.
            field.set(original.get(),pending)
            original.saveInstanceState(state)
            assertEquals(pending,SafShareSelection.restore(state.getBundle("pendingLinkedShare")))
        }finally{original.pause().stop().destroy()}
        val successor=Robolectric.buildActivity(MainActivity::class.java).setup(state)
        try{
            assertEquals(pending,field.get(successor.get()))
            val changed=pending.owner.copy(epoch="d".repeat(64))
            assertThrows(IllegalStateException::class.java){exactLinkedIdentity((field.get(successor.get()) as SafShareSelection).owner,changed)}
            assertTrue(app.contentResolver.persistedUriPermissions.isEmpty())
        }finally{
            successor.pause().stop().destroy()
            OwnedSharePickerEnvironment.owned=null
            root.deleteRecursively()
        }
    }
}
