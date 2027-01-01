package dev.myfm

import android.content.Context
import android.content.pm.PackageManager
import android.graphics.drawable.Drawable
import android.view.View
import android.widget.ImageView
import app.smallthingz.mcp.provider.McpApproval
import java.security.MessageDigest
import smallthingz.ui.components.NativeMenuIcons
import smallthingz.ui.icons.MaterialRoundedIcon

/** Presentation only. Never changes the recorded installation key used for revocation. */
internal data class ApprovedAppPresentation(val approval: McpApproval, val label: String, val icon: ApprovedAppMenuIcon)
internal sealed interface ApprovedAppMenuIcon {
    data class Installed(val drawable: Drawable) : ApprovedAppMenuIcon
    data class Glyph(val icon: MaterialRoundedIcon) : ApprovedAppMenuIcon
}

internal fun approvedAppPresentation(context: Context, approval: McpApproval): ApprovedAppPresentation {
    val fallback = ApprovedAppPresentation(approval, approval.packageName, ApprovedAppMenuIcon.Glyph(MaterialRoundedIcon.Info))
    val pm = context.packageManager
    return runCatching {
        @Suppress("DEPRECATION")
        val info = pm.getPackageInfo(approval.packageName, PackageManager.GET_SIGNING_CERTIFICATES)
        val installed = info.applicationInfo ?: return fallback
        val signers = info.signingInfo?.apkContentsSigners?.map { signature ->
            MessageDigest.getInstance("SHA-256").digest(signature.toByteArray()).joinToString("") { "%02x".format(it) }
        }?.sorted() ?: return fallback
        // A recorded approval from an older/replaced installation must not display another
        // application's label or icon merely because the package string is now reused.
        if (info.packageName != approval.packageName || installed.uid != approval.uid ||
            info.firstInstallTime != approval.firstInstallTime || signers != approval.signerSha256.sorted()) return fallback
        val label = installed.loadLabel(pm).toString().trim().ifBlank { approval.packageName }
        val title = if (label == approval.packageName) label else "$label (${approval.packageName})"
        ApprovedAppPresentation(approval,title,ApprovedAppMenuIcon.Installed(pm.getApplicationIcon(installed)))
    }.getOrDefault(fallback)
}

/** Use shared native popup rows; installed icon colors remain untouched. */
internal object ApprovedAppMenuIcons : NativeMenuIcons<ApprovedAppMenuIcon> {
    override val check = ApprovedAppMenuIcon.Glyph(MaterialRoundedIcon.Check)
    override fun create(context: Context, icon: ApprovedAppMenuIcon, color: Int): View =
        ImageView(context).also { bind(it,icon,color) }
    override fun bind(view: View, icon: ApprovedAppMenuIcon, color: Int) {
        val image = view as ImageView
        image.imageTintList = null
        when (icon) {
            is ApprovedAppMenuIcon.Installed -> image.setImageDrawable(
                icon.drawable.constantState?.newDrawable(image.resources)?.mutate() ?: icon.drawable)
            is ApprovedAppMenuIcon.Glyph -> MenuIcons.bind(image,icon.icon,color)
        }
    }
}
