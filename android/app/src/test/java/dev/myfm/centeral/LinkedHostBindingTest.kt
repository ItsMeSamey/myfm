// SPDX-License-Identifier: MIT
package dev.myfm.centeral

import android.app.Application
import android.content.ContentProvider
import android.content.ContentValues
import android.content.Context
import android.content.pm.ApplicationInfo
import android.content.pm.PackageInfo
import android.content.pm.ProviderInfo
import android.content.pm.Signature
import android.content.pm.SigningInfo
import android.database.Cursor
import android.net.Uri
import android.os.Bundle
import android.os.Handler
import android.os.HandlerThread
import android.os.Looper
import android.os.Message
import android.os.Messenger
import android.os.ParcelFileDescriptor
import android.os.Process
import com.smallthingz.mysync.client.Identity
import com.smallthingz.mysync.client.LinkedHostBinding as Wire
import org.junit.*
import org.junit.Assert.*
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowBinder
import org.robolectric.shadows.ShadowContentResolver
import java.io.FileNotFoundException
import java.security.cert.CertificateFactory
import java.util.concurrent.atomic.AtomicInteger

/** Actual Binder/Messenger framework entry against an owned synthetic
 * PackageManager+provider fixture. Native mode9 not faked or claimed. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk=[35],manifest=Config.NONE,application=Application::class,packageName="app.itsmesamey.myfm")
class LinkedHostBindingTest {
    private val app get()=RuntimeEnvironment.getApplication() as Application
    private val uid get()=(Process.myUid()/100_000)*100_000+12345
    private val identity=Identity("a".repeat(64),"b".repeat(64),"c".repeat(64))
    private val demand=Wire.Demand("d".repeat(32),identity)
    private val pkg="app.itsmesamey.mysync"
    private val authority="$pkg.ipc"
    private val opens=AtomicInteger()
    private lateinit var provider:Provider
    private val cert by lazy {
        Signature(requireNotNull(javaClass.getResourceAsStream("/centeral-release-public-cert.pem")).use{
            CertificateFactory.getInstance("X.509").generateCertificate(it).encoded
        })
    }
    @Suppress("DEPRECATION")
    private fun install(signers:Array<Signature> = arrayOf(cert)){
        val appInfo=ApplicationInfo().apply{packageName=pkg;uid=this@LinkedHostBindingTest.uid;enabled=true;targetSdkVersion=35}
        val p=ProviderInfo().apply{
            packageName=pkg;applicationInfo=appInfo;authority=this@LinkedHostBindingTest.authority
            name="com.smallthingz.centeral.CenteralProvider";enabled=true;exported=true
        }
        val info=PackageInfo().apply{
            packageName=pkg;applicationInfo=appInfo;providers=arrayOf(p)
            firstInstallTime=1;lastUpdateTime=2;setLongVersionCode(1)
            requestedPermissions=arrayOf("app.itsmesamey.mysync.permission.SYNC")
            requestedPermissionsFlags=intArrayOf(PackageInfo.REQUESTED_PERMISSION_GRANTED)
            signatures=signers
            signingInfo=SigningInfo().also{shadowOf(it).setSignatures(signers)}
        }
        shadowOf(app.packageManager).installPackage(info)
        shadowOf(app.packageManager).setPackagesForUid(uid,pkg)
        shadowOf(app.packageManager).addOrUpdateProvider(p)
    }
    @Before fun before(){
        install()
        provider=Provider()
        provider.attachInfo(app,ProviderInfo().apply{authority=this@LinkedHostBindingTest.authority})
        ShadowContentResolver.registerProviderInternal(authority,provider)
    }
    @After fun after(){ShadowBinder.reset()}
    @Test fun exactDemandAndReceiptShape(){
        val reply=Messenger(Handler(Looper.getMainLooper()) { true })
        val start=Wire.start(demand,reply)
        assertEquals(demand,Wire.command(start).demand)
        assertTrue(Wire.command(start).start)
        assertFalse(Wire.command(Wire.stop(demand,reply)).start)
        start.data.putString("path","not allowed")
        assertThrows(IllegalArgumentException::class.java){Wire.command(start)}
        assertThrows(IllegalArgumentException::class.java){Wire.Demand("invalid",identity)}
        assertThrows(IllegalArgumentException::class.java){Wire.result(demand,Wire.State.Claimed,"false extra state")}
        val receipt=Wire.receipt(Wire.result(demand,Wire.State.NoGrants,"No folders are shared on this device"))
        assertEquals(demand,receipt.demand);assertEquals(Wire.State.NoGrants,receipt.state)
        assertEquals("No folders are shared on this device",receipt.reason)
        assertEquals("app.itsmesamey.myfm",Wire.intent().component?.packageName)
        assertEquals("dev.myfm.centeral.LinkedFolderHostService",Wire.intent().component?.className)
    }
    @Test fun actualInstalledProviderUidAndPinnedSignerRequired(){
        assertTrue(verifyLinkedHostCaller(app,uid))
        assertFalse(verifyLinkedHostCaller(app,uid+1))
        shadowOf(app.packageManager).setPackagesForUid(uid,pkg,"foreign.same.uid")
        assertFalse(verifyLinkedHostCaller(app,uid))
        install(arrayOf(Signature(byteArrayOf(0,1,2))))
        assertFalse(verifyLinkedHostCaller(app,uid))
        install()
        assertTrue(verifyLinkedHostCaller(app,uid))
    }
    @Test fun actualMessengerInvalidSenderNeverOpensProviderAndExactSenderHonestUnavailable(){
        val service=Robolectric.buildService(LinkedFolderHostService::class.java).create().get()
        val replies=mutableListOf<Wire.Receipt>()
        val reply=Messenger(Handler(Looper.getMainLooper()){message->replies+=Wire.receipt(message);true})
        val remote=Messenger(service.onBind(Wire.intent()))
        val field=LinkedFolderHostService::class.java.getDeclaredField("thread").apply{isAccessible=true}
        val worker=field.get(service) as HandlerThread
        try {
            ShadowBinder.setCallingUid(uid+1)
            remote.send(Wire.start(demand,reply))
            shadowOf(worker.looper).idle()
            shadowOf(Looper.getMainLooper()).idle()
            assertEquals(0,opens.get());assertTrue(replies.isEmpty())
            ShadowBinder.setCallingUid(uid)
            remote.send(Wire.start(demand,reply))
            // Handler worker makes a real AAR inspect call against the owned
            // refusing provider. Never create a fake claimed acknowledgment.
            shadowOf(worker.looper).idle()
            shadowOf(Looper.getMainLooper()).idle()
            assertEquals(1,opens.get())
            val receipt=replies.single()
            assertEquals(demand,receipt.demand)
            assertEquals(Wire.State.Refused,receipt.state)
            assertEquals("MySync service unavailable",receipt.reason)
            service.onUnbind(Wire.intent())
            remote.send(Wire.start(demand,reply))
            shadowOf(worker.looper).idle();shadowOf(Looper.getMainLooper()).idle()
            assertEquals(1,opens.get());assertEquals(1,replies.size)
        } finally {
            ShadowBinder.reset();service.onDestroy();shadowOf(worker.looper).idle()
        }
    }
    private inner class Provider:ContentProvider(){
        override fun onCreate()=true
        override fun openFile(uri:Uri,mode:String):ParcelFileDescriptor{
            assertEquals("content://$authority/resource-exchange/v1",uri.toString())
            assertEquals("rw",mode)
            opens.incrementAndGet()
            throw FileNotFoundException("owned fixture has no native owner")
        }
        override fun getType(uri:Uri):String?=null
        override fun query(uri:Uri,projection:Array<out String>?,selection:String?,selectionArgs:Array<out String>?,sortOrder:String?):Cursor?=null
        override fun insert(uri:Uri,values:ContentValues?):Uri?=null
        override fun update(uri:Uri,values:ContentValues?,selection:String?,selectionArgs:Array<out String>?)=0
        override fun delete(uri:Uri,selection:String?,selectionArgs:Array<out String>?)=0
    }
}
