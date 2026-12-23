package io.github.theolore.malipanvk

import android.content.res.Configuration
import android.graphics.Color
import android.os.Build
import android.os.Bundle
import android.view.View
import android.widget.TextView
import android.widget.Toast
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.ViewCompat
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import androidx.core.view.updatePadding
import com.google.android.material.card.MaterialCardView
import com.google.android.material.color.MaterialColors
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import java.io.File

class MainActivity : AppCompatActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        WindowCompat.setDecorFitsSystemWindows(window, false)
        setContentView(R.layout.activity_main)
        applyEdgeToEdge()
        populateDeviceCheck()
        findViewById<View>(R.id.licenses_button).setOnClickListener { showLicensesDialog() }
        findViewById<TextView>(R.id.footer_text).text =
            getString(R.string.footer_text, versionName())
    }

    private fun applyEdgeToEdge() {
        window.statusBarColor = Color.TRANSPARENT
        window.navigationBarColor = Color.TRANSPARENT
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            window.isNavigationBarContrastEnforced = false
        }
        val isNight = (resources.configuration.uiMode and Configuration.UI_MODE_NIGHT_MASK) ==
            Configuration.UI_MODE_NIGHT_YES
        WindowInsetsControllerCompat(window, window.decorView).apply {
            isAppearanceLightStatusBars = !isNight
            isAppearanceLightNavigationBars = !isNight
        }
        val scroll = findViewById<View>(R.id.scroll_view)
        ViewCompat.setOnApplyWindowInsetsListener(scroll) { view, insets ->
            val bars = insets.getInsets(
                WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout()
            )
            view.updatePadding(top = bars.top, bottom = bars.bottom)
            insets
        }
        ViewCompat.requestApplyInsets(scroll)
    }

    private fun populateDeviceCheck() {
        val abiOk = Build.SUPPORTED_ABIS.contains("arm64-v8a")
        val apiOk = Build.VERSION.SDK_INT >= Build.VERSION_CODES.S
        val maliPresent = File("/dev/mali0").exists()
        val compatible = apiOk && abiOk && maliPresent

        val titleRes: Int
        val detail: String
        when {
            !apiOk -> {
                titleRes = R.string.status_api_title
                detail = getString(
                    R.string.status_api_detail,
                    Build.VERSION.RELEASE,
                    Build.VERSION.SDK_INT
                )
            }
            !abiOk -> {
                titleRes = R.string.status_abi_title
                detail = getString(
                    R.string.status_abi_detail,
                    Build.SUPPORTED_ABIS.joinToString(", ")
                )
            }
            !maliPresent -> {
                titleRes = R.string.status_no_mali_title
                detail = getString(R.string.status_no_mali_detail)
            }
            else -> {
                titleRes = R.string.status_ok_title
                val model = listOf(Build.MANUFACTURER, Build.MODEL)
                    .filter { it.isNotBlank() }
                    .joinToString(" ") { it.replaceFirstChar { c -> if (c.isLowerCase()) c.titlecase() else c.toString() } }
                    .ifBlank { Build.DEVICE }
                val soc = listOf(Build.SOC_MANUFACTURER, Build.SOC_MODEL)
                    .filter { it.isNotBlank() && !it.equals("unknown", ignoreCase = true) }
                    .joinToString(" ")
                    .ifBlank { Build.SUPPORTED_ABIS.firstOrNull().orEmpty() }
                detail = getString(
                    R.string.status_ok_detail,
                    model,
                    Build.VERSION.RELEASE,
                    soc
                )
            }
        }

        val card = findViewById<MaterialCardView>(R.id.status_card)
        val titleView = findViewById<TextView>(R.id.status_title)
        val detailView = findViewById<TextView>(R.id.status_detail)
        val containerAttr = if (compatible) {
            com.google.android.material.R.attr.colorPrimaryContainer
        } else {
            com.google.android.material.R.attr.colorErrorContainer
        }
        val onContainerAttr = if (compatible) {
            com.google.android.material.R.attr.colorOnPrimaryContainer
        } else {
            com.google.android.material.R.attr.colorOnErrorContainer
        }
        val foreground = MaterialColors.getColor(card, onContainerAttr)
        card.setCardBackgroundColor(MaterialColors.getColor(card, containerAttr))
        titleView.text = getString(titleRes)
        titleView.setTextColor(foreground)
        detailView.text = detail
        detailView.setTextColor(foreground)
    }

    private fun showLicensesDialog() {
        val files = assets.list("licenses")?.sorted().orEmpty()
        if (files.isEmpty()) {
            Toast.makeText(this, R.string.licenses_missing, Toast.LENGTH_SHORT).show()
            return
        }
        MaterialAlertDialogBuilder(this)
            .setTitle(R.string.licenses_title)
            .setItems(files.toTypedArray()) { _, which -> showLicense(files[which]) }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }

    private fun showLicense(fileName: String) {
        val text = runCatching {
            assets.open("licenses/$fileName").bufferedReader().use { it.readText() }
        }.getOrNull()
        if (text == null) {
            Toast.makeText(
                this,
                getString(R.string.license_open_error, fileName),
                Toast.LENGTH_SHORT
            ).show()
            return
        }
        MaterialAlertDialogBuilder(this)
            .setTitle(fileName)
            .setMessage(text)
            .setPositiveButton(android.R.string.ok, null)
            .show()
    }

    private fun versionName(): String = runCatching {
        packageManager.getPackageInfo(packageName, 0).versionName
    }.getOrNull().orEmpty()
}
