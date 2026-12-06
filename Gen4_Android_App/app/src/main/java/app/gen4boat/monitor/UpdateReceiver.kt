package app.gen4boat.monitor

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent

/** After the app updated itself: start it again (as home app / device owner Android allows it). */
class UpdateReceiver : BroadcastReceiver() {
    override fun onReceive(ctx: Context, i: Intent) {
        if (i.action != Intent.ACTION_MY_PACKAGE_REPLACED) return
        try {
            ctx.startActivity(Intent(ctx, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
        } catch (_: Exception) {}
    }
}
