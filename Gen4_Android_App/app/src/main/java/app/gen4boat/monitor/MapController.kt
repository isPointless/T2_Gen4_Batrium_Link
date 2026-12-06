package app.gen4boat.monitor

import android.annotation.SuppressLint
import android.app.Activity
import android.graphics.BitmapFactory
import android.graphics.RectF
import android.os.Handler
import android.os.Looper
import android.util.Base64
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.webkit.JavascriptInterface
import android.webkit.WebView
import android.widget.FrameLayout
import org.json.JSONObject
import org.maplibre.android.MapLibre
import org.maplibre.android.camera.CameraPosition
import org.maplibre.android.camera.CameraUpdateFactory
import org.maplibre.android.geometry.LatLng
import org.maplibre.android.maps.MapLibreMap
import org.maplibre.android.maps.MapLibreMapOptions
import org.maplibre.android.maps.MapView
import org.maplibre.android.maps.Style
import org.maplibre.android.style.expressions.Expression
import org.maplibre.android.style.layers.LineLayer
import org.maplibre.android.style.layers.Property
import org.maplibre.android.style.layers.PropertyFactory
import org.maplibre.android.style.layers.SymbolLayer
import org.maplibre.android.style.sources.GeoJsonSource
import org.maplibre.geojson.Feature
import org.maplibre.geojson.FeatureCollection
import org.maplibre.geojson.LineString
import org.maplibre.geojson.Point
import java.io.File
import kotlin.math.cos
import kotlin.math.sin

/**
 * The map screen (`BoatMap` in JavaScript): a native MapLibre map *under* the web page. The
 * page draws the header and the cards; where it leaves its map area transparent, the
 * map shows through, and touches there go to the map.
 *
 * Offline only: the map is a PMTiles file in the updates folder (a release asset
 * nl-<date>.pmtiles, downloaded by the Updater, or copied there over USB). Style and
 * label fonts are assets (assets/map). The tablet's GPS (Gps.kt) feeds the boat's
 * position directly, not through the page.
 *
 *   file()                  the map file in use (JSON {name, size}) or ""
 *   show(on)                map visible or not
 *   setArea(x, y, w, h)     the page's map area, CSS px: touches inside go to the map
 *   setBoatIcon(base64png)  the boat drawing, as the "me" icon
 *   follow()                centre on the boat again (after panning)
 *   zoom(delta)
 * to JavaScript: window.MAP.onFollow(bool), window.MAP.onState(json)
 */
class MapController(
    private val act: Activity, private val root: FrameLayout, private val web: WebView,
    private val updatesDir: File, private val js: (String) -> Unit,
) {
    private val main = Handler(Looper.getMainLooper())
    private var view: MapView? = null
    private var map: MapLibreMap? = null
    private var style: Style? = null
    private var shown = false
    private var area = RectF()
    private var holes = listOf<RectF>()             // the page's own controls inside the map area
    private var routing = false
    private var following = true
    private var fileInUse: File? = null
    private var boatIcon: android.graphics.Bitmap? = null
    private var last: DoubleArray? = null          // lat, lon, speed m/s, course deg (NaN if none)
    private var started = false

    private fun call(fn: String, arg: String) = main.post { js("window.MAP && window.MAP.$fn($arg)") }

    /** the newest .pmtiles file in the updates folder */
    private fun mapFile(): File? =
        updatesDir.listFiles()?.filter { it.isFile && it.name.endsWith(".pmtiles") }?.maxByOrNull { it.name }

    @JavascriptInterface
    fun file(): String {
        val f = mapFile() ?: return ""
        return JSONObject().put("name", f.name).put("size", f.length()).toString()
    }

    @JavascriptInterface
    fun show(on: Boolean) = main.post {
        shown = on
        if (on) ensureMap()
        view?.visibility = if (on) View.VISIBLE else View.INVISIBLE
        if (on) { view?.onStart(); view?.onResume() } else { view?.onPause() }
    }

    @JavascriptInterface
    fun setArea(x: Float, y: Float, w: Float, h: Float) = main.post {
        val d = act.resources.displayMetrics.density
        area = RectF(x * d, y * d, (x + w) * d, (y + h) * d)
        // keep the boat in the middle of the visible part (the cards cover the right side)
        map?.setPadding(0, area.top.toInt(), (root.width - area.right).toInt().coerceAtLeast(0), 0)
    }

    /** rectangles (CSS px, JSON [[x,y,w,h],...]) in the map area that belong to the page: its buttons */
    @JavascriptInterface
    fun setHoles(json: String) = main.post {
        val d = act.resources.displayMetrics.density
        val a = org.json.JSONArray(json)
        holes = (0 until a.length()).map { k ->
            val r = a.getJSONArray(k)
            RectF((r.getDouble(0) * d).toFloat(), (r.getDouble(1) * d).toFloat(),
                ((r.getDouble(0) + r.getDouble(2)) * d).toFloat(), ((r.getDouble(1) + r.getDouble(3)) * d).toFloat())
        }
    }

    @JavascriptInterface
    fun setBoatIcon(b64: String) = main.post {
        val bytes = Base64.decode(b64, Base64.DEFAULT)
        boatIcon = BitmapFactory.decodeByteArray(bytes, 0, bytes.size)
        style?.let { s -> boatIcon?.let { s.addImage("boat", it) } }
    }

    @JavascriptInterface
    fun follow() = main.post {
        following = true
        call("onFollow", "true")
        last?.let { moveCamera(it, true) }
    }

    /** the route to draw: JSON [[lon, lat], ...] ("" = none); the destination is its last point */
    @JavascriptInterface
    fun setRoute(json: String) = main.post {
        routeJson = json
        drawRoute()
    }

    /** the newest waterway network (routing) in the updates folder, or "" */
    @JavascriptInterface
    fun waterways(): String =
        updatesDir.listFiles()?.filter { it.isFile && it.name.endsWith(".json.gz") && it.name.contains("waterways") }
            ?.maxByOrNull { it.name }?.name ?: ""

    private var routeJson = ""
    private fun drawRoute() {
        val s = style ?: return
        val src = s.getSourceAs<GeoJsonSource>("route") ?: return
        val dst = s.getSourceAs<GeoJsonSource>("dest") ?: return
        if (routeJson.isEmpty()) {
            src.setGeoJson(FeatureCollection.fromFeatures(emptyList()))
            dst.setGeoJson(FeatureCollection.fromFeatures(emptyList()))
            return
        }
        val a = org.json.JSONArray(routeJson)
        val pts = (0 until a.length()).map { k -> val p = a.getJSONArray(k); Point.fromLngLat(p.getDouble(0), p.getDouble(1)) }
        if (pts.size >= 2) src.setGeoJson(Feature.fromGeometry(LineString.fromLngLats(pts)))
        if (pts.isNotEmpty()) dst.setGeoJson(Feature.fromGeometry(pts.last()))
    }

    @JavascriptInterface
    fun zoom(delta: Double) = main.post { map?.animateCamera(CameraUpdateFactory.zoomBy(delta), 250) }

    // ------------------------------------------------------------- set-up

    @SuppressLint("ClickableViewAccessibility")
    private fun ensureMap() {
        val f = mapFile()
        if (view != null) {
            if (f != null && f != fileInUse) loadStyle(f)
            return
        }
        MapLibre.getInstance(act)
        val opts = MapLibreMapOptions.createFromAttributes(act).textureMode(true)   // composites under the page
            .attributionEnabled(true).logoEnabled(false).compassEnabled(false)
        val v = MapView(act, opts)
        v.onCreate(null)
        root.addView(v, 0, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
        view = v
        // touches in the page's map area go to the map, the rest to the page
        web.setOnTouchListener { _, ev ->
            if (!shown) return@setOnTouchListener false
            if (ev.actionMasked == MotionEvent.ACTION_DOWN)
                routing = area.contains(ev.x, ev.y) && holes.none { it.contains(ev.x, ev.y) }
            val r = routing
            if (ev.actionMasked == MotionEvent.ACTION_UP || ev.actionMasked == MotionEvent.ACTION_CANCEL) routing = false
            if (r) v.dispatchTouchEvent(ev) else false
        }
        v.getMapAsync { m ->
            map = m
            m.uiSettings.isRotateGesturesEnabled = false
            m.uiSettings.isTiltGesturesEnabled = false
            m.addOnCameraMoveStartedListener { reason ->
                if (reason == MapLibreMap.OnCameraMoveStartedListener.REASON_API_GESTURE && following) {
                    following = false
                    call("onFollow", "false")
                }
            }
            m.cameraPosition = CameraPosition.Builder().target(LatLng(52.37, 4.90)).zoom(13.0).build()
            m.addOnMapClickListener { p -> call("onTap", "${p.longitude},${p.latitude}"); false }
            if (f != null) loadStyle(f) else call("onState", JSONObject.quote("""{"map":false}"""))
        }
    }

    private fun loadStyle(f: File) {
        val m = map ?: return
        fileInUse = f
        val json = act.assets.open("map/style.json").bufferedReader().readText()
            .replace("MAP_FILE_URL", "file://" + f.absolutePath)
        m.setStyle(Style.Builder().fromJson(json)) { s ->
            style = s
            boatIcon?.let { s.addImage("boat", it) }
            s.addSource(GeoJsonSource("me"))
            s.addSource(GeoJsonSource("course"))
            s.addSource(GeoJsonSource("route"))
            s.addSource(GeoJsonSource("dest"))
            s.addLayer(LineLayer("route-casing", "route").withProperties(
                PropertyFactory.lineColor("#0b1218"), PropertyFactory.lineWidth(9f), PropertyFactory.lineOpacity(0.7f),
                PropertyFactory.lineCap(Property.LINE_CAP_ROUND), PropertyFactory.lineJoin(Property.LINE_JOIN_ROUND)))
            s.addLayer(LineLayer("route", "route").withProperties(
                PropertyFactory.lineColor("#f2c94c"), PropertyFactory.lineWidth(5f),
                PropertyFactory.lineCap(Property.LINE_CAP_ROUND), PropertyFactory.lineJoin(Property.LINE_JOIN_ROUND)))
            s.addLayer(org.maplibre.android.style.layers.CircleLayer("dest", "dest").withProperties(
                PropertyFactory.circleRadius(9f), PropertyFactory.circleColor("#f2c94c"),
                PropertyFactory.circleStrokeColor("#0b1218"), PropertyFactory.circleStrokeWidth(3f)))
            s.addLayer(LineLayer("course", "course").withProperties(
                PropertyFactory.lineColor("#3FB6FF"), PropertyFactory.lineWidth(3f),
                PropertyFactory.lineDasharray(arrayOf(2f, 1.5f)), PropertyFactory.lineOpacity(0.9f)))
            s.addLayer(SymbolLayer("me", "me").withProperties(
                PropertyFactory.iconImage("boat"),
                PropertyFactory.iconRotate(Expression.get("course")),
                PropertyFactory.iconRotationAlignment(Property.ICON_ROTATION_ALIGNMENT_MAP),
                PropertyFactory.iconAllowOverlap(true), PropertyFactory.iconIgnorePlacement(true),
                PropertyFactory.iconSize(Expression.interpolate(Expression.linear(), Expression.zoom(),
                    Expression.stop(10, 0.35f), Expression.stop(16, 0.6f), Expression.stop(19, 1.0f)))))
            call("onState", JSONObject.quote(JSONObject().put("map", true).put("file", f.name).toString()))
            last?.let { draw(it) }
            drawRoute()
        }
    }

    // ------------------------------------------------------------- position (from Gps.kt)

    fun onFix(lat: Double, lon: Double, speed: Double, course: Double) = main.post {
        val prev = last
        // keep the last course while (nearly) standing still: GPS bearings are noise then
        val c = if (!course.isNaN() && speed > 0.5) course else prev?.get(3) ?: 0.0
        val p = doubleArrayOf(lat, lon, speed, c)
        last = p
        if (style != null) draw(p)
        if (following && shown) moveCamera(p, prev == null)
    }

    private fun draw(p: DoubleArray) {
        val s = style ?: return
        val me = Feature.fromGeometry(Point.fromLngLat(p[1], p[0]))
        me.addNumberProperty("course", p[3])
        s.getSourceAs<GeoJsonSource>("me")?.setGeoJson(me)
        // where the boat is in one minute at this speed and course
        val line = if (p[2] > 0.5) {
            val dist = p[2] * 60.0
            val rad = Math.toRadians(p[3])
            val dLat = dist * cos(rad) / 111_320.0
            val dLon = dist * sin(rad) / (111_320.0 * cos(Math.toRadians(p[0])))
            FeatureCollection.fromFeature(Feature.fromGeometry(LineString.fromLngLats(listOf(
                Point.fromLngLat(p[1], p[0]), Point.fromLngLat(p[1] + dLon, p[0] + dLat)))))
        } else FeatureCollection.fromFeatures(emptyList())
        s.getSourceAs<GeoJsonSource>("course")?.setGeoJson(line)
    }

    private fun moveCamera(p: DoubleArray, jump: Boolean) {
        val m = map ?: return
        val pos = CameraPosition.Builder().target(LatLng(p[0], p[1]))
            .zoom(if (jump) maxOf(m.cameraPosition.zoom, 14.0) else m.cameraPosition.zoom).build()
        if (jump) m.cameraPosition = pos else m.easeCamera(CameraUpdateFactory.newCameraPosition(pos), 900)
    }

    // ------------------------------------------------------------- lifecycle

    fun onStart() { if (!started) { started = true }; if (shown) view?.onStart() }
    fun onResume() { if (shown) view?.onResume() }
    fun onPause() { view?.onPause() }
    fun onStop() { view?.onStop() }
    fun onLowMemory() { view?.onLowMemory() }
    fun onDestroy() { view?.onDestroy() }
}
