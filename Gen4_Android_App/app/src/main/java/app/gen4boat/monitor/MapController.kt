package app.gen4boat.monitor

import android.annotation.SuppressLint
import android.app.Activity
import android.graphics.BitmapFactory
import android.graphics.RectF
import android.hardware.GeomagneticField
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.view.Surface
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
 *   center()                the middle of the map shown, JSON [lon, lat] ([] = no map yet)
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
    private var filesInUse = listOf<String>()
    private var boatIcon: android.graphics.Bitmap? = null
    private var last: DoubleArray? = null          // lat, lon, speed m/s, course deg (NaN if none)
    private var started = false

    private fun call(fn: String, arg: String) = main.post { js("window.MAP && window.MAP.$fn($arg)") }

    /** Region of a file: its name up to the first '-' ("nl-20261206.pmtiles" -> "nl"). */
    private fun region(f: File) = f.name.substringBefore('-')

    /** the map files in use: the newest .pmtiles per region (several countries can be loaded) */
    private fun mapFiles(): List<File> =
        (updatesDir.listFiles()?.filter { it.isFile && it.name.endsWith(".pmtiles") } ?: emptyList())
            .groupBy { region(it) }.values.map { g -> g.maxByOrNull { it.name }!! }.sortedBy { it.name }
    private fun mapFile(): File? = mapFiles().firstOrNull()

    @JavascriptInterface
    fun file(): String {
        val fs = mapFiles()
        if (fs.isEmpty()) return ""
        return JSONObject().put("name", fs.joinToString(", ") { it.name }).put("names", org.json.JSONArray(fs.map { it.name }))
            .put("size", fs.sumOf { it.length() }).toString()
    }

    @JavascriptInterface
    fun show(on: Boolean) = main.post {
        shown = on
        if (on) ensureMap()
        view?.visibility = if (on) View.VISIBLE else View.INVISIBLE
        if (on) { view?.onStart(); view?.onResume() } else { view?.onPause() }
        compassListen()
    }

    @JavascriptInterface
    fun setArea(x: Float, y: Float, w: Float, h: Float) = main.post {
        val d = act.resources.displayMetrics.density
        area = RectF(x * d, y * d, (x + w) * d, (y + h) * d)
        // the boat and everything shown go in the middle of the visible part (the header covers
        // the top, the cards or the side panel the right side)
        map?.let { m -> m.cameraPosition = CameraPosition.Builder(m.cameraPosition).padding(inset()).build() }
    }

    /** the parts of the map view the page covers, px: left, top, right, bottom (camera padding) */
    private fun inset(): DoubleArray = doubleArrayOf(area.left.toDouble().coerceAtLeast(0.0), area.top.toDouble(),
        (root.width - area.right).toDouble().coerceAtLeast(0.0), (root.height - area.bottom).toDouble().coerceAtLeast(0.0))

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

    /** the other route the planner offers (grey, under the chosen one): JSON [[lon, lat], ...] ("" = none) */
    @JavascriptInterface
    fun setAltRoute(json: String) = main.post {
        altJson = json
        drawAlt()
    }
    private var altJson = ""

    /** what a tap selected (info panel): JSON {"lines": [[[lon, lat], ...], ...], "points": [[lon, lat], ...]};
     *  "" = nothing. A waterway's stretches as a wide translucent band, a bridge as a ring. */
    @JavascriptInterface
    fun setHighlight(json: String) = main.post {
        hlJson = json
        drawHighlight()
    }
    private var hlJson = ""

    /** battery saver: the screen is dimmed; the next touch only revives it (MAP.onWake) */
    @JavascriptInterface
    fun setDimmed(on: Boolean) { dimmed = on }
    @Volatile private var dimmed = false
    private var swallow = false
    private fun drawHighlight() {
        val s = style ?: return
        val src = s.getSourceAs<GeoJsonSource>("hl") ?: return
        val feats = mutableListOf<Feature>()
        if (hlJson.isNotEmpty()) {
            val o = JSONObject(hlJson)
            val lines = o.optJSONArray("lines")
            if (lines != null) for (k in 0 until lines.length()) {
                val a = lines.getJSONArray(k)
                val pts = (0 until a.length()).map { i -> val p = a.getJSONArray(i); Point.fromLngLat(p.getDouble(0), p.getDouble(1)) }
                if (pts.size >= 2) feats.add(Feature.fromGeometry(LineString.fromLngLats(pts)))
            }
            val points = o.optJSONArray("points")
            if (points != null) for (k in 0 until points.length()) {
                val p = points.getJSONArray(k)
                feats.add(Feature.fromGeometry(Point.fromLngLat(p.getDouble(0), p.getDouble(1))))
            }
        }
        src.setGeoJson(FeatureCollection.fromFeatures(feats))
    }
    private fun drawAlt() {
        val src = style?.getSourceAs<GeoJsonSource>("route-alt") ?: return
        val a = if (altJson.isEmpty()) org.json.JSONArray() else org.json.JSONArray(altJson)
        val pts = (0 until a.length()).map { k -> val p = a.getJSONArray(k); Point.fromLngLat(p.getDouble(0), p.getDouble(1)) }
        src.setGeoJson(if (pts.size >= 2) FeatureCollection.fromFeature(Feature.fromGeometry(LineString.fromLngLats(pts)))
                       else FeatureCollection.fromFeatures(emptyList()))
    }

    /** the waterway networks (routing) in use, JSON ["nl-waterways-<date>.json.gz", ...]: the newest per region */
    @JavascriptInterface
    fun waterways(): String = org.json.JSONArray(
        (updatesDir.listFiles()?.filter { it.isFile && it.name.endsWith(".json.gz") && it.name.contains("waterways") } ?: emptyList())
            .groupBy { region(it) }.values.map { g -> g.maxByOrNull { it.name }!!.name }.sorted()).toString()

    /** route pins, JSON [[lon, lat], ...]: numbered markers */
    @JavascriptInterface
    fun setPins(json: String) = main.post { pinsJson = json; drawPins() }

    private var pinsJson = "[]"
    private fun drawPins() {
        val src = style?.getSourceAs<GeoJsonSource>("pins") ?: return
        val a = org.json.JSONArray(pinsJson)
        src.setGeoJson(FeatureCollection.fromFeatures((0 until a.length()).map { k ->
            val p = a.getJSONArray(k)
            Feature.fromGeometry(Point.fromLngLat(p.getDouble(0), p.getDouble(1))).also { it.addStringProperty("n", "${k + 1}") }
        }))
    }

    /** layer groups on/off, JSON {"names": true, "roads": false, ...} (routing is not affected) */
    @JavascriptInterface
    fun setLayers(json: String) = main.post { layersJson = json; applyLayers() }

    private var layersJson = "{}"
    private val layerGroups = mapOf(
        "names" to listOf("water-names", "road-names", "places"),
        "roads" to listOf("roads-", "rail"),
        "bridges" to listOf("bridges"),
        "buildings" to listOf("buildings"),
        "landuse" to listOf("landuse-"),
    )
    private fun applyLayers() {
        val s = style ?: return
        val on = JSONObject(layersJson)
        for (l in s.layers) {
            val group = layerGroups.entries.firstOrNull { (_, prefixes) -> prefixes.any { l.id.startsWith(it) } }?.key ?: continue
            val visible = on.optBoolean(group, true)
            l.setProperties(PropertyFactory.visibility(if (visible) Property.VISIBLE else Property.NONE))
        }
    }

    /** show a spot (e.g. where a route has a problem): stops following the boat */
    @JavascriptInterface
    fun showSpot(lon: Double, lat: Double) = main.post {
        following = false
        call("onFollow", "false")
        val pos = CameraPosition.Builder().target(LatLng(lat, lon)).zoom(16.0).padding(inset()).build()
        map?.animateCamera(CameraUpdateFactory.newCameraPosition(pos), 600)
    }

    /** show an area (e.g. a whole waterway): stops following the boat */
    @JavascriptInterface
    fun fitBounds(west: Double, south: Double, east: Double, north: Double) = main.post {
        following = false
        call("onFollow", "false")
        val b = org.maplibre.android.geometry.LatLngBounds.Builder().include(LatLng(south, west)).include(LatLng(north, east)).build()
        val p = inset()
        val m = (40 * act.resources.displayMetrics.density).toInt()          // margin around it
        map?.animateCamera(CameraUpdateFactory.newLatLngBounds(b, p[0].toInt() + m, p[1].toInt() + m, p[2].toInt() + m, p[3].toInt() + m), 700)
    }

    /** map turned with the course (true) or north up (false) */
    @JavascriptInterface
    fun setCourseUp(on: Boolean) = main.post {
        courseUp = on
        compassListen()
        if (!on) map?.let { m -> m.cameraPosition = CameraPosition.Builder(m.cameraPosition).bearing(0.0).build() }
        last?.let { if (following) moveCamera(it, false) }
    }
    private var courseUp = false

    // ------------------------------------------------------------- compass (course up from the tablet's heading)
    // Course up turns the map by the GPS course (the direction of travel; default: a tablet on a
    // magnetic mount next to electric motors has an unreliable compass), or by the tablet's
    // compass (rotation vector, for the screen's rotation, true north). Listened to only while
    // it is used: the map shown, course up, compass chosen.

    private var useCompass = false
    private var heading: Double? = null          // degrees, true north, smoothed
    private var tHeadingCam = 0L
    private val sensors by lazy { act.getSystemService(android.content.Context.SENSOR_SERVICE) as SensorManager }
    private val compass = object : SensorEventListener {
        private val r = FloatArray(9); private val rr = FloatArray(9); private val o = FloatArray(3)
        override fun onAccuracyChanged(s: Sensor?, a: Int) {}
        override fun onSensorChanged(e: SensorEvent) {
            SensorManager.getRotationMatrixFromVector(r, e.values)
            @Suppress("DEPRECATION")
            val rot = act.windowManager.defaultDisplay.rotation
            val (x, y) = when (rot) {
                Surface.ROTATION_90 -> SensorManager.AXIS_Y to SensorManager.AXIS_MINUS_X
                Surface.ROTATION_180 -> SensorManager.AXIS_MINUS_X to SensorManager.AXIS_MINUS_Y
                Surface.ROTATION_270 -> SensorManager.AXIS_MINUS_Y to SensorManager.AXIS_X
                else -> SensorManager.AXIS_X to SensorManager.AXIS_Y
            }
            SensorManager.remapCoordinateSystem(r, x, y, rr)
            SensorManager.getOrientation(rr, o)
            var deg = Math.toDegrees(o[0].toDouble())
            last?.let { p ->                       // magnetic to true north, where the boat is
                deg += GeomagneticField(p[0].toFloat(), p[1].toFloat(), 0f, System.currentTimeMillis()).declination
            }
            deg = (deg + 360.0) % 360.0
            val h = heading
            heading = if (h == null) deg else (h + 0.15 * (((deg - h + 540.0) % 360.0) - 180.0) + 360.0) % 360.0
            val t = System.currentTimeMillis()
            if (t - tHeadingCam >= 200 && following && courseUp) {       // the camera at most 5 times a second
                tHeadingCam = t
                last?.let { moveCamera(it, false, 200) }
            }
        }
    }
    private var listening = false
    private fun compassListen() {
        val want = useCompass && courseUp && shown
        if (want == listening) return
        listening = want
        val s = sensors.getDefaultSensor(Sensor.TYPE_ROTATION_VECTOR)
        if (want && s != null) sensors.registerListener(compass, s, SensorManager.SENSOR_DELAY_UI)
        else { sensors.unregisterListener(compass); heading = null }
    }

    /** course up from the compass (true) or the GPS course (false) */
    @JavascriptInterface
    fun setCompass(on: Boolean) = main.post {
        useCompass = on
        compassListen()
        last?.let { if (following && courseUp) moveCamera(it, false) }
    }
    @JavascriptInterface
    fun hasCompass(): Boolean = sensors.getDefaultSensor(Sensor.TYPE_ROTATION_VECTOR) != null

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
    fun center(): String = centerJson
    @Volatile private var centerJson = "[]"       // kept up by the map: JavaScript asks from another thread

    @JavascriptInterface
    fun zoom(delta: Double) = main.post { map?.animateCamera(CameraUpdateFactory.zoomBy(delta), 250) }

    // ------------------------------------------------------------- set-up

    @SuppressLint("ClickableViewAccessibility")
    private fun ensureMap() {
        val f = mapFile()
        if (view != null) {
            if (f != null && mapFiles().map { it.name } != filesInUse) loadStyle(f)
            return
        }
        MapLibre.getInstance(act)
        // the credit is on the page (#map-credit, About): MapLibre's own button was under the speed box
        val opts = MapLibreMapOptions.createFromAttributes(act).textureMode(true)   // composites under the page
            .attributionEnabled(false).logoEnabled(false).compassEnabled(false)
        val v = MapView(act, opts)
        v.onCreate(null)
        root.addView(v, 0, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
        view = v
        // touches in the page's map area go to the map, the rest to the page
        web.setOnTouchListener { _, ev ->
            if (!shown) return@setOnTouchListener false
            // battery saver, dimmed: the whole gesture only revives the screen (the page brightens)
            if (ev.actionMasked == MotionEvent.ACTION_DOWN && dimmed) { dimmed = false; swallow = true; call("onWake", ""); }
            if (swallow) {
                if (ev.actionMasked == MotionEvent.ACTION_UP || ev.actionMasked == MotionEvent.ACTION_CANCEL) swallow = false
                return@setOnTouchListener true
            }
            if (ev.actionMasked == MotionEvent.ACTION_DOWN) {
                routing = area.contains(ev.x, ev.y) && holes.none { it.contains(ev.x, ev.y) }
                if (routing) call("onTouch", "")     // the page doesn't see touches on the map: it is told (screen sleep, saver)
            }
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
            m.addOnCameraIdleListener { m.cameraPosition.target?.let { centerJson = "[${it.longitude},${it.latitude}]" } }
            m.addOnMapClickListener { p -> call("onTap", "${p.longitude},${p.latitude}"); false }
            if (f != null) loadStyle(f) else call("onState", JSONObject.quote("""{"map":false}"""))
        }
    }

    private fun loadStyle(f: File) {
        val m = map ?: return
        fileInUse = f
        val files = mapFiles()
        filesInUse = files.map { it.name }
        /* one source per map file; each layer of the style once per source, in the style's
         * order (all water before all roads, ...), so that maps of neighbouring countries join */
        val st = JSONObject(act.assets.open("map/style.json").bufferedReader().readText())
        val base = st.getJSONObject("sources").getJSONObject("basemap")
        val sources = JSONObject()
        files.forEachIndexed { k, file ->
            sources.put("basemap$k", JSONObject(base.toString()).put("url", "pmtiles://file://" + file.absolutePath))
        }
        st.put("sources", sources)
        val layers = st.getJSONArray("layers")
        val out = org.json.JSONArray()
        for (i in 0 until layers.length()) {
            val l = layers.getJSONObject(i)
            if (l.optString("source") != "basemap") { out.put(l); continue }
            files.indices.forEach { k -> out.put(JSONObject(l.toString()).put("id", l.getString("id") + "-$k").put("source", "basemap$k")) }
        }
        st.put("layers", out)
        m.setStyle(Style.Builder().fromJson(st.toString())) { s ->
            style = s
            boatIcon?.let { s.addImage("boat", it) }
            s.addSource(GeoJsonSource("me"))
            s.addSource(GeoJsonSource("course"))
            s.addSource(GeoJsonSource("hl"))
            s.addSource(GeoJsonSource("route-alt"))
            s.addSource(GeoJsonSource("route"))
            s.addSource(GeoJsonSource("dest"))
            s.addSource(GeoJsonSource("pins"))
            s.addLayer(LineLayer("hl-line", "hl").withProperties(
                PropertyFactory.lineColor("#FFE066"), PropertyFactory.lineWidth(14f), PropertyFactory.lineOpacity(0.5f),
                PropertyFactory.lineCap(Property.LINE_CAP_ROUND), PropertyFactory.lineJoin(Property.LINE_JOIN_ROUND)).withFilter(
                Expression.eq(Expression.geometryType(), Expression.literal("LineString"))))
            s.addLayer(org.maplibre.android.style.layers.CircleLayer("hl-point", "hl").withProperties(
                PropertyFactory.circleRadius(18f), PropertyFactory.circleColor("#FFE066"), PropertyFactory.circleOpacity(0.3f),
                PropertyFactory.circleStrokeColor("#FFE066"), PropertyFactory.circleStrokeWidth(4f)).withFilter(
                Expression.eq(Expression.geometryType(), Expression.literal("Point"))))
            s.addLayer(LineLayer("route-alt", "route-alt").withProperties(
                PropertyFactory.lineColor("#8a96a0"), PropertyFactory.lineWidth(5f), PropertyFactory.lineOpacity(0.85f),
                PropertyFactory.lineDasharray(arrayOf(1.5f, 1f)),
                PropertyFactory.lineCap(Property.LINE_CAP_ROUND), PropertyFactory.lineJoin(Property.LINE_JOIN_ROUND)))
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
            s.addLayer(org.maplibre.android.style.layers.CircleLayer("pins", "pins").withProperties(
                PropertyFactory.circleRadius(13f), PropertyFactory.circleColor("#0b1218"),
                PropertyFactory.circleStrokeColor("#f2c94c"), PropertyFactory.circleStrokeWidth(3f)))
            s.addLayer(SymbolLayer("pin-numbers", "pins").withProperties(
                PropertyFactory.textField(Expression.get("n")), PropertyFactory.textFont(arrayOf("Noto Sans Medium")),
                PropertyFactory.textSize(14f), PropertyFactory.textColor("#f2c94c"),
                PropertyFactory.textAllowOverlap(true), PropertyFactory.textIgnorePlacement(true)))
            call("onState", JSONObject.quote(JSONObject().put("map", true).put("file", filesInUse.joinToString(", ")).toString()))
            last?.let { draw(it) }
            drawRoute()
            drawPins()
            drawAlt()
            drawHighlight()
            applyLayers()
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

    private fun moveCamera(p: DoubleArray, jump: Boolean, ms: Int = 900) {
        val m = map ?: return
        val up = if (!courseUp) 0.0 else if (useCompass) heading ?: p[3] else p[3]
        val pos = CameraPosition.Builder().target(LatLng(p[0], p[1]))
            .zoom(if (jump) maxOf(m.cameraPosition.zoom, 14.0) else m.cameraPosition.zoom)
            .bearing(up).padding(inset()).build()
        if (jump) m.cameraPosition = pos else m.easeCamera(CameraUpdateFactory.newCameraPosition(pos), ms)
    }

    // ------------------------------------------------------------- lifecycle

    fun onStart() { if (!started) { started = true }; if (shown) view?.onStart() }
    fun onResume() { if (shown) view?.onResume(); compassListen() }
    fun onPause() { view?.onPause(); if (listening) { listening = false; sensors.unregisterListener(compass) } }
    fun onStop() { view?.onStop() }
    fun onLowMemory() { view?.onLowMemory() }
    fun onDestroy() { view?.onDestroy() }
}
