package app.gen4boat.monitor

import android.app.Activity
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageInstaller
import android.net.Uri
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.provider.Settings
import android.util.Base64
import android.webkit.JavascriptInterface
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.RandomAccessFile
import java.net.HttpURLConnection
import java.net.URL
import kotlin.concurrent.thread

/**
 * Updates from the project's GitHub releases, for the page (`Updater` in JavaScript):
 *
 *   releases()                 list the releases (GitHub API)  -> UPD.onReleases(json | null, error)
 *   download(url, name)        into the updates folder         -> UPD.onProgress(name, done, total), UPD.onDownloaded(name, ok, error)
 *   files()                    what is in the updates folder (JSON)
 *   remove(name)
 *   readChunk(name, off, len)  part of a file, base64 (firmware for the T2 link, sent over BLE by the page)
 *   installApk(name)           install an app update            -> UPD.onInstall(state, text)
 *
 * The updates folder is the app's external files folder (Android/data/<package>/files/updates):
 * downloads stay there for use without internet, and files can be put there over USB too.
 * Nothing is installed or flashed without the page asking, after the user agreed.
 */
class Updater(private val act: Activity, private val js: (String) -> Unit) {

    companion object {
        const val REPO = "isPointless/T2_Gen4_Batrium_Link"
        const val ACTION_INSTALLED = "app.gen4boat.monitor.INSTALLED"
    }

    private val main = Handler(Looper.getMainLooper())
    private val dir: File = File(act.getExternalFilesDir(null) ?: act.filesDir, "updates").apply { mkdirs() }

    private fun call(fn: String, vararg args: String) {
        main.post { js("window.UPD && window.UPD.$fn(${args.joinToString(",")})") }
    }

    private fun q(s: String?) = if (s == null) "null" else JSONObject.quote(s)

    private fun safe(name: String): File? {
        if (name.isEmpty() || name.contains('/') || name.startsWith(".")) return null
        return File(dir, name)
    }

    @JavascriptInterface
    fun repo(): String = REPO

    @JavascriptInterface
    fun releases() {
        thread {
            try {
                val c = URL("https://api.github.com/repos/$REPO/releases?per_page=20").openConnection() as HttpURLConnection
                c.setRequestProperty("Accept", "application/vnd.github+json")
                c.setRequestProperty("User-Agent", "Gen4BoatMonitor")
                c.connectTimeout = 10000
                c.readTimeout = 15000
                val code = c.responseCode
                if (code != 200) { call("onReleases", "null", q("GitHub answered $code")); return@thread }
                val text = c.inputStream.bufferedReader().readText()
                call("onReleases", q(text), "null")
            } catch (e: Exception) {
                call("onReleases", "null", q(e.message ?: "no connection"))
            }
        }
    }

    /** on a metered network (the boat's 4G router, a phone hotspot): no map downloads */
    @JavascriptInterface
    fun metered(): Boolean {
        val cm = act.getSystemService(android.net.ConnectivityManager::class.java) ?: return true
        return cm.isActiveNetworkMetered
    }

    @JavascriptInterface
    fun download(url: String, name: String) {
        val f = safe(name) ?: return call("onDownloaded", q(name), "false", q("bad file name"))
        if (name.endsWith(".pmtiles") && metered()) return call("onDownloaded", q(name), "false",
            q("this connection is metered (mobile data): maps are only downloaded over Wi-Fi"))
        if (!url.startsWith("https://")) return call("onDownloaded", q(name), "false", q("not https"))
        thread {
            val tmp = File(dir, ".$name.part")
            try {
                var u = URL(url)
                var c: HttpURLConnection
                var hops = 0
                while (true) {                       // GitHub sends assets through a redirect
                    c = u.openConnection() as HttpURLConnection
                    c.instanceFollowRedirects = false
                    c.setRequestProperty("User-Agent", "Gen4BoatMonitor")
                    c.setRequestProperty("Accept", "application/octet-stream")
                    c.connectTimeout = 10000
                    c.readTimeout = 30000
                    val code = c.responseCode
                    if (code in 300..399 && hops++ < 5) { u = URL(u, c.getHeaderField("Location")); continue }
                    if (code != 200) throw Exception("server answered $code")
                    break
                }
                val total = c.contentLengthLong
                var done = 0L
                var last = 0L
                c.inputStream.use { inp ->
                    tmp.outputStream().use { out ->
                        val buf = ByteArray(32768)
                        while (true) {
                            val n = inp.read(buf)
                            if (n < 0) break
                            out.write(buf, 0, n)
                            done += n
                            if (done - last > 65536) { last = done; call("onProgress", q(name), "$done", "$total") }
                        }
                    }
                }
                if (total > 0 && done != total) throw Exception("incomplete ($done of $total bytes)")
                f.delete()
                if (!tmp.renameTo(f)) throw Exception("can't store the file")
                call("onDownloaded", q(name), "true", "null")
            } catch (e: Exception) {
                tmp.delete()
                call("onDownloaded", q(name), "false", q(e.message ?: "download failed"))
            }
        }
    }

    @JavascriptInterface
    fun files(): String {
        val a = JSONArray()
        dir.listFiles()?.filter { it.isFile && !it.name.startsWith(".") }?.sortedBy { it.name }?.forEach {
            a.put(JSONObject().put("name", it.name).put("size", it.length()).put("time", it.lastModified()))
        }
        return a.toString()
    }

    @JavascriptInterface
    fun remove(name: String): Boolean = safe(name)?.delete() ?: false

    @JavascriptInterface
    fun readChunk(name: String, off: Long, len: Int): String {
        val f = safe(name) ?: return ""
        RandomAccessFile(f, "r").use { r ->
            if (off >= r.length()) return ""
            val n = minOf(len.toLong(), r.length() - off).toInt()
            val b = ByteArray(n)
            r.seek(off)
            r.readFully(b)
            return Base64.encodeToString(b, Base64.NO_WRAP)
        }
    }

    @JavascriptInterface
    fun folder(): String = dir.absolutePath

    // ------------------------------------------------------------- app update

    private val installReceiver = object : BroadcastReceiver() {
        override fun onReceive(ctx: Context, i: Intent) {
            when (val st = i.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE)) {
                PackageInstaller.STATUS_PENDING_USER_ACTION -> {
                    @Suppress("DEPRECATION")
                    val confirm = if (Build.VERSION.SDK_INT >= 33)
                        i.getParcelableExtra(Intent.EXTRA_INTENT, Intent::class.java)
                    else i.getParcelableExtra(Intent.EXTRA_INTENT)
                    if (confirm != null) {
                        confirm.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                        act.startActivity(confirm)
                    }
                    call("onInstall", q("confirm"), q("Android asks to confirm the update"))
                }
                PackageInstaller.STATUS_SUCCESS -> call("onInstall", q("done"), "null")
                else -> call("onInstall", q("failed"),
                    q(i.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE) ?: "install failed ($st)"))
            }
        }
    }
    private var registered = false

    @JavascriptInterface
    fun canInstall(): Boolean =
        Build.VERSION.SDK_INT < 26 || act.packageManager.canRequestPackageInstalls() || Kiosk(act).isOwner

    /** Android's page where this app may be allowed to install updates (not needed as device owner). */
    @JavascriptInterface
    fun allowInstalls() = main.post {
        act.startActivity(Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES, Uri.parse("package:${act.packageName}")))
    }

    @JavascriptInterface
    fun installApk(name: String) {
        val f = safe(name)
        if (f == null || !f.exists()) return call("onInstall", q("failed"), q("file not found"))
        main.post {
            // screen pinning (kiosk without device owner) would hide Android's install prompt;
            // the kiosk comes back when the app resumes
            val k = Kiosk(act)
            if (!k.isOwner && k.locked) try { act.stopLockTask() } catch (_: Exception) {}
            if (!registered) {
                val filter = IntentFilter(ACTION_INSTALLED)
                if (Build.VERSION.SDK_INT >= 33) act.registerReceiver(installReceiver, filter, Context.RECEIVER_NOT_EXPORTED)
                else act.registerReceiver(installReceiver, filter)
                registered = true
            }
        }
        thread {
            try {
                val pi = act.packageManager.packageInstaller
                val params = PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL)
                params.setAppPackageName(act.packageName)
                if (Build.VERSION.SDK_INT >= 31) params.setRequireUserAction(PackageInstaller.SessionParams.USER_ACTION_NOT_REQUIRED)
                val id = pi.createSession(params)
                pi.openSession(id).use { s ->
                    s.openWrite("app.apk", 0, f.length()).use { out ->
                        f.inputStream().use { it.copyTo(out) }
                        s.fsync(out)
                    }
                    val intent = Intent(ACTION_INSTALLED).setPackage(act.packageName)
                    val flags = PendingIntent.FLAG_UPDATE_CURRENT or (if (Build.VERSION.SDK_INT >= 31) PendingIntent.FLAG_MUTABLE else 0)
                    s.commit(PendingIntent.getBroadcast(act, id, intent, flags).intentSender)
                }
                call("onInstall", q("installing"), "null")
            } catch (e: Exception) {
                call("onInstall", q("failed"), q(e.message ?: "install failed"))
            }
        }
    }

    fun shutdown() {
        if (registered) try { act.unregisterReceiver(installReceiver) } catch (_: Exception) {}
    }
}
