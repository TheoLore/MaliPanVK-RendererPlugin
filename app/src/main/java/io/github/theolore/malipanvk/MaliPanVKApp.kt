package io.github.theolore.malipanvk

import android.app.Application
import com.google.android.material.color.DynamicColors

class MaliPanVKApp : Application() {
    override fun onCreate() {
        super.onCreate()
        DynamicColors.applyToActivitiesIfAvailable(this)
    }
}
