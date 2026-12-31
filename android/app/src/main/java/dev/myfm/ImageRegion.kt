package dev.myfm

import android.graphics.*
import android.media.ExifInterface
import java.io.File
import kotlin.math.*

/** Only revisit a downsampled, unchanged local still. Remote/animated
 * sources keep their decoder's frame instead of opening a second stream. */
internal class ImageRegion private constructor(
    private val file:File,private val receipt:LocalFileReceipt,private val width:Int,private val height:Int
) {
    companion object {
        fun create(file:File,receipt:LocalFileReceipt,w:Int,h:Int):ImageRegion? {
            val rotation=runCatching{ExifInterface(file.path).getAttributeInt(ExifInterface.TAG_ORIENTATION,0)}.getOrNull()
            // The original ImageDecoder handles rotations and mirrors. Never
            // overlay untransformed source coordinates on that oriented frame.
            if(rotation!=0 && rotation!=ExifInterface.ORIENTATION_NORMAL)return null
            return ImageRegion(file,receipt,w,h)
        }

        fun sourceRect(crop:PageCrop,w:Int,h:Int):Rect {
            val factor=w.toDouble()/crop.span
            return Rect(floor(-crop.left*factor).toInt().coerceIn(0,w),
                floor(-crop.top*factor).toInt().coerceIn(0,h),
                ceil((crop.viewportWidth-crop.left)*factor).toInt().coerceIn(0,w),
                ceil((crop.viewportHeight-crop.top)*factor).toInt().coerceIn(0,h))
        }
    }

    @Suppress("DEPRECATION")
    fun render(crop:PageCrop):Bitmap? {
        if(receipt!=LocalFileReceipt.read(file))return null
        val region=sourceRect(crop,width,height)
        if(region.isEmpty || region.width().toLong()*region.height()>4_000_000)return null
        val decoder=BitmapRegionDecoder.newInstance(file.path,false)
        val tile=try {
            if(decoder.width!=width || decoder.height!=height)return null
            decoder.decodeRegion(region,null) ?: return null
        }finally{decoder.recycle()}
        try {
            if(receipt!=LocalFileReceipt.read(file))return null
            val scale=min(1f,sqrt(3_000_000f/crop.viewportWidth/crop.viewportHeight))
            val output=Bitmap.createBitmap(max(1,(crop.viewportWidth*scale).roundToInt()),
                max(1,(crop.viewportHeight*scale).roundToInt()),Bitmap.Config.ARGB_8888)
            val ratio=crop.span/width
            Canvas(output).apply{
                scale(scale,scale)
                translate(crop.left+region.left*ratio,crop.top+region.top*ratio)
                scale(ratio,ratio)
                drawBitmap(tile,0f,0f,Paint(Paint.FILTER_BITMAP_FLAG))
            }
            return output
        }finally{tile.recycle()}
    }
}
