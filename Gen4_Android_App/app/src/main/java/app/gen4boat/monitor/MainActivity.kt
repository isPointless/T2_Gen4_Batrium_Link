package app.gen4boat.monitor

import android.Manifest
import android.annotation.SuppressLint
import android.app.Activity
import android.content.pm.PackageManager
import android.os.Build
import android.os.Bundle
import android.view.View
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.webkit.ConsoleMessage
import android.webkit.JavascriptInterface
import android.webkit.WebChromeClient
import android.webkit.WebView
import android.webkit.WebViewClient
import android.webkit.WebResourceRequest
import android.webkit.WebResourceResponse
import android.widget.FrameLayout
import android.content.Intent
import android.content.IntentFilter
import android.os.BatteryManager
import android.util.Log
import java.io.File

/**
 * Full-screen, always-on boat display: a WebView with the page from assets/www and two
 * native objects for it: `Native` (Bluetooth LE, BleBridge) and `Device` (screen).
 */
class MainActivity : Activity() {

    private lateinit var web: WebView
    private lateinit var ble: BleBridge
    private lateinit var updater: Updater
    private lateinit var kiosk: Kiosk
    private lateinit var gps: Gps
    private lateinit var map: MapController
    private var pageLoaded = false

    @SuppressLint("SetJavaScriptEnabled")
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)

        web = WebView(this)
        web.setBackgroundColor(0)                       // transparent: the map (under it) shows through the page's map area
        window.decorView.setBackgroundColor(0xFF0B1218.toInt())
        web.settings.javaScriptEnabled = true
        web.settings.domStorageEnabled = true           // settings in localStorage
        web.settings.allowFileAccess = true
        web.settings.textZoom = 100                     // ignore the system font size: layout is fixed
        web.webChromeClient = object : WebChromeClient() {
            override fun onConsoleMessage(m: ConsoleMessage): Boolean {
                Log.i("Gen4Web", "${m.message()} (${m.sourceId().substringAfterLast('/')}:${m.lineNumber()})")
                return true
            }
        }
        // https://gen4.files/<name>: a file of the updates folder, for the page (the waterway
        // network for routing); nothing else is served
        web.webViewClient = object : WebViewClient() {
            override fun shouldInterceptRequest(v: WebView, req: WebResourceRequest): WebResourceResponse? {
                val u = req.url
                if (u.host != "gen4.files") return null
                val name = u.lastPathSegment ?: return null
                if (name.contains('/') || name.startsWith(".")) return null
                val f = File(updater.folder(), name)
                if (!f.isFile) return WebResourceResponse("text/plain", null, 404, "not found", mapOf("Access-Control-Allow-Origin" to "*"), null)
                return WebResourceResponse("application/octet-stream", null, 200, "OK",
                    mapOf("Access-Control-Allow-Origin" to "*"), f.inputStream())
            }
        }
        ble = BleBridge(this) { code -> web.evaluateJavascript(code, null) }
        web.addJavascriptInterface(ble, "Native")
        web.addJavascriptInterface(DeviceApi(), "Device")
        updater = Updater(this) { code -> web.evaluateJavascript(code, null) }
        web.addJavascriptInterface(updater, "Updater")
        val root = FrameLayout(this)
        root.addView(web, FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT))
        map = MapController(this, root, web, File(updater.folder())) { code -> web.evaluateJavascript(code, null) }
        web.addJavascriptInterface(map, "BoatMap")      // not "Map": that would hide JavaScript's Map
        gps = Gps(this, { code -> web.evaluateJavascript(code, null) }) { lat, lon, speed, course -> map.onFix(lat, lon, speed, course) }
        web.addJavascriptInterface(gps, "Gps")
        kiosk = Kiosk(this)
        setContentView(root)
        immersive()

        if (missingPermissions().isEmpty()) loadPage()
        else requestPermissions(missingPermissions(), 1)
    }

    private fun neededPermissions(): Array<String> =
        if (Build.VERSION.SDK_INT >= 31)
            arrayOf(Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT)
        else arrayOf(Manifest.permission.ACCESS_FINE_LOCATION)

    private fun missingPermissions() =
        neededPermissions().filter { checkSelfPermission(it) != PackageManager.PERMISSION_GRANTED }.toTypedArray()

    override fun onRequestPermissionsResult(code: Int, perms: Array<out String>, results: IntArray) {
        super.onRequestPermissionsResult(code, perms, results)
        if (code == 2) { gps.permissionAnswered(); return }
        loadPage()                                      // the page shows it if Bluetooth isn't allowed
    }

    private fun loadPage() {
        if (pageLoaded) return
        pageLoaded = true
        web.loadUrl("file:///android_asset/www/index.html")
    }

    private fun immersive() {
        if (Build.VERSION.SDK_INT >= 30) {
            window.setDecorFitsSystemWindows(false)
            window.insetsController?.let {
                it.hide(WindowInsets.Type.systemBars())
                it.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            }
        } else {
            @Suppress("DEPRECATION")
            window.decorView.systemUiVisibility = (View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                or View.SYSTEM_UI_FLAG_FULLSCREEN or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                or View.SYSTEM_UI_FLAG_LAYOUT_STABLE or View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                or View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN)
        }
    }

    override fun onResume() {
        super.onResume()
        kiosk.apply()
        map.onResume()
    }

    override fun onPause() { map.onPause(); super.onPause() }
    override fun onStart() { super.onStart(); map.onStart() }
    override fun onStop() { map.onStop(); super.onStop() }
    @Deprecated("old API") override fun onLowMemory() { super.onLowMemory(); map.onLowMemory() }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) immersive()
    }

    @Deprecated("Back is handled by the page")
    override fun onBackPressed() {
        // The page goes back to the boat screen; on the boat screen nothing happens
        // (a display shouldn't close itself by a stray swipe).
        web.evaluateJavascript("window.App && window.App.back()", null)
    }

    override fun onDestroy() {
        ble.shutdown()
        gps.shutdown()
        map.onDestroy()
        updater.shutdown()
        web.destroy()
        super.onDestroy()
    }

    /** Screen functions for the page. */
    inner class DeviceApi {
        /** 0.05..1, or < 0 for the system setting. */
        @JavascriptInterface
        fun setBrightness(v: Float) = runOnUiThread {
            val lp = window.attributes
            lp.screenBrightness = if (v < 0) WindowManager.LayoutParams.BRIGHTNESS_OVERRIDE_NONE else v.coerceIn(0.05f, 1f)
            window.attributes = lp
        }

        @JavascriptInterface
        fun bluetoothAllowed(): Boolean = missingPermissions().isEmpty()

        @JavascriptInterface
        fun askBluetooth() = runOnUiThread { requestPermissions(missingPermissions(), 1) }

        /** the tablet's own battery: {"level": 0..100, "charging": bool} */
        @JavascriptInterface
        fun battery(): String {
            val i = registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
            val level = i?.getIntExtra(BatteryManager.EXTRA_LEVEL, -1) ?: -1
            val scale = i?.getIntExtra(BatteryManager.EXTRA_SCALE, 100) ?: 100
            val st = i?.getIntExtra(BatteryManager.EXTRA_STATUS, -1) ?: -1
            val charging = st == BatteryManager.BATTERY_STATUS_CHARGING || st == BatteryManager.BATTERY_STATUS_FULL
            return org.json.JSONObject().put("level", if (level < 0) -1 else level * 100 / scale).put("charging", charging).toString()
        }

        @JavascriptInterface
        fun appVersion(): String = packageManager.getPackageInfo(packageName, 0).versionName ?: "?"

        // ---- kiosk (see Kiosk.kt). Leaving it, and changing the PIN, need the PIN.
        @JavascriptInterface
        fun kioskState(): String = kiosk.state()

        @JavascriptInterface
        fun setKiosk(on: Boolean, pin: String): Boolean {
            if (!on && pin != kiosk.pin) return false
            runOnUiThread { kiosk.switchTo(on) }
            return true
        }

        @JavascriptInterface
        fun setKioskPin(old: String, new: String): Boolean {
            if (old != kiosk.pin || !Regex("[0-9]{4,8}").matches(new)) return false
            kiosk.pin = new
            return true
        }

        @JavascriptInterface
        fun releaseOwner(pin: String): Boolean {
            if (pin != kiosk.pin) return false
            runOnUiThread { kiosk.releaseOwner() }
            return true
        }

        /** Android's settings (only outside the kiosk). */
        @JavascriptInterface
        fun openAndroidSettings() = runOnUiThread {
            if (!kiosk.locked) startActivity(android.content.Intent(android.provider.Settings.ACTION_SETTINGS))
        }
    }
}
