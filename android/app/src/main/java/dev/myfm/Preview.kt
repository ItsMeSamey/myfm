package dev.myfm

import android.app.Activity
import android.content.Intent
import android.graphics.*
import android.graphics.drawable.Animatable
import android.graphics.pdf.PdfRenderer
import android.os.ParcelFileDescriptor
import android.text.TextUtils
import android.view.Gravity
import android.view.View
import android.webkit.MimeTypeMap
import android.widget.*
import androidx.activity.ComponentActivity
import androidx.activity.addCallback
import androidx.core.content.FileProvider
import android.view.ViewGroup
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.ViewCompat
import androidx.lifecycle.*
import kotlinx.coroutines.*
import smallthingz.ui.icons.MaterialRoundedIcon as Icon
import smallthingz.ui.icons.MaterialRoundedIconDrawable
import java.io.File

object Preview {
    fun mime(file: File): String {
        val ext = file.extension.lowercase()
        when (ext) {
            "m4a","m4b","m4p" -> return "audio/mp4"
            "oga","opus","ogg" -> return "audio/ogg"
            "flac" -> return "audio/flac"
            "aiff","aif" -> return "audio/aiff"
            "wma" -> return "audio/x-ms-wma"
            "ape","wv","dsf","dff","mka","alac" -> return "audio/x-$ext"
        }
        return MimeTypeMap.getSingleton().getMimeTypeFromExtension(ext) ?: when (ext) {
            "md", "log", "ini", "toml", "yaml", "yml", "kt", "rs", "py", "sh" -> "text/plain"
            else -> "application/octet-stream"
        }
    }

    fun external(activity: Activity, file: File) {
        try {
            val uri = FileProvider.getUriForFile(activity, "${activity.packageName}.files", file)
            val intent = Intent(Intent.ACTION_VIEW).setDataAndType(uri, mime(file))
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
            activity.startActivity(Intent.createChooser(intent, "Open with"))
        } catch (_: RuntimeException) {
            Toast.makeText(activity, "Cannot share this file", Toast.LENGTH_SHORT).show()
        }
    }

    fun open(activity: ComponentActivity, file: File) {
        val type = mime(file)
        val kind = when (type) {
            "application/pdf" -> "pdf"
            "application/json", "application/xml", "application/javascript" -> "text"
            else -> type.substringBefore('/')
        }
        if (kind !in listOf("image", "pdf", "text", "audio", "video")) return external(activity, file)
        Viewer(activity, file).display(kind)
    }

    private class Viewer(val host: ComponentActivity, val file: File) : DefaultLifecycleObserver {
        private val context get() = host
        private val scope = MainScope()
        private val back = host.onBackPressedDispatcher.addCallback { dismiss() }
        private val content = host.findViewById<ViewGroup>(android.R.id.content)
        private val browser = content.getChildAt(0)
        private val isShowing get() = root.parent != null
        private val colors = host.palette()
        private val density = host.resources.displayMetrics.density
        private fun dp(n: Int) = (n * density).toInt()
        private val root = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            background = appearance.backdrops.pageBackground(colors)
        }
        private val body = FrameLayout(context)
        private val busy = ProgressBar(context)
        private var player: VideoView? = null
        private fun row() = LinearLayout(context).apply { gravity = Gravity.CENTER }
        private fun label(value: String) = TextView(context).apply {
            text = value
            textSize = 16f
            setTextColor(colors.ink)
        }
        private fun button(icon: Icon, hint: String, click: () -> Unit) =
            context.iconAction(icon,hint,colors.ink,click).apply {
                val side = dp(appearance.toolbars.action.minimumTargetDp.toInt())
                layoutParams = LinearLayout.LayoutParams(side,side)
            }

        fun display(kind: String) {
            ViewCompat.setOnApplyWindowInsetsListener(root) { v, insets ->
                val bars = insets.getInsets(WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout())
                v.setPadding(bars.left, bars.top, bars.right, bars.bottom)
                insets
            }
            root.addView(row().apply {
                addView(button(Icon.Close, "Close") { dismiss() })
                addView(label(file.name).apply {
                    setSingleLine()
                    ellipsize = TextUtils.TruncateAt.MIDDLE
                }, LinearLayout.LayoutParams(0, -2, 1f))
                addView(button(Icon.Devices, "Open with") { external(host, file) })
            })
            root.addView(body, LinearLayout.LayoutParams(-1, 0, 1f))
            body.addView(busy, FrameLayout.LayoutParams(dp(36), dp(36), Gravity.CENTER))
            browser.visibility = View.GONE
            content.addView(root,-1,-1)
            root.requestApplyInsets()
            host.lifecycle.addObserver(this)
            when (kind) {
                "audio", "video" -> play(kind == "audio")
                "pdf" -> pdf()
                "text" -> textPreview()
                else -> image()
            }
        }

        private fun dismiss() {
            if (!isShowing) return
            back.remove()
            scope.cancel()
            host.lifecycle.removeObserver(this)
            player?.stopPlayback()
            content.removeView(root)
            browser.visibility = View.VISIBLE
        }

        override fun onStop(owner: LifecycleOwner) { player?.pause() }
        override fun onDestroy(owner: LifecycleOwner) { dismiss() }

        private fun fallback() {
            if (!isShowing) return
            dismiss()
            external(host, file)
        }

        private fun <T> load(read: () -> T, bind: (T) -> Unit) = scope.launch {
            busy.visibility = View.VISIBLE
            try {
                bind(withContext(Dispatchers.IO) { read() })
                busy.visibility = View.GONE
            } catch (e: CancellationException) {
                throw e
            } catch (_: Exception) {
                fallback()
            }
        }

        private fun image() = load({
            ImageDecoder.decodeDrawable(ImageDecoder.createSource(file)) { decoder, info, _ ->
                val side = maxOf(info.size.width, info.size.height)
                decoder.setTargetSampleSize((side - 1) / 2560 + 1)
            }
        }) { drawable ->
            body.addView(ImageView(context).apply { setImageDrawable(drawable) })
            if (drawable is Animatable) {
                drawable.start()
                scope.launch { try { awaitCancellation() } finally { drawable.stop() } }
            }
        }

        private fun textPreview() = load({
            val limit = 256 * 1024
            val bytes = ByteArray(limit + 1)
            var n = 0
            file.inputStream().use { input ->
                while (n < bytes.size) {
                    val read = input.read(bytes, n, bytes.size - n)
                    if (read <= 0) break
                    n += read
                }
            }
            String(bytes, 0, minOf(n, limit), Charsets.UTF_8) + if (n > limit) "\n… [Preview truncated]" else ""
        }) { value ->
            body.addView(ScrollView(context).apply {
                addView(label(value).apply {
                    typeface = Typeface.MONOSPACE
                    setTextIsSelectable(true)
                    textSize = 14f
                    setPadding(dp(16), dp(8), dp(16), dp(16))
                })
            })
        }

        private fun pdf() {
            val view = ImageView(context)
            body.addView(view, 0)
            val count = label("")
            var index = 0
            lateinit var prev: View
            lateinit var next: View
            fun render(page: Int) {
                prev.isEnabled = false
                next.isEnabled = false
                load({
                    ParcelFileDescriptor.open(file, ParcelFileDescriptor.MODE_READ_ONLY).use { fd ->
                        PdfRenderer(fd).use { pdf ->
                            pdf.openPage(page).use { p ->
                                val scale = 2400f / maxOf(p.width, p.height)
                                val bmp = Bitmap.createBitmap(maxOf(1, (p.width * scale).toInt()),
                                    maxOf(1, (p.height * scale).toInt()), Bitmap.Config.ARGB_8888)
                                bmp.eraseColor(Color.WHITE)
                                p.render(bmp, null, null, PdfRenderer.Page.RENDER_MODE_FOR_DISPLAY)
                                bmp to pdf.pageCount
                            }
                        }
                    }
                }) { (bmp, pages) ->
                    index = page
                    view.setImageBitmap(bmp)
                    count.text = "  ${page + 1} / $pages  "
                    prev.isEnabled = page > 0
                    next.isEnabled = page + 1 < pages
                    prev.alpha = if (prev.isEnabled) 1f else .3f
                    next.alpha = if (next.isEnabled) 1f else .3f
                }
            }
            prev = button(Icon.ArrowBack, "Previous page") { render(index - 1) }
            next = button(Icon.ArrowBack, "Next page") { render(index + 1) }.apply { rotation = 180f }
            root.addView(row().apply { addView(prev); addView(count); addView(next) })
            render(0)
        }

        private fun play(audio: Boolean) {
            val video = VideoView(context)
            player = video
            body.addView(video, 0, FrameLayout.LayoutParams(-1, -1, Gravity.CENTER))
            if (audio) {
                val art = ImageView(context).apply {
                    setImageDrawable(MaterialRoundedIconDrawable(Icon.AudioFile,density,colors.muted))
                }
                body.addView(art,FrameLayout.LayoutParams(dp(96),dp(96),Gravity.CENTER))
                scope.launch {
                    val cover = withContext(Dispatchers.IO) { audioCover(file,dp(320).coerceAtMost(1024)) }
                        ?: return@launch
                    val side = minOf(dp(320),body.width,body.height)
                    if (side > 0) art.layoutParams = FrameLayout.LayoutParams(side,side,Gravity.CENTER)
                    art.setImageBitmap(cover)
                }
            }
            val controls = MediaController(context)
            video.setMediaController(controls)
            controls.setAnchorView(body)
            body.setOnClickListener { controls.show(if (audio) 0 else 3000) }
            video.setOnErrorListener { _, _, _ -> fallback(); true }
            video.setOnPreparedListener {
                busy.visibility = View.GONE
                if (isShowing && body.isAttachedToWindow) controls.show(if (audio) 0 else 3000)
            }
            video.setVideoPath(file.absolutePath)
            video.start()
        }
    }
}
