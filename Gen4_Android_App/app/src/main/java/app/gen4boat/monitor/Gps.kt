package app.gen4boat.monitor

import android.Manifest
import android.annotation.SuppressLint
import android.app.Activity
import android.content.pm.PackageManager
import android.location.GnssStatus
import android.location.Location
import android.location.LocationListener
import android.location.LocationManager
import android.os.Bundle
import android.os.Looper
import android.webkit.JavascriptInterface
import org.json.JSONObject

/**
 * The tablet's GPS for the page (`Gps` in JavaScript): speed over ground, position and
 * course, once per second, to window.GPS.onFix(json); the satellites to
 * window.GPS.onSats(used in the fix, visible). Only the GPS receiver itself (no
 * network location: the boat has no data connection to spare).
 *
 *   start()       begin (asks for the location permission the first time)
 *   stop()
 *   allowed()     location permission granted
 *   enabled()     the GPS is switched on in Android's settings
 */
class Gps(private val act: Activity, private val js: (String) -> Unit,
          private val onFix: (Double, Double, Double, Double) -> Unit = { _, _, _, _ -> }) {

    private val lm = act.getSystemService(LocationManager::class.java)
    private var running = false

    private val listener = object : LocationListener {
        override fun onLocationChanged(l: Location) {
            val o = JSONObject()
                .put("lat", l.latitude).put("lon", l.longitude)
                .put("t", l.time)
                .put("speed", if (l.hasSpeed()) l.speed.toDouble() else JSONObject.NULL)          // m/s
                .put("course", if (l.hasBearing()) l.bearing.toDouble() else JSONObject.NULL)     // degrees
                .put("acc", if (l.hasAccuracy()) l.accuracy.toDouble() else JSONObject.NULL)      // m
            js("window.GPS && window.GPS.onFix(${JSONObject.quote(o.toString())})")
            onFix(l.latitude, l.longitude, if (l.hasSpeed()) l.speed.toDouble() else 0.0,
                  if (l.hasBearing()) l.bearing.toDouble() else Double.NaN)
        }
        override fun onProviderEnabled(p: String) = state()
        override fun onProviderDisabled(p: String) = state()
        @Deprecated("old API") override fun onStatusChanged(p: String?, s: Int, b: Bundle?) {}
    }

    private val gnss = object : GnssStatus.Callback() {
        override fun onSatelliteStatusChanged(st: GnssStatus) {
            var used = 0
            for (k in 0 until st.satelliteCount) if (st.usedInFix(k)) used++
            js("window.GPS && window.GPS.onSats && window.GPS.onSats($used, ${st.satelliteCount})")
        }
        override fun onStopped() { js("window.GPS && window.GPS.onSats && window.GPS.onSats(0, 0)") }
    }

    private fun state() = js("window.GPS && window.GPS.onState(${enabled()})")

    @JavascriptInterface
    fun allowed(): Boolean = act.checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION) == PackageManager.PERMISSION_GRANTED

    @JavascriptInterface
    fun enabled(): Boolean = lm?.isProviderEnabled(LocationManager.GPS_PROVIDER) == true

    @SuppressLint("MissingPermission")
    @JavascriptInterface
    fun start() = act.runOnUiThread {
        if (!allowed()) {
            act.requestPermissions(arrayOf(Manifest.permission.ACCESS_FINE_LOCATION, Manifest.permission.ACCESS_COARSE_LOCATION), 2)
            return@runOnUiThread
        }
        if (running || lm == null) return@runOnUiThread
        try {
            lm.requestLocationUpdates(LocationManager.GPS_PROVIDER, 1000L, 0f, listener, Looper.getMainLooper())
            lm.registerGnssStatusCallback(gnss, android.os.Handler(Looper.getMainLooper()))
            running = true
            state()
        } catch (e: Exception) { js("window.GPS && window.GPS.onState(false)") }
    }

    @JavascriptInterface
    fun stop() = act.runOnUiThread {
        if (running) { lm?.removeUpdates(listener); lm?.unregisterGnssStatusCallback(gnss) }
        running = false
    }

    /** after the permission answer: start if it was asked for */
    fun permissionAnswered() { if (allowed()) start() }

    fun shutdown() { stop() }
}
