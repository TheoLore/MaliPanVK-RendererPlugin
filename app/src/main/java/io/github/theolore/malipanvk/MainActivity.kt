package io.github.theolore.malipanvk

import android.app.Activity
import android.os.Build
import android.os.Bundle
import android.widget.TextView
import java.io.File

/**
 * Informational screen for the Mali PanVK renderer plugin.
 *
 * The plugin is discovered by CopperLauncher through the metadata in
 * AndroidManifest.xml; this activity only shows the configuration summary and
 * a quick on-device compatibility check.
 */
class MainActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_main)
        populateDeviceCheck()
    }

    private fun populateDeviceCheck() {
        val abiOk = Build.SUPPORTED_ABIS.contains("arm64-v8a")
        val apiOk = Build.VERSION.SDK_INT >= Build.VERSION_CODES.S
        val maliNode = File("/dev/mali0").exists()
        val soc = listOf(Build.SOC_MANUFACTURER, Build.SOC_MODEL)
            .filter { !it.isNullOrBlank() && !it.equals("unknown", ignoreCase = true) }
            .joinToString(" ")
            .ifBlank { Build.HARDWARE ?: "unknown" }

        val facts = buildString {
            append("Android ").append(Build.VERSION.RELEASE)
                .append(" (API ").append(Build.VERSION.SDK_INT).append(")\n")
            append("ABIs · ").append(Build.SUPPORTED_ABIS.joinToString(", ")).append('\n')
            append("SoC · ").append(soc).append('\n')
            append("/dev/mali0 · ").append(if (maliNode) "present" else "not found")
        }

        val status = when {
            !apiOk -> getString(R.string.device_status_api)
            !abiOk -> getString(R.string.device_status_no_abi)
            !maliNode -> getString(R.string.device_status_no_mali)
            else -> getString(R.string.device_status_ok)
        }
        val compatible = apiOk && abiOk && maliNode

        findViewById<TextView>(R.id.device_check_body).text = facts
        findViewById<TextView>(R.id.device_check_status).apply {
            text = status
            setTextColor(getColor(if (compatible) R.color.ok else R.color.warn))
        }
    }
}
