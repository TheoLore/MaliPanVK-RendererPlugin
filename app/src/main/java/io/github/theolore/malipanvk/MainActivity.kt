package io.github.theolore.malipanvk

import android.content.ClipData
import android.content.ClipboardManager
import android.content.res.ColorStateList
import android.content.res.Configuration
import android.graphics.Color
import android.os.Build
import android.os.Bundle
import android.view.View
import android.view.ViewGroup
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.TextView
import androidx.appcompat.app.AppCompatActivity
import androidx.coordinatorlayout.widget.CoordinatorLayout
import androidx.core.view.ViewCompat
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import androidx.core.view.updateLayoutParams
import com.google.android.material.button.MaterialButton
import com.google.android.material.card.MaterialCardView
import com.google.android.material.chip.Chip
import com.google.android.material.chip.ChipGroup
import com.google.android.material.color.MaterialColors
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import com.google.android.material.snackbar.Snackbar
import java.io.File

class MainActivity : AppCompatActivity() {
    private var bottomInset = 0

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        WindowCompat.setDecorFitsSystemWindows(window, false)
        setContentView(R.layout.activity_main)
        applyEdgeToEdge()
        populateSetupSteps()
        populateGpuChips()
        populateRendererFacts()
        populateDeviceCheck()
        setupActions()
        populateFooter()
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
        val root = findViewById<View>(R.id.root)
        val appBar = findViewById<View>(R.id.app_bar)
        val scroll = findViewById<View>(R.id.scroll_view)
        ViewCompat.setOnApplyWindowInsetsListener(root) { _, insets ->
            val bars = insets.getInsets(
                WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout()
            )
            bottomInset = bars.bottom
            appBar.updateLayoutParams<ViewGroup.MarginLayoutParams> { topMargin = bars.top }
            scroll.setPadding(
                scroll.paddingLeft,
                scroll.paddingTop,
                scroll.paddingRight,
                bars.bottom + dp(32)
            )
            insets
        }
        ViewCompat.requestApplyInsets(root)
    }

    private fun populateDeviceCheck() {
        val abiOk = Build.SUPPORTED_ABIS.contains("arm64-v8a")
        val apiOk = Build.VERSION.SDK_INT >= Build.VERSION_CODES.S
        val maliNode = File("/dev/mali0").exists()
        val compatible = apiOk && abiOk && maliNode
        val soc = listOf(Build.SOC_MANUFACTURER, Build.SOC_MODEL)
            .filter { !it.isNullOrBlank() && !it.equals("unknown", ignoreCase = true) }
            .joinToString(" ")
            .ifBlank { Build.HARDWARE ?: "unknown" }
        val device = listOf(Build.MANUFACTURER, Build.MODEL)
            .filter { !it.isNullOrBlank() }
            .joinToString(" ")
            .replaceFirstChar { if (it.isLowerCase()) it.titlecase() else it.toString() }
            .ifBlank { "unknown" }
        val facts = listOf(
            getString(R.string.fact_device_label) to device,
            getString(R.string.fact_android_label) to
                "${Build.VERSION.RELEASE} (API ${Build.VERSION.SDK_INT})",
            getString(R.string.fact_abi_label) to Build.SUPPORTED_ABIS.joinToString(", "),
            getString(R.string.fact_soc_label) to soc,
            getString(R.string.fact_mali_label) to
                getString(if (maliNode) R.string.fact_mali_present else R.string.fact_mali_missing)
        )
        bindFactRows(R.id.device_facts_container, facts)

        val statusText = getString(
            when {
                !apiOk -> R.string.device_status_api
                !abiOk -> R.string.device_status_no_abi
                !maliNode -> R.string.device_status_no_mali
                else -> R.string.device_status_ok
            }
        )
        val containerAttr = if (compatible) {
            com.google.android.material.R.attr.colorTertiaryContainer
        } else {
            com.google.android.material.R.attr.colorErrorContainer
        }
        val onContainerAttr = if (compatible) {
            com.google.android.material.R.attr.colorOnTertiaryContainer
        } else {
            com.google.android.material.R.attr.colorOnErrorContainer
        }
        val statusCard = findViewById<MaterialCardView>(R.id.device_status_card)
        val statusIcon = findViewById<ImageView>(R.id.device_status_icon)
        val statusTextView = findViewById<TextView>(R.id.device_status_text)
        val foreground = MaterialColors.getColor(statusCard, onContainerAttr)
        statusCard.setCardBackgroundColor(MaterialColors.getColor(statusCard, containerAttr))
        statusIcon.setImageResource(
            if (compatible) R.drawable.ic_check_circle else R.drawable.ic_warning
        )
        statusIcon.imageTintList = ColorStateList.valueOf(foreground)
        statusTextView.text = statusText
        statusTextView.setTextColor(foreground)
    }

    private fun populateRendererFacts() {
        bindFactRows(
            R.id.renderer_facts_container,
            listOf(
                getString(R.string.fact_renderer_id_label) to getString(R.string.fact_renderer_id_value),
                getString(R.string.fact_loader_label) to getString(R.string.fact_loader_value),
                getString(R.string.fact_icd_label) to getString(R.string.fact_icd_value),
                getString(R.string.fact_atomics_label) to getString(R.string.fact_atomics_value),
                getString(R.string.fact_egl_label) to getString(R.string.fact_egl_value),
                getString(R.string.fact_gl_label) to getString(R.string.fact_gl_value),
                getString(R.string.fact_type_label) to getString(R.string.fact_type_value),
                getString(R.string.fact_requirements_label) to getString(R.string.fact_requirements_value)
            )
        )
        val sha = getString(R.string.driver_sha256)
        findViewById<TextView>(R.id.driver_sha_text).text = getString(
            R.string.driver_sha_block_format,
            sha.chunked(32).joinToString("\n")
        )
    }

    private fun bindFactRows(containerId: Int, facts: List<Pair<String, String>>) {
        val container = findViewById<LinearLayout>(containerId)
        container.removeAllViews()
        facts.forEach { (label, value) ->
            val row = layoutInflater.inflate(R.layout.item_fact_row, container, false)
            row.findViewById<TextView>(R.id.fact_label).text = label
            row.findViewById<TextView>(R.id.fact_value).text = value
            container.addView(row)
        }
    }

    private fun populateSetupSteps() {
        val container = findViewById<LinearLayout>(R.id.setup_steps_container)
        container.removeAllViews()
        resources.getStringArray(R.array.setup_steps).forEachIndexed { index, step ->
            val row = layoutInflater.inflate(R.layout.item_setup_step, container, false)
            row.findViewById<TextView>(R.id.step_number).text = (index + 1).toString()
            row.findViewById<TextView>(R.id.step_text).text = step
            container.addView(row)
        }
    }

    private fun populateGpuChips() {
        bindGpuChips(R.id.gpu_bifrost_chips, R.array.gpu_bifrost)
        bindGpuChips(R.id.gpu_valhall_chips, R.array.gpu_valhall)
        bindGpuChips(R.id.gpu_csg_chips, R.array.gpu_csg)
    }

    private fun bindGpuChips(groupId: Int, arrayId: Int) {
        val group = findViewById<ChipGroup>(groupId)
        group.removeAllViews()
        resources.getStringArray(arrayId).forEach { name ->
            val chip = layoutInflater.inflate(R.layout.item_gpu_chip, group, false) as Chip
            chip.text = name
            group.addView(chip)
        }
    }

    private fun setupActions() {
        findViewById<MaterialButton>(R.id.refresh_button).setOnClickListener {
            populateDeviceCheck()
            showSnackbar(getString(R.string.snack_check_refreshed))
        }
        findViewById<MaterialButton>(R.id.copy_sha_button).setOnClickListener {
            copyToClipboard(
                getString(R.string.clip_sha_label),
                getString(R.string.driver_sha256)
            )
            showSnackbar(getString(R.string.snack_sha_copied))
        }
        findViewById<MaterialButton>(R.id.copy_env_button).setOnClickListener {
            copyToClipboard(
                getString(R.string.clip_env_label),
                getString(R.string.tuning_env_block)
            )
            showSnackbar(getString(R.string.snack_env_copied))
        }
        findViewById<MaterialButton>(R.id.licenses_button).setOnClickListener {
            showLicensesDialog()
        }
    }

    private fun copyToClipboard(label: String, text: String) {
        val clipboard = getSystemService(ClipboardManager::class.java) ?: return
        clipboard.setPrimaryClip(ClipData.newPlainText(label, text))
    }

    private fun showSnackbar(message: String) {
        val snackbar = Snackbar.make(findViewById(R.id.root), message, Snackbar.LENGTH_SHORT)
        val view = snackbar.view
        (view.layoutParams as? CoordinatorLayout.LayoutParams)?.let { params ->
            params.bottomMargin = bottomInset + dp(16)
            view.layoutParams = params
        }
        snackbar.show()
    }

    private fun showLicensesDialog() {
        val files = assets.list("licenses")?.sorted().orEmpty()
        if (files.isEmpty()) {
            showSnackbar(getString(R.string.snack_licenses_missing))
            return
        }
        MaterialAlertDialogBuilder(this)
            .setTitle(R.string.licenses_dialog_title)
            .setItems(files.toTypedArray()) { _, which -> showLicense(files[which]) }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }

    private fun showLicense(fileName: String) {
        val text = runCatching {
            assets.open("licenses/$fileName").bufferedReader().use { it.readText() }
        }.getOrNull()
        if (text == null) {
            showSnackbar(getString(R.string.snack_license_error, fileName))
            return
        }
        MaterialAlertDialogBuilder(this)
            .setTitle(fileName)
            .setMessage(text)
            .setPositiveButton(android.R.string.ok, null)
            .show()
    }

    private fun populateFooter() {
        val version = runCatching {
            packageManager.getPackageInfo(packageName, 0).versionName
        }.getOrNull().orEmpty()
        findViewById<TextView>(R.id.footer_text).text =
            getString(R.string.footer_text, version)
    }

    private fun dp(value: Int): Int = (value * resources.displayMetrics.density).toInt()
}
