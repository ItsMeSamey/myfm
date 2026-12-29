package dev.myfm

import android.content.Context
import android.view.MotionEvent
import android.view.View
import android.widget.ImageView
import smallthingz.ui.components.NativeThemeMode
import smallthingz.ui.components.NativeToolbarContentAction
import smallthingz.ui.icons.MaterialRoundedIcon
import smallthingz.ui.icons.MaterialRoundedIconDrawable
import smallthingz.ui.interaction.view.RowIndication
import smallthingz.ui.interaction.view.readCachedAnimatorDurationScale
import smallthingz.ui.reverb.ReverbDesign

internal val appearance get() = ReverbDesign.appearance
internal fun Context.isDark() = NativeThemeMode.SYSTEM.isDark(resources.configuration)
internal fun Context.palette() = appearance.resolveColorScheme(this,isDark())

internal fun View.indicatePress(ink: Int) {
    if (foreground is RowIndication) return
    val indication = RowIndication.install(this,ink) { readCachedAnimatorDurationScale(context) }
    addOnLayoutChangeListener { _,_,_,_,_,_,_,_,_ ->
        indication.onMeasured(width,height,resources.displayMetrics.density)
    }
    setOnTouchListener { _,event ->
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> indication.press(event.x,event.y)
            MotionEvent.ACTION_UP -> indication.release()
            MotionEvent.ACTION_CANCEL -> indication.cancel()
        }
        false
    }
}

internal fun Context.iconAction(icon: MaterialRoundedIcon, description: String, tint: Int, click: () -> Unit): View {
    return iconAction(MaterialRoundedIconDrawable(icon,resources.displayMetrics.density,tint),description,tint,click)
}

internal fun Context.iconAction(drawable: android.graphics.drawable.Drawable, description: String, tint: Int, click: () -> Unit): View {
    val density = resources.displayMetrics.density
    val style = appearance.toolbars.action
    val image = ImageView(this).apply {
        scaleType = ImageView.ScaleType.CENTER
        setImageDrawable(drawable.mutate().apply { setTint(tint) })
    }
    return NativeToolbarContentAction(this,image,description,null,density,style.minimumTargetDp,tint,true).apply {
        tooltipText = description
        bindAction(density,style.minimumTargetDp,tint,click)
    }
}

internal object MenuIcons : smallthingz.ui.components.NativeMenuIcons<MaterialRoundedIcon> {
    override val check = MaterialRoundedIcon.Check
    override fun create(context: Context, icon: MaterialRoundedIcon, color: Int) =
        ImageView(context).also { bind(it,icon,color) }
    override fun bind(view: View, icon: MaterialRoundedIcon, color: Int) {
        (view as ImageView).setImageDrawable(MaterialRoundedIconDrawable(icon,view.resources.displayMetrics.density,color))
    }
}
