package app.gen4boat.monitor

import android.app.Activity
import android.app.ActivityManager
import android.app.admin.DevicePolicyManager
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.os.BatteryManager
import android.os.Build
import android.os.UserManager
import android.provider.Settings
import org.json.JSONObject

/**
 * Kiosk: the app as the only thing on the tablet.
 *
 * Device owner (see AdminReceiver): lock task without prompts, this app is the home
 * app, no status bar, no lock screen, screen on while charging, no safe-mode boot.
 * Not device owner: Android's screen pinning (it asks the first time; leaving it needs
 * Back + Overview held) — weaker, but needs no set-up.
 *
 * Leaving the kiosk is done from the app's settings, behind a PIN (stored here).
 */
class Kiosk(private val act: Activity) {
    private val dpm = act.getSystemService(Context.DEVICE_POLICY_SERVICE) as DevicePolicyManager
    private val am = act.getSystemService(Context.ACTIVITY_SERVICE) as ActivityManager
    private val admin: ComponentName = AdminReceiver.component(act)
    private val prefs = act.getSharedPreferences("kiosk", Context.MODE_PRIVATE)

    val isOwner: Boolean get() = dpm.isDeviceOwnerApp(act.packageName)
    var enabled: Boolean
        get() = prefs.getBoolean("enabled", true)
        set(v) { prefs.edit().putBoolean("enabled", v).apply() }
    var pin: String
        get() = prefs.getString("pin", "0000") ?: "0000"
        set(v) { prefs.edit().putString("pin", v).apply() }

    val locked: Boolean
        get() = am.lockTaskModeState != ActivityManager.LOCK_TASK_MODE_NONE

    /** At start and on every resume. */
    fun apply() {
        if (isOwner) ownerPolicies(enabled)
        if (enabled && !locked) {
            try { act.startLockTask() } catch (_: Exception) {}
        } else if (!enabled && locked) {
            try { act.stopLockTask() } catch (_: Exception) {}
        }
    }

    private fun ownerPolicies(on: Boolean) {
        try {
            dpm.setLockTaskPackages(admin, if (on) arrayOf(act.packageName) else arrayOf())
            if (Build.VERSION.SDK_INT >= 28) {
                // keep the power menu (switching off / restarting the tablet), nothing else
                dpm.setLockTaskFeatures(admin, if (on) DevicePolicyManager.LOCK_TASK_FEATURE_GLOBAL_ACTIONS else 0)
            }
            if (on) {
                val home = IntentFilter(Intent.ACTION_MAIN).apply {
                    addCategory(Intent.CATEGORY_HOME); addCategory(Intent.CATEGORY_DEFAULT)
                }
                dpm.addPersistentPreferredActivity(admin, home, ComponentName(act, MainActivity::class.java))
                dpm.addUserRestriction(admin, UserManager.DISALLOW_SAFE_BOOT)
            } else {
                dpm.clearPackagePersistentPreferredActivities(admin, act.packageName)
                dpm.clearUserRestriction(admin, UserManager.DISALLOW_SAFE_BOOT)
            }
            dpm.setKeyguardDisabled(admin, on)
            dpm.setStatusBarDisabled(admin, on)
            val plugged = BatteryManager.BATTERY_PLUGGED_AC or BatteryManager.BATTERY_PLUGGED_USB or
                BatteryManager.BATTERY_PLUGGED_WIRELESS
            dpm.setGlobalSetting(admin, Settings.Global.STAY_ON_WHILE_PLUGGED_IN, if (on) plugged.toString() else "0")
        } catch (_: SecurityException) {}
    }

    fun switchTo(on: Boolean) {
        enabled = on
        apply()
    }

    /** Give up device ownership (needed before uninstalling the app). */
    fun releaseOwner(): Boolean {
        if (!isOwner) return false
        ownerPolicies(false)
        try { act.stopLockTask() } catch (_: Exception) {}
        enabled = false
        @Suppress("DEPRECATION")
        dpm.clearDeviceOwnerApp(act.packageName)
        return true
    }

    fun state(): String = JSONObject()
        .put("owner", isOwner).put("enabled", enabled).put("locked", locked)
        .put("hasPin", pin != "0000").toString()
}
