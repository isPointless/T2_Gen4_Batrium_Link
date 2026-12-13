package app.gen4boat.monitor

import android.annotation.SuppressLint
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.ParcelUuid
import android.util.Base64
import android.util.Log
import android.webkit.JavascriptInterface
import org.json.JSONObject
import java.util.UUID

/**
 * Bluetooth LE for the web page: scan for T2 links, connect, write request fragments,
 * deliver event fragments. Exposed to JavaScript as `Native` (see web/ble.js, which
 * wraps it as a transport for gen4link.js).
 *
 * JavaScript -> here:  scan(), stopScan(), connect(address), write(id, base64),
 *                      disconnect(), state()
 * here -> JavaScript:  window.BLE.onScan(json), .onState(json), .onData(base64),
 *                      .onWrite(id, ok)
 *
 * Pairing: the T2 link only talks to a paired device (Bluetooth PIN, default 654321).
 *  - The first write of an unpaired tablet is refused (status 5); Android then pairs. The
 *    connection stays and the write waits for the pairing, then goes again (bondWait).
 *  - Android asks for the PIN: this answers with the stored one (pin()), at most AUTO_TRIES
 *    times per device (the T2 link locks pairing after 3 wrong ones); then the page asks the
 *    user (onPinNeeded -> setPin). Android's own PIN dialog is not used: kiosk mode hides it.
 *
 * Android allows one GATT operation at a time; gen4link.js already waits for each
 * write before the next, and the connection set-up (services, MTU, notifications)
 * runs as a chain of callbacks before the link is reported open.
 */
@SuppressLint("MissingPermission")   // MainActivity asks for the permissions before the page starts
class BleBridge(private val ctx: Context, private val js: (String) -> Unit) {

    companion object {
        const val TAG = "Gen4Ble"
        val SERVICE: UUID = UUID.fromString("7a3c0001-5d0e-4b8f-9b6a-2f6c1e4d8a10")
        val REQUEST: UUID = UUID.fromString("7a3c0002-5d0e-4b8f-9b6a-2f6c1e4d8a10")
        val EVENT: UUID = UUID.fromString("7a3c0003-5d0e-4b8f-9b6a-2f6c1e4d8a10")
        val CCCD: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")
        const val WANT_MTU = 247
    }

    private val main = Handler(Looper.getMainLooper())
    private val adapter: BluetoothAdapter? =
        (ctx.getSystemService(Context.BLUETOOTH_SERVICE) as BluetoothManager).adapter

    private var gatt: BluetoothGatt? = null
    private var reqChar: BluetoothGattCharacteristic? = null
    private var mtu = 23
    private var state = "idle"           // idle, connecting, open
    private var address: String? = null
    private var name: String? = null
    private var pendingWrite = -1
    private var pendingData: ByteArray? = null
    private var tries = 0
    private var scanning = false

    // ------------------------------------------------------------- pairing (Bluetooth PIN)

    private val prefs = ctx.getSharedPreferences("ble", Context.MODE_PRIVATE)
    /* automatic answers per device since the PIN was last set or a pairing succeeded: at
     * most AUTO_TRIES (a wrong stored PIN shouldn't run into the T2 link's lockout of 3),
     * then the page asks for the PIN (Android's own dialog can't show in kiosk mode) */
    private val autoTried = mutableMapOf<String, Int>()
    private val AUTO_TRIES = 2

    /** the PIN this app answers with when the T2 link asks for one */
    @JavascriptInterface
    fun pin(): String = prefs.getString("pin", "654321") ?: "654321"

    @JavascriptInterface
    fun setPin(pin: String): Boolean {
        if (!Regex("[0-9]{6}").matches(pin)) return false
        prefs.edit().putString("pin", pin).apply()
        autoTried.clear()
        forgetPairing()
        return true
    }

    /** A new PIN: the T2 link forgets its pairings when it restarts, so this tablet forgets
     *  its side too (else Android keeps trying the old keys) and pairs again with the PIN. */
    private fun forgetPairing() {
        val a = address ?: return
        try {
            val dev = adapter?.getRemoteDevice(a) ?: return
            if (dev.bondState == BluetoothDevice.BOND_NONE) return
            dev.javaClass.getMethod("removeBond").invoke(dev)       // not public API, but present everywhere
            Log.i(TAG, "pairing with $a removed (new PIN)")
        } catch (e: Exception) { Log.w(TAG, "removeBond: ${e.message}") }
    }

    private val pairing = object : BroadcastReceiver() {
        override fun onReceive(c: Context, i: Intent) {
            @Suppress("DEPRECATION")
            val dev: BluetoothDevice = (if (Build.VERSION.SDK_INT >= 33)
                i.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE, BluetoothDevice::class.java)
            else i.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE)) ?: return
            if (dev.address != address) return
            val variant = i.getIntExtra(BluetoothDevice.EXTRA_PAIRING_VARIANT, -1)
            Log.i(TAG, "pairing request, variant $variant")
            if (variant != BluetoothDevice.PAIRING_VARIANT_PIN && variant != 1 /* passkey */) return
            val n = autoTried[dev.address] ?: 0
            if (n >= AUTO_TRIES) {                              // the stored PIN seems wrong: ask
                Log.w(TAG, "pairing: $n automatic answers failed, asking for the PIN")
                call("onPinNeeded", JSONObject.quote(dev.address))
                return
            }
            autoTried[dev.address] = n + 1
            try {
                val p = pin()
                val ok = dev.setPin(p.toByteArray())
                Log.i(TAG, "pairing: answered with the stored PIN ****${p.takeLast(2)} ($ok)")
                if (isOrderedBroadcast) abortBroadcast()
            } catch (e: Exception) { Log.w(TAG, "setPin: ${e.message}") }
        }
    }

    /* A write refused for want of pairing (status 5 / 15): Android pairs (the PIN is answered
     * above); the write waits for that and is then sent again. Disconnecting meanwhile would
     * break the pairing off (the T2 link then times out), so the connection stays. */
    private var bondWait = false
    private val bonding = object : BroadcastReceiver() {
        override fun onReceive(c: Context, i: Intent) {
            @Suppress("DEPRECATION")
            val dev: BluetoothDevice = (if (Build.VERSION.SDK_INT >= 33)
                i.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE, BluetoothDevice::class.java)
            else i.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE)) ?: return
            if (dev.address != address || !bondWait) return
            when (i.getIntExtra(BluetoothDevice.EXTRA_BOND_STATE, -1)) {
                BluetoothDevice.BOND_BONDED -> main.post {
                    autoTried.remove(dev.address)
                    Log.i(TAG, "paired with ${dev.address}: sending again")
                    bondWait = false
                    tries = 0
                    attempt()
                }
                BluetoothDevice.BOND_NONE -> main.post {
                    Log.w(TAG, "pairing with ${dev.address} failed")
                    bondWait = false
                    giveUp(5)
                    report(state, "Bluetooth pairing failed: is the PIN right? (Settings \u2192 Basic \u2192 Bluetooth PIN; " +
                        "after 3 wrong PINs the T2 link refuses pairing for 10 minutes)")
                }
            }
        }
    }

    /** Bluetooth switched off (or the stack restarting): Android closes our connection itself,
     *  without the disconnect callback, so the page would wait for it forever. Reported as gone
     *  here; the page's reconnect loop connects again once Bluetooth is back. */
    private val adapterState = object : BroadcastReceiver() {
        override fun onReceive(c: Context, i: Intent) {
            when (i.getIntExtra(BluetoothAdapter.EXTRA_STATE, -1)) {
                BluetoothAdapter.STATE_TURNING_OFF, BluetoothAdapter.STATE_OFF -> main.post {
                    if (gatt != null || state != "idle") {
                        Log.w(TAG, "Bluetooth off: connection gone")
                        closeGatt()
                        report("idle", "Bluetooth is off")
                    }
                }
            }
        }
    }

    init {
        val f = IntentFilter(BluetoothDevice.ACTION_PAIRING_REQUEST).apply { priority = IntentFilter.SYSTEM_HIGH_PRIORITY - 1 }
        val a = IntentFilter(BluetoothAdapter.ACTION_STATE_CHANGED)
        val b = IntentFilter(BluetoothDevice.ACTION_BOND_STATE_CHANGED)
        if (Build.VERSION.SDK_INT >= 33) {
            ctx.registerReceiver(pairing, f, Context.RECEIVER_EXPORTED)
            ctx.registerReceiver(bonding, b, Context.RECEIVER_EXPORTED)
            ctx.registerReceiver(adapterState, a, Context.RECEIVER_EXPORTED)
        } else {
            ctx.registerReceiver(pairing, f)
            ctx.registerReceiver(bonding, b)
            ctx.registerReceiver(adapterState, a)
        }
    }

    // ------------------------------------------------------------- to JS

    private fun call(fn: String, arg: String) = main.post { js("window.BLE && window.BLE.$fn($arg)") }

    private fun report(newState: String, error: String? = null) {
        state = newState
        val o = JSONObject()
            .put("state", state).put("mtu", mtu)
            .put("address", address ?: "").put("name", name ?: "")
            .put("bluetoothOn", adapter?.isEnabled == true)
        if (error != null) o.put("error", error)
        call("onState", JSONObject.quote(o.toString()))
    }

    // ------------------------------------------------------------- scanning

    private val scanCb = object : ScanCallback() {
        override fun onScanResult(callbackType: Int, r: ScanResult) {
            val n = r.scanRecord?.deviceName ?: r.device.name ?: ""
            val o = JSONObject().put("address", r.device.address).put("name", n).put("rssi", r.rssi)
            call("onScan", JSONObject.quote(o.toString()))
        }

        override fun onScanFailed(errorCode: Int) {
            scanning = false
            report(state, "scan failed ($errorCode)")
        }
    }

    @JavascriptInterface
    fun scan() = main.post {
        val sc = adapter?.bluetoothLeScanner
        if (adapter?.isEnabled != true || sc == null) { report(state, "Bluetooth is off"); return@post }
        if (scanning) return@post
        val filter = ScanFilter.Builder().setServiceUuid(ParcelUuid(SERVICE)).build()
        val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
        try {
            sc.startScan(listOf(filter), settings, scanCb)
            scanning = true
        } catch (e: Exception) {
            report(state, "scan: ${e.message}")
        }
    }

    @JavascriptInterface
    fun stopScan() = main.post {
        if (scanning) try { adapter?.bluetoothLeScanner?.stopScan(scanCb) } catch (_: Exception) {}
        scanning = false
    }

    // ------------------------------------------------------------- connection

    @JavascriptInterface
    fun connect(addr: String) = main.post {
        stopScan()
        closeGatt()
        val dev: BluetoothDevice = try { adapter!!.getRemoteDevice(addr) } catch (e: Exception) {
            report("idle", "bad address $addr"); return@post
        }
        address = addr
        name = dev.name
        mtu = 23
        report("connecting")
        gatt = if (Build.VERSION.SDK_INT >= 23)
            dev.connectGatt(ctx, false, gattCb, BluetoothDevice.TRANSPORT_LE)
        else dev.connectGatt(ctx, false, gattCb)
    }

    @JavascriptInterface
    fun disconnect() = main.post {
        closeGatt()
        report("idle")
    }

    @JavascriptInterface
    fun state(): String = state

    /** fast (a firmware update: high priority, ~11-15 ms) or normal (balanced, 30-50 ms) */
    @JavascriptInterface
    fun setFast(on: Boolean) = main.post {
        gatt?.requestConnectionPriority(if (on) BluetoothGatt.CONNECTION_PRIORITY_HIGH else BluetoothGatt.CONNECTION_PRIORITY_BALANCED)
    }

    private fun closeGatt() {
        bondWait = false
        step("")
        gatt?.let { try { it.disconnect(); it.close() } catch (_: Exception) {} }
        gatt = null
        reqChar = null
        if (pendingWrite >= 0) { call("onWrite", "$pendingWrite, false, -2"); pendingWrite = -1 }
        pendingData = null
    }

    /** Write with response. Android may refuse a write while its stack is busy
     *  (status 201 on Android 13+), and a write can fail at the GATT level: both are
     *  retried a few times before the page hears of a failure. */
    @JavascriptInterface
    fun write(id: Int, b64: String) = send(id, b64, false)

    /** Write without response: a firmware update's parts. The link layer still checks and resends
     *  every packet; the T2 answers each whole part, and checks the whole image (SHA-256,
     *  signature) before it uses it. Android still reports when it took the packet (flow control). */
    @JavascriptInterface
    fun writeFast(id: Int, b64: String) = send(id, b64, true)

    private var pendingFast = false
    private fun send(id: Int, b64: String, fast: Boolean) = main.post {
        if (gatt == null || reqChar == null || state != "open") { call("onWrite", "$id, false, -1"); return@post }
        pendingWrite = id
        pendingData = Base64.decode(b64, Base64.NO_WRAP)
        pendingFast = fast
        tries = 0
        attempt()
    }

    private fun attempt() {
        val g = gatt
        val c = reqChar
        val data = pendingData
        val id = pendingWrite
        if (g == null || c == null || data == null || id < 0) return
        tries++
        val type = if (pendingFast) BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE else BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
        val code = if (Build.VERSION.SDK_INT >= 33) {
            g.writeCharacteristic(c, data, type)
        } else {
            @Suppress("DEPRECATION")
            run {
                c.writeType = type
                c.value = data
                if (g.writeCharacteristic(c)) BluetoothGatt.GATT_SUCCESS else 201
            }
        }
        if (code == BluetoothGatt.GATT_SUCCESS) return                 // onCharacteristicWrite follows
        retryOrFail(code)
    }

    private fun retryOrFail(code: Int) {
        val id = pendingWrite
        if (id < 0) return
        val dev = gatt?.device
        if ((code == 5 || code == 15) && state == "open" && dev != null && dev.bondState != BluetoothDevice.BOND_BONDED) {
            if (!bondWait) {                                    // not paired yet: pair, then send again
                bondWait = true
                Log.i(TAG, "write $id needs pairing (status $code): pairing")
                if (dev.bondState == BluetoothDevice.BOND_NONE) dev.createBond()
                main.postDelayed({
                    if (bondWait && pendingWrite == id) { bondWait = false; giveUp(code); report(state, "Bluetooth pairing took too long") }
                }, 45000)
            }
            return
        }
        if (tries < 8 && state == "open") { main.postDelayed({ if (pendingWrite == id) attempt() }, 15L * tries); return }
        Log.w(TAG, "write $id failed: $code after $tries tries")
        giveUp(code)
    }

    private fun giveUp(code: Int) {
        val id = pendingWrite
        if (id < 0) return
        pendingWrite = -1
        pendingData = null
        call("onWrite", "$id, false, $code")
    }

    private fun fail(g: BluetoothGatt, why: String) {
        Log.w(TAG, why)
        if (g == gatt) { closeGatt(); report("idle", why) }
    }

    /* Set-up after connecting: services, then MTU, then notifications. Services first: with a
     * bonded T2 link and no stored copy of its services (always after the T2 link restarted),
     * Android discovers them itself on connecting. An MTU request sent meanwhile got its answer
     * matched to the discovery (Samsung: "ATT - Ignore wrong response"): no MTU callback, the
     * discovery failed, nothing was stored, and so every following connection failed the
     * same way until Bluetooth restarted. discoverServices() waits for Android's own discovery.
     * A step that doesn't finish within SETUP_STEP_MS: connection closed, the page connects
     * again. (refresh() before closing only marks Android's copy stale: the discovery it starts
     * is cancelled by the close. An empty copy is caught on the next connection: see below.) */
    private val SETUP_STEP_MS = 8000L
    private var setupStep = ""
    private var rediscovered = false
    private val setupWatch = Runnable {
        val g = gatt
        if (g != null && setupStep.isNotEmpty() && state == "connecting") {
            refreshCache(g)
            fail(g, "Bluetooth set-up stalled ($setupStep)")
        }
    }

    private fun step(name: String) {
        setupStep = name
        main.removeCallbacks(setupWatch)
        if (name.isNotEmpty()) main.postDelayed(setupWatch, SETUP_STEP_MS)
    }

    /** forget Android's stored copy of the T2 link's services (not public API, present everywhere) */
    private fun refreshCache(g: BluetoothGatt) {
        try { g.javaClass.getMethod("refresh").invoke(g) } catch (e: Exception) { Log.w(TAG, "refresh: ${e.message}") }
    }

    private fun subscribe(g: BluetoothGatt) {
        val svc = g.getService(SERVICE) ?: return fail(g, "not a T2 link (no Gen4 service)")
        val evt = svc.getCharacteristic(EVENT) ?: return fail(g, "Gen4 service incomplete")
        step("notifications")
        g.setCharacteristicNotification(evt, true)
        val d = evt.getDescriptor(CCCD) ?: return fail(g, "no notification descriptor")
        val ok = if (Build.VERSION.SDK_INT >= 33) {
            g.writeDescriptor(d, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE) == BluetoothGatt.GATT_SUCCESS
        } else {
            @Suppress("DEPRECATION")
            run { d.value = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE; g.writeDescriptor(d) }
        }
        if (!ok) fail(g, "can't enable notifications")
    }

    private val gattCb = object : BluetoothGattCallback() {
        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) = main.post {
            if (g != gatt) return@post
            if (newState == BluetoothProfile.STATE_CONNECTED) {
                rediscovered = false
                step("services")
                if (!g.discoverServices()) fail(g, "can't discover services")
            } else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
                fail(g, if (status == 0) "disconnected" else "connection lost ($status)")
            }
        }.let {}

        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) = main.post {
            if (g != gatt || setupStep != "services") return@post
            val svc = if (status == BluetoothGatt.GATT_SUCCESS) g.getService(SERVICE) else null
            val req = svc?.getCharacteristic(REQUEST)
            if (req == null || svc?.getCharacteristic(EVENT) == null) {
                /* Android's copy of the services is wrong (an earlier discovery that broke off
                 * leaves an empty one, answered at once): forget it and read them from the T2
                 * link, on this connection; closing would cancel that discovery */
                if (!rediscovered) {
                    rediscovered = true
                    Log.w(TAG, "services: status $status, Gen4 service ${if (svc == null) "missing" else "incomplete"}: reading them again")
                    refreshCache(g)
                    step("services")
                    main.postDelayed({ if (g == gatt && setupStep == "services" && !g.discoverServices()) fail(g, "can't discover services") }, 500)
                    return@post
                }
                refreshCache(g)
                return@post fail(g, if (status != BluetoothGatt.GATT_SUCCESS) "services not found ($status)"
                                    else "not a T2 link (no Gen4 service)")
            }
            reqChar = req
            step("MTU")
            if (!g.requestMtu(WANT_MTU)) subscribe(g)
        }.let {}

        override fun onMtuChanged(g: BluetoothGatt, value: Int, status: Int) = main.post {
            if (g != gatt || setupStep != "MTU") return@post
            if (status == BluetoothGatt.GATT_SUCCESS) mtu = value
            subscribe(g)
        }.let {}

        override fun onDescriptorWrite(g: BluetoothGatt, d: BluetoothGattDescriptor, status: Int) = main.post {
            if (g != gatt || setupStep != "notifications") return@post
            step("")
            if (status != BluetoothGatt.GATT_SUCCESS) return@post fail(g, "notifications refused ($status)")
            Log.i(TAG, "open: $address mtu $mtu")
            // only now, with the set-up done (nothing else in flight while it runs): balanced,
            // 30-50 ms. The values come 5 times a second; the T2 link asks for 45-60 ms itself and shares its radio with WiFi (the Batrium) in between. A firmware
            // update gets a fast interval from the T2 link for its duration.
            g.requestConnectionPriority(BluetoothGatt.CONNECTION_PRIORITY_BALANCED)
            report("open")
        }.let {}

        override fun onCharacteristicWrite(g: BluetoothGatt, c: BluetoothGattCharacteristic, status: Int) = main.post {
            if (g != gatt) return@post
            val id = pendingWrite
            if (id < 0) return@post
            if (status != BluetoothGatt.GATT_SUCCESS) { retryOrFail(status); return@post }
            pendingWrite = -1
            pendingData = null
            call("onWrite", "$id, true, 0")
        }.let {}

        // Android 13+: value passed in; earlier: read from the characteristic.
        override fun onCharacteristicChanged(g: BluetoothGatt, c: BluetoothGattCharacteristic, value: ByteArray) {
            if (c.uuid == EVENT) deliver(value)
        }

        @Deprecated("Android 12 and earlier")
        override fun onCharacteristicChanged(g: BluetoothGatt, c: BluetoothGattCharacteristic) {
            @Suppress("DEPRECATION")
            if (Build.VERSION.SDK_INT < 33 && c.uuid == EVENT) deliver(c.value ?: return)
        }
    }

    private fun deliver(value: ByteArray) {
        val b64 = Base64.encodeToString(value, Base64.NO_WRAP)
        call("onData", "'$b64'")
    }

    fun shutdown() {
        stopScan()
        closeGatt()
        try { ctx.unregisterReceiver(pairing) } catch (_: Exception) {}
        try { ctx.unregisterReceiver(bonding) } catch (_: Exception) {}
        try { ctx.unregisterReceiver(adapterState) } catch (_: Exception) {}
    }
}
