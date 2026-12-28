package dev.myfm

import android.graphics.Color
import android.view.View
import androidx.core.view.ViewCompat

/** A separate, accessible touch target; the remaining row keeps its existing open action. */
internal fun bindSelectionIcon(target: View, marker: View, row: View, name: String?,
                               selected: Boolean, selectionBackground: Int, longPress: (() -> Boolean)? = null, toggle: () -> Unit) {
    val selectable = name != null
    val checked = selectable && selected
    row.isSelected = checked
    row.setBackgroundColor(if (checked) selectionBackground else Color.TRANSPARENT)
    target.isSelected = checked
    marker.visibility = if (checked) View.VISIBLE else View.GONE
    target.contentDescription = name?.let { if (checked) "Deselect $it" else "Select $it" }
    ViewCompat.setStateDescription(target,if (selectable) if (checked) "Selected" else "Not selected" else null)
    target.importantForAccessibility = if (selectable) View.IMPORTANT_FOR_ACCESSIBILITY_YES else View.IMPORTANT_FOR_ACCESSIBILITY_NO
    target.setOnClickListener(if (selectable) View.OnClickListener { toggle() } else null)
    target.isClickable = selectable
    target.setOnLongClickListener(if (selectable && longPress != null) View.OnLongClickListener { longPress() } else null)
    target.isLongClickable = selectable && longPress != null
    target.isFocusable = selectable
}
