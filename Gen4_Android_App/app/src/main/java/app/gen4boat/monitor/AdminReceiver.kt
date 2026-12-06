package app.gen4boat.monitor

import android.app.admin.DeviceAdminReceiver
import android.content.ComponentName
import android.content.Context

/**
 * Device admin component: lets the app be the tablet's device owner, which allows a
 * real kiosk (lock task without the pinning prompt, no status bar, home app) and
 * installing updates without Android's own confirmation. Set once, over USB:
 *
 *   adb shell dpm set-device-owner app.gen4boat.monitor/.AdminReceiver
 *
 * (only possible while the tablet has no accounts). Undone in the app's settings
 * (Kiosk -> Release device owner), or by a factory reset.
 */
class AdminReceiver : DeviceAdminReceiver() {
    companion object {
        fun component(ctx: Context) = ComponentName(ctx, AdminReceiver::class.java)
    }
}
