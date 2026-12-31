package dev.myfm

import org.junit.Assert.*
import org.junit.Test
import kotlin.math.*

class PageWindowTest {
    @Test fun anchoredZoomPanFitAndOrientation() {
        val w=PageWindow(1,true,0f)
        w.measure(0,400,200);w.resize(400,800)
        assertEquals(300f,w.top,.01f)
        w.scale(8f,125f,400f)
        assertEquals(8f,w.zoom,0f)
        assertEquals(125f,w.left+125*8,.01f)
        w.pan(50000f,-50000f)
        assertEquals(0f,w.left,0f);assertEquals(-800f,w.top,.01f)
        w.scale(Float.NaN,0f,0f);assertEquals(8f,w.zoom,0f)
        w.resize(800,400);w.fit()
        assertEquals(800f,w.span,0f);assertEquals(0f,w.top,0f)
        w.scale(.01f,0f,0f);assertEquals(1f,w.zoom,0f)
    }
    @Test fun continuousUnequalPagesJumpBoundsAndBottomClamp(){
        val w=PageWindow(3,false,10f)
        w.resize(300,400)
        w.measure(0,100,200);w.measure(1,100,50);w.measure(2,100,150)
        w.pan(0f,-625f)
        assertEquals(1,w.first);assertEquals(-15f,w.top,.01f)
        w.pan(0f,-10000f);assertEquals(2,w.first);assertEquals(-50f,w.top,.01f)
        w.pan(0f,10000f);assertEquals(0,w.first);assertEquals(0f,w.top,0f)
        w.fit();assertEquals(400f,w.pageHeight(0),.01f)
        w.jump(1000);assertTrue(w.first in 0..2)
        w.jump(-100);assertEquals(0,w.first)
        val huge=PageWindow(1_000_000,false,8f)
        huge.resize(360,800);huge.jump(999_999)
        assertTrue(huge.first>=999_997)
    }
    @Test fun boundedRasterForLongWideAndHighResolutionPages(){
        for(a in listOf(.001f,.3f,1f,1.414f,10f,300f)){
            val width=DocumentSurface.rasterWidth(24000,a)
            val height=(width*a).roundToInt().coerceIn(1,8192)
            assertTrue(width in 1..3072)
            assertTrue(width*height<=3_002_000)
        }
    }
}
