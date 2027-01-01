package dev.myfm

import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import androidx.core.view.ViewCompat
import androidx.core.view.isVisible
import smallthingz.ui.components.NativeToolbarContentAction
import smallthingz.ui.components.NativeToolbarPopupHost
import smallthingz.ui.components.NativeToolbarPopupSide
import smallthingz.ui.icons.MaterialRoundedIcon as Icon
import smallthingz.ui.icons.MaterialRoundedIconDrawable
import smallthingz.ui.reverb.ReverbApplicationWidgets
import smallthingz.ui.reverb.ReverbEnvironment
import kotlin.math.roundToInt

/** A semantic operation list on the shared anchored host. No local window geometry or invented progress. */
internal class OperationPanel(val anchor: View, private val environment: ReverbEnvironment, canUse:()->Boolean,
    private val onCommand: (Long,Command)->Unit, private val onDismiss:()->Unit) : AutoCloseable {
    enum class Command { PAUSE, RESUME, CANCEL }
    private val context=anchor.context
    private val palette=environment.palette
    private val widgets=ReverbApplicationWidgets(context,environment.theme)
    private val toolbar=environment.appearance.toolbars
    private val recipe=environment.appearance.modals.anchoredPanel
    private fun dp(n:Float)=(n*environment.textDensity.density).roundToInt()
    private val actionSize=dp(toolbar.action.minimumTargetDp)
    private val inset=dp(toolbar.centeredPaddingDp)
    private val glyphSize=dp(toolbar.action.glyphDp)
    private val body=LinearLayout(context).apply { orientation=LinearLayout.VERTICAL }
    val scroll=ScrollView(context).apply { isFillViewport=false;addView(body,ViewGroup.LayoutParams(-1,-2)) }
    private var records=emptyList<FileOperationQueue.Record>()
    private val expandedErrors=HashSet<Long>()
    private var completedExpanded=false
    private var closed=false
    private val host=NativeToolbarPopupHost(anchor,scroll,environment.theme.density,palette,recipe,
        preferredSide={NativeToolbarPopupSide.BELOW},
        // Shared target units: enough room for a useful label plus two inline controls.
        desiredWidthPx={actionSize*7},
        minimumPanelHeightPx={actionSize+2*dp(recipe.verticalPaddingDp)},
        gapPx=inset,marginPx=inset,canUse={!closed&&canUse()},onRetired=::terminate)
    init{ViewCompat.setAccessibilityPaneTitle(scroll,"File operations")}
    fun show(){if(!closed&&!host.show())terminate()}
    fun bind(next:List<FileOperationQueue.Record>){
        if(closed||records==next)return
        records=next
        expandedErrors.retainAll(next.filter{it.state==FileOperationQueue.State.FAILED}.map{it.id}.toSet())
        render()
    }
    private val rows=linkedMapOf<Long,OperationRow>()
    private val finishedHeader=widgets.text("",secondary=true).apply{
        setPadding(2*inset,inset,2*inset,inset);minHeight=actionSize
        gravity=Gravity.CENTER_VERTICAL
        isFocusable=true;indicatePress(palette.ink)
        setOnClickListener{if(host.isShowing){completedExpanded=!completedExpanded;render()}}
    }
    private fun render(){
        if(closed)return
        val offset=scroll.scrollY
        rows.keys.retainAll(records.mapTo(HashSet()){it.id})
        val desired=ArrayList<View>()
        val history=records.filter{it.state==FileOperationQueue.State.COMPLETED||it.state==FileOperationQueue.State.CANCELLED}
        fun view(item:FileOperationQueue.Record):View {
            val row=rows.getOrPut(item.id){OperationRow(item.id)}
            row.bind(item,item.id in expandedErrors)
            return row.view
        }
        records.filterNot{it.state==FileOperationQueue.State.COMPLETED||it.state==FileOperationQueue.State.CANCELLED}
            .forEach{desired+=view(it)}
        if(history.isNotEmpty()){
            val disclosure=MaterialRoundedIconDrawable(if(completedExpanded)Icon.VisibilityOff else Icon.Visibility,
                context.resources.displayMetrics.density,palette.muted).apply{setBounds(0,0,glyphSize,glyphSize)}
            finishedHeader.text="Finished (${history.size})"
            finishedHeader.setCompoundDrawablesRelative(disclosure,null,null,null);finishedHeader.compoundDrawablePadding=inset
            finishedHeader.contentDescription=if(completedExpanded)"Collapse finished operations (${history.size})" else "Expand finished operations (${history.size})"
            desired+=finishedHeader
            if(completedExpanded)history.forEach{desired+=view(it)}
        }
        // Keep surviving row views, focus targets and their ongoing input owners.
        // Only actual membership/order changes detach a row.
        desired.forEachIndexed { index, child ->
            if(body.getChildAt(index)!==child){
                if(child.parent===body)body.removeView(child)
                body.addView(child,index,LinearLayout.LayoutParams(-1,-2))
            }
        }
        while(body.childCount>desired.size)body.removeViewAt(body.childCount-1)
        scroll.post{if(!closed)scroll.scrollTo(0,offset)}
        if(host.isShowing)host.refreshPlacement()
    }

    private inner class OperationRow(private val id:Long){
        private val viewRow=LinearLayout(context).apply{
            gravity=Gravity.CENTER_VERTICAL
            setPadding(2*inset,inset,inset,inset)
            minimumHeight=actionSize
        }
        private val status=ImageView(context).apply{importantForAccessibility=View.IMPORTANT_FOR_ACCESSIBILITY_NO}
        private val label=widgets.text("")
        private var item:FileOperationQueue.Record?=null
        private var expanded=false
        private fun command(icon:Icon,action:Command)=context.iconAction(icon,"",palette.ink){
            if(!closed&&host.isShowing)onCommand(id,action)
        }
        private val pause=command(Icon.Pause,Command.PAUSE)
        private val resume=command(Icon.PlayArrow,Command.RESUME)
        private val cancel=command(Icon.Close,Command.CANCEL)
        private fun disclosure(icon:Icon)=context.iconAction(icon,"",palette.ink){
            if(host.isShowing){if(!expandedErrors.add(id))expandedErrors.remove(id);render()}
        }
        private val show=disclosure(Icon.Visibility)
        private val hide=disclosure(Icon.VisibilityOff)
        private val error=widgets.text("",secondary=true).apply{
            setPadding(2*inset+glyphSize+inset,0,2*inset,inset);isVisible=false
        }
        val view=LinearLayout(context).apply{orientation=LinearLayout.VERTICAL}
        init{
            viewRow.addView(status,LinearLayout.LayoutParams(glyphSize,glyphSize).apply{marginEnd=inset})
            viewRow.addView(label,LinearLayout.LayoutParams(0,-2,1f))
            listOf(pause,resume,cancel,show,hide).forEach{viewRow.addView(it,actionSize,actionSize)}
            view.addView(viewRow,-1,-2);view.addView(error,-1,-2)
        }
        fun bind(next:FileOperationQueue.Record,expandedError:Boolean){
            if(item==next&&expanded==expandedError)return
            item=next;expanded=expandedError
            label.text=next.label;label.contentDescription="${next.label}, ${next.state.caption}"
            val stateGlyph=when(next.state){
                FileOperationQueue.State.RUNNING->Icon.PlayArrow
                FileOperationQueue.State.QUEUED->Icon.FormatListBulleted
                FileOperationQueue.State.PAUSED->Icon.Pause
                FileOperationQueue.State.FAILED->Icon.Info
                FileOperationQueue.State.COMPLETED->Icon.Check
                FileOperationQueue.State.CANCELLED->Icon.Close
            }
            status.setImageDrawable(MaterialRoundedIconDrawable(stateGlyph,context.resources.displayMetrics.density,
                if(next.state==FileOperationQueue.State.FAILED)palette.error else palette.muted))
            pause.isVisible=next.state==FileOperationQueue.State.QUEUED
            resume.isVisible=next.state==FileOperationQueue.State.PAUSED
            cancel.isVisible=pause.isVisible||resume.isVisible
            show.isVisible=next.state==FileOperationQueue.State.FAILED&&!expanded
            hide.isVisible=next.state==FileOperationQueue.State.FAILED&&expanded
            (pause as NativeToolbarContentAction).setDescription("Pause ${next.label}")
            (resume as NativeToolbarContentAction).setDescription("Resume ${next.label}")
            (cancel as NativeToolbarContentAction).setDescription("Cancel ${next.label}")
            (show as NativeToolbarContentAction).setDescription("Show error for ${next.label}")
            (hide as NativeToolbarContentAction).setDescription("Hide error for ${next.label}")
            error.isVisible=hide.isVisible&&next.error!=null
            error.text=if(error.isVisible)next.error.orEmpty() else ""
        }
    }
    private fun terminate(){if(!closed){closed=true;onDismiss()}}
    override fun close(){if(!closed)host.close()}
}
