package dev.myfm

import android.text.InputType
import android.view.View
import android.view.inputmethod.EditorInfo
import android.widget.LinearLayout
import androidx.core.widget.doAfterTextChanged
import smallthingz.ui.components.NativeChoice
import smallthingz.ui.components.NativeLabeledTextField
import smallthingz.ui.components.NativeLabeledTextFieldStyle
import smallthingz.ui.components.NativeSegmentedChoice
import smallthingz.ui.components.NativeTextFieldStyle
import smallthingz.ui.reverb.ReverbApplicationWidgets
import smallthingz.ui.text.NativeTypographyRole
import smallthingz.ui.geometry.Size
import smallthingz.ui.input.NativeAndroidInteropHost
import smallthingz.ui.input.NativeAndroidInteropRequests
import smallthingz.ui.input.phase.NativeAndroidInteropNode
import smallthingz.ui.reverb.ReverbEnvironment
import smallthingz.ui.reverb.ReverbIcon
import smallthingz.ui.reverb.ReverbSheetActions
import smallthingz.ui.reverb.ReverbSheetButton
import smallthingz.ui.reverb.createReverbActionSheet
import kotlin.math.roundToInt

/** One creation owner: type selection and name stay in the same shared native sheet. */
internal class CreateObjectSheet(anchor: View, environment: ReverbEnvironment, directory: Boolean,
    private val onDismiss: () -> Unit, private val onCreate: (String,Boolean) -> Unit) : AutoCloseable {
    private val context=anchor.context
    private val palette=environment.palette.pageControls
    private var isDirectory=directory
    private var closed=false
    private var accepted=false
    val dialog=createReverbActionSheet(anchor,environment.theme,"New",onDismiss)
    private val options=listOf(NativeChoice("folder","Folder"),NativeChoice("file","File"))
    val choices=NativeSegmentedChoice(context,palette,environment.appearance.settingsSelectors.segmented.choiceStyle,
        activateOnFocusNavigation=false,maxColumns=2,singleRow=true)
    private val fieldRecipe=environment.appearance.outlinedField
    private val widgets=ReverbApplicationWidgets(context,environment.theme)
    val field=NativeLabeledTextField(context,palette,"Name",NativeLabeledTextFieldStyle(
        errorColor=environment.palette.error,
        editorStyle=NativeTextFieldStyle(radiusDp=fieldRecipe.cornerRadiusDp,minHeightDp=fieldRecipe.minimumFieldHeightDp,
            horizontalPaddingDp=fieldRecipe.paddingDp,verticalPaddingDp=fieldRecipe.paddingDp,
            textStyle=widgets.nativeTextStyle(NativeTypographyRole.BODY_LARGE)),
        outlineWidthDp=fieldRecipe.strokeDp,focusedOutlineWidthDp=fieldRecipe.focusedStrokeDp,
        supportingTopPaddingDp=fieldRecipe.supportingPaddingDp))
    private val body=object : LinearLayout(context),NativeAndroidInteropHost {
        override val nativeInteropRequests=NativeAndroidInteropRequests()
        override fun requestDisallowInterceptTouchEvent(disallowIntercept:Boolean) {
            nativeInteropRequests.request(disallowIntercept)
            super.requestDisallowInterceptTouchEvent(disallowIntercept)
        }
    }.apply {
        orientation=LinearLayout.VERTICAL
        addView(choices,LinearLayout.LayoutParams(-1,-2))
        addView(field,LinearLayout.LayoutParams(-1,-2).apply {
            topMargin=(environment.appearance.modals.sheet.bodyGapDp*environment.textDensity.density).roundToInt()
        })
    }
    private val interop=NativeAndroidInteropNode(body,body.nativeInteropRequests)
    val cancel=ReverbSheetButton(context,dialog.contentContext,environment.theme,false,"Cancel",onDismiss,leadingIcon=ReverbIcon.Close)
    val confirm=ReverbSheetButton(context,dialog.contentContext,environment.theme,true,"Create",::submit,leadingIcon=ReverbIcon.Edit)
    private val actions=ReverbSheetActions(context,dialog.contentContext,environment.theme,listOf(cancel,confirm))

    init {
        choices.bind(options,if(isDirectory)"folder" else "file")
        choices.onSelectionRequest={ key ->
            if(closed||accepted||!dialog.contentContext.canAcceptAction()||options.none{it.id==key}) false
            else {
                isDirectory=key=="folder"
                choices.bind(options,key)
                true
            }
        }
        field.editor.apply {
            setSingleLine(true)
            inputType=InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
            imeOptions=EditorInfo.IME_ACTION_DONE
            setOnEditorActionListener { _, action, _ -> if(action==EditorInfo.IME_ACTION_DONE){submit();true}else false }
            doAfterTextChanged { confirm.bind("Create",!closed&&!accepted&&!it.isNullOrBlank(),::submit) }
        }
        confirm.bind("Create",false,::submit)
        dialog.setContent(body,actions,listOf(actions.hitLayout,dialog.contentContext.hit(body,listOf(interop),
            minimumTouchTarget=Size.Zero)),scrollable=true)
    }

    fun show()=dialog.show()

    private fun submit() {
        if(closed||accepted||!dialog.contentContext.canAcceptAction())return
        val name=field.editor.text.toString()
        if(name.isBlank())return
        accepted=true
        onCreate(name,isDirectory)
    }

    override fun close() {
        if(closed)return
        closed=true
        dialog.dismiss()
        actions.close()
        choices.close()
        interop.close()
    }
}
