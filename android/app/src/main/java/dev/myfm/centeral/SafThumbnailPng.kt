// SPDX-License-Identifier: MIT
package dev.myfm.centeral

import java.io.ByteArrayOutputStream
import java.nio.ByteBuffer
import java.util.zip.CRC32

private const val THUMB_EDGE=128
private const val THUMB_MAX=96*1024
// Canonical PNG validation ported from the previous first-party host;
// only our fresh bitmap encoder output enters here, never peer PNG input.
internal fun canonicalSafThumbnailPng(bytes:ByteArray):ByteArray {
    val signature=byteArrayOf(0x89.toByte(),80,78,71,13,10,26,10)
    require(bytes.size in 33..THUMB_MAX && bytes.copyOfRange(0,8).contentEquals(signature))
    val buffer=ByteBuffer.wrap(bytes)
    // Keep the original compressed bytes when already canonical; allocate
    // one replacement only when encoder metadata actually must be removed.
    var out:ByteArrayOutputStream?=null
    var off=8;var count=0;var data=false;var dataEnded=false;var palette=false;var transparency=false
    var color=-1;var depth=-1;var paletteEntries=0;var ended=false;var dataBytes=0
    val colorHints=mutableSetOf<String>()
    while(off<bytes.size) {
        require(count<64 && off<=bytes.size-12)
        val length=buffer.getInt(off)
        require(length>=0 && length<=bytes.size-off-12)
        val end=off+12+length
        val type=bytes.copyOfRange(off+4,off+8)
        require(type.all { it.toInt() in 65..90 || it.toInt() in 97..122 } && type[2].toInt() in 65..90)
        val tag=String(type,Charsets.US_ASCII)
        val crc=CRC32().apply { update(bytes,off+4,4+length) }.value
        require(crc == Integer.toUnsignedLong(buffer.getInt(end-4)))
        if(data && tag!="IDAT" && tag!="IEND") dataEnded=true
        val keep=when(tag) {
            "IHDR" -> {
                require(count==0 && length==13)
                require(buffer.getInt(off+8) in 1..THUMB_EDGE && buffer.getInt(off+12) in 1..THUMB_EDGE)
                depth=bytes[off+16].toInt() and 255;color=bytes[off+17].toInt() and 255
                require(when(color) { 0 -> depth in setOf(1,2,4,8,16); 2,4,6 -> depth in setOf(8,16); 3 -> depth in setOf(1,2,4,8); else -> false })
                require(bytes[off+18].toInt()==0 && bytes[off+19].toInt()==0 && bytes[off+20].toInt() in 0..1)
                true
            }
            "PLTE" -> {
                require(count>0 && !data && !palette && color !in setOf(0,4) && length in 3..768 && length%3==0)
                paletteEntries=length/3;require(color!=3 || paletteEntries <= (1 shl depth));palette=true;true
            }
            "tRNS" -> {
                require(count>0 && !data && !transparency)
                require(when(color) { 0 -> length==2;2 -> length==6;3 -> palette && length in 1..paletteEntries;else -> false })
                transparency=true;true
            }
            "IDAT" -> { require(count>0 && !dataEnded && (color!=3 || palette));data=true;dataBytes+=length;true }
            "IEND" -> { require(data && dataBytes>0 && length==0 && end==bytes.size);ended=true;true }
            // Keep only fixed-format colour-space hints from the fresh raster.
            "sRGB" -> { require(count>0 && !data && !palette && colorHints.add(tag) && length==1 && bytes[off+8].toInt() in 0..3);true }
            "gAMA" -> { require(count>0 && !data && !palette && colorHints.add(tag) && length==4);true }
            "cHRM" -> { require(count>0 && !data && !palette && colorHints.add(tag) && length==32);true }
            // Animated data is not a valid result of single-raster encoding.
            "acTL","fcTL","fdAT" -> error("animated PNG")
            else -> { require(count>0 && type[0].toInt() in 97..122);false }
        }
        if(keep)out?.write(bytes,off,end-off)
        else if(out==null)out=ByteArrayOutputStream(bytes.size).apply { write(bytes,0,off) }
        off=end;count++
        if(ended)break
    }
    require(ended && off==bytes.size)
    return (out?.toByteArray()?:bytes).also { require(it.size in 33..THUMB_MAX) }
}
