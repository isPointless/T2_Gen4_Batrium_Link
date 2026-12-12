# Gen4 link data protocol, version 1 (with the battery and view additions)

How a client (website, app, display) talks to a Gen4 link device. It covers:
- reading the signal catalog and the nodes on the bus;
- choosing nodes, signals and poll periods;
- changing settings;
- receiving live values, faults and state changes.

The protocol doesn't depend on BLE; BLE is the transport used today.

**Implementations:**

| Where | File |
|---|---|
| C (device and C clients) | [`components/gen4proto`](components/gen4proto) |
| JavaScript (web, app) | [`clients/js/gen4link.js`](clients/js/gen4link.js) |
| ESP32 client (NimBLE central) | [`clients/esp32/gen4link_client`](clients/esp32/gen4link_client), example in [`clients/esp32/example`](clients/esp32/example) |

Both codecs are tested against the same golden vectors ([`clients/js/test/vectors.txt`](clients/js/test/vectors.txt)).

## BLE transport

| | UUID | Properties |
|---|---|---|
| Service | `7a3c0001-5d0e-4b8f-9b6a-2f6c1e4d8a10` | advertised |
| Request | `7a3c0002-5d0e-4b8f-9b6a-2f6c1e4d8a10` | write, write without response |
| Event | `7a3c0003-5d0e-4b8f-9b6a-2f6c1e4d8a10` | notify |

- **Advertising:** the device advertises the service UUID, with its name (`Gen4Link-XXXX`,
  from its Bluetooth address) in the scan response.
- **Clients:** up to 3 at once, e.g. a display and a phone.
- **Subscribing:** enable notifications on *Event* to receive anything, including the
  answers to requests.
- **Passkey:** writing requests always needs pairing: LE Secure Connections, MITM,
  bonded. The client enters the 6-digit passkey (setting `blepin`, default 654321; it
  can't be switched off: 0 means passkey 000000). Events and answers are only sent to
  paired connections, checked for every fragment (since 1.3.8: a client that leaves frees
  its connection handle for the next connection, which may not be paired). A connection that isn't paired within 60 s is closed, and when all 3
  connections are taken, the oldest unpaired one is closed to make room.
- **MTU:** the device prefers 247. Fragments make any MTU work, including the default 23.
- **Connection interval (since 1.5.0):** at a client's first request the device asks for
  45–60 ms (the radio is shared with WiFi; values come at most 5 times a second), during a
  firmware update for 7.5–15 ms. BMS events come at most twice a second.

## Fragments

Every BLE write or notification carries one fragment:

```
byte 0     bit 7  FINAL   last fragment of a message
           bit 6  FIRST   first fragment of a message
           bits 0-5       sequence number, +1 per fragment, per direction and connection (wraps 63 -> 0)
byte 1..   part of the message
```

- **Size:** at most ATT MTU − 3 bytes, header included. A short message is one fragment
  with FIRST and FINAL both set.
- **Receiver:** FIRST starts a new message; FINAL completes it.
- **Gaps:** a sequence gap, or a fragment without FIRST while no message is open, drops
  that message only.
- **Message size:** at most 1024 bytes.

## Messages

All integers are little-endian. `f32` is IEEE-754 single precision. `str` is a u8 length
followed by that many UTF-8 bytes (no terminator).

A message is a type byte followed by its fields. **Decoders ignore bytes after the
fields they know**, so later versions can append fields.

### Requests (client → device)

Every request is `type, u8 request id, fields`. The device handles requests one at a
time and answers each one:
1. first the data messages it asked for, sent only to that client;
2. then `RESULT` with the same request id.

Send one request at a time, and wait for its `RESULT` (5 s is a safe timeout).

| Type | Request | Fields | Answer before RESULT |
|---|---|---|---|
| `0x81` | INFO | – | INFO |
| `0x82` | CATALOG | – | SIGNAL × n |
| `0x83` | NODES | – | NODE × n (every node heard, and every configured node) |
| `0x84` | SELECTION | u8 node (0 = all configured) | SELECTION × n |
| `0x85` | SETTINGS | – | SETTINGS |
| `0x86` | NODE_ADD | u8 node (1..127) | – |
| `0x87` | NODE_DEL | u8 node | – |
| `0x88` | SIG_SET | u8 node, u8 signal, u32 period ms (5..3600000) | – (adds, or changes the period) |
| `0x89` | SIG_DEL | u8 node, u8 signal | – |
| `0x8A` | SIG_CLEAR | u8 node | – |
| `0x8B` | SET | u8 setting, u32 value | – |
| `0x8C` | MON_RESET | u8 node (0 = all) | – (poll afresh: retry n/a and suspended signals, clear counters) |
| `0x8D` | FAULTS | u8 node | FAULTS |
| `0x8E` | RESYNC | u8 node, u32 ms (0 or ≥ 1000) | – (re-read the fault list periodically) |
| `0x8F` | SUBSCRIBE | u8 mask | – (which events this client gets) |
| `0x90` | BMS | – | BMS |
| `0x91` | VIEW | u8 node, u8 n, n × { u8 signal, u32 period ms (5..3600000) } | – (see [Views](#views)) |
| `0x92` | VIEW_END | u8 node (0 = all) | – (back to the stored selection) |
| `0x93` | OTA_BEGIN | u32 image size | – (start a firmware update; see "Firmware update") |
| `0x94` | OTA_DATA | u32 offset, u16 n, n bytes (n ≤ 960) | – (the next part of the image, in order) |
| `0x95` | OTA_END | – | – (status 9: checked, restarting; status 10 + text: refused) |
| `0x96` | OTA_ABORT | – | – |

- **Saving:** every change (NODE_ADD … RESYNC, except MON_RESET) is saved to flash before
  `RESULT`.
- **Flash budget:** requests that write the flash (node and signal changes, RESYNC, a SET
  that changes a value, the last part of LAYOUT_PUT, NAME) may come 30 at once, then one
  per 20 s; beyond that BUSY (6), "too many changes", and nothing is changed. This keeps
  a client that floods changes from wearing out the flash.
- **Other clients:** after a change, all clients get `EVENT config`, so they can reload.
- **Signals** are identified by their index in the CATALOG of the device you're connected
  to. Use the `key` to match signals across devices or firmware versions.

### Device messages

| Type | Message | Fields |
|---|---|---|
| `0x01` | INFO | u8 protocol version, u8 signals, u8 max nodes, u8 max signals per node, u8 flags (bit 0: boot delay active, listening only), u32 uptime ms, str firmware, str board |
| `0x02` | SIGNAL | u8 signal, u16 OD index, u8 sub-index, u8 flags (bit 0: signed), u8 group, f32 scale, str key, str name, str unit, str group name |
| `0x03` | NODE | u8 id, u8 flags, u8 identification, u8 NMT state (0xFF: none), u8 heard by, u32 vendor, u32 product code, u32 revision, u32 ms since last heard (0xFFFFFFFF: never), str software version |
| `0x04` | SELECTION | u8 node, u32 fault resync ms, u8 n, n × { u8 signal, u8 state, u32 period ms }, u8 flags (bit 0: a view is active; added later: absent = 0) |
| `0x05` | SETTINGS | u8 n, n × { u8 setting, u32 value } |
| `0x06` | SAMPLES | u8 node, u32 device time ms, u8 n, n × { u8 signal, u8 status, f32 value } |
| `0x07` | FAULTS | u8 node, u8 n, n × u16 fault id |
| `0x08` | EMCY | u8 node, u8 kind (0 set, 1 cleared, 2 all cleared), u16 fault id, u16 CANopen error code, u8 error register, 3 × u8 data |
| `0x09` | EVENT | u8 kind, u8 node |
| `0x0A` | RESULT | u8 request id, u8 status, str text (may be empty) |
| `0x0B` | BMS | u8 flags (bit 0: present, bit 1: base address detected), u8 have (bits: 0 version, 1 cells, 2 temps, 3 bypass, 4 shunt, 5 state, 6 targets, 7 control flags), u32 base address, u32 ms since the last frame (0xFFFFFFFF: never), f32 voltage V, f32 current A (+ = charge), f32 power W (V × A), f32 SoC %, f32 SoH %, f32 remaining Ah, f32 capacity Ah, u16 cell min / max / avg mV, u8 min cell #, u8 max cell #, i8 temp min / max / avg °C, u8 min temp #, u8 max temp #, u8 cells in bypass, 6 × u8 control flags (critical, charge, discharge, heat, cool, balance; see the WatchMon document), u16 hardware version, u16 firmware version, u32 serial; then, added later as one 17-byte block (absent = all 0): u8 protocol (0 unknown, 1 WatchMon CAN v1.4, 2 Native 2.0, 3 WiFi), u8 have2 (values that exist in that protocol: 0 avg cell, 1 avg temp, 2 SoH, 3 shunt temp, 4 time to full / empty, 5 warning flags, 6 supervisor, 7 capacity), i8 shunt temp °C, i8 ambient temp °C, u16 minutes to full, u16 minutes to empty, 2 × u8 critical monitor flags, 3 × u8 warning (relay flags, monitor flags 1, 2), f32 WatchMon supply V (see the v1.4 document for the flag bits); then, added in version 1.2 as a second 23-byte block (absent = all 0): u8 charger flags (bit 0: the charger's status 0x18FF50E5 heard recently, bit 1: the BMS's command 0x1806E5F4 heard recently), u32 ms since the charger's last status (0xFFFFFFFF: never), f32 charger output V, f32 output A (+ = into the battery), u8 charger status (bit 0 hardware failure, 1 over temperature, 2 input voltage wrong, 3 battery not connected, 4 no command from the BMS), f32 max V allowed by the BMS, f32 max A, u8 BMS command (0 charge, 1 stop) |

**NODE fields:**
- **flags:** `0x01` heard, `0x02` alive (heard within `alive` ms), `0x04` configured,
  `0x08` online (configured, alive and a Gen4, so polled).
- **identification:** 0 unknown, 1 identifying, 2 Gen4, 3 other, 4 no answer.
- **heard by:** `0x01` heartbeat, `0x02` EMCY, `0x04` SDO.

**Sample status** (also the SELECTION state):

| Value | Meaning | SAMPLES value |
|---|---|---|
| 0 | ok | the scaled value |
| 1 | n/a: the controller doesn't have this object | 0 |
| 2 | timeout | 0 |
| 3 | abort | 0 |
| 4 | error | 0 |

- **Suspended flag:** bit 7 is set while the signal is suspended (it failed `fails` times
  in a row, and is now read every `retry` ms).
- **Failed reads:** keep showing the last good value, marked stale.

**Events** (`EVENT` kind):

| Kind | Name | Meaning |
|---|---|---|
| 1 | online | the node is polled |
| 2 | offline | the node is no longer heard |
| 3 | ready | the boot delay is over: identification and polling start |
| 4 | sleep | the device goes to deep sleep: the connection will drop |
| 5 | config | the configuration changed (any client or the console): reload SELECTION / SETTINGS |
| 6 | layout | a new display layout was stored (since 1.3.6): reload it with LAYOUT_GET |

**Status** (`RESULT`):

| Value | Meaning |
|---|---|
| 0 | ok |
| 1 | bad request |
| 2 | unknown node (not configured) |
| 3 | unknown signal |
| 4 | no room (8 nodes, 32 signals per node) |
| 5 | value out of range |
| 6 | busy |
| 7 | storing failed |
| 8 | unknown setting |
| 9 | ok, the device restarts now (bit rate changed, firmware updated) |
| 10 | firmware update failed (the RESULT text says why) |

### Events (device → every subscribed client)

| Message | When | SUBSCRIBE bit |
|---|---|---|
| SAMPLES | a node's due signals were read: one message per node per poll batch, so at most one per fastest period | `0x01` |
| FAULTS | a node's active-fault set changed | `0x02` |
| EMCY | a fault was set / cleared on the bus (any node) | `0x02` |
| NODE | a node was heard for the first time, identified, or went online / offline | `0x04` |
| EVENT | see above; kind 6 (since 1.3.6): a new display layout was stored | `0x04` |
| BMS | battery state: at most 2 per second when it changes (4 before 1.5.0), and every 2 s | `0x08` |

All classes are on after connecting. A display that only shows values can send
`SUBSCRIBE 0x01`.

## Views

A view is a temporary polling set for one node, e.g. while a display shows that node's
details. `VIEW` replaces what the node polls by exactly the listed signals at the listed
periods. An empty list pauses the node.

- **Not configuration:** views are never saved, and don't change the stored selection
  (`SELECTION` still lists it, with flags bit 0 set).
- **End:** `VIEW_END` brings back the stored selection, and so does disconnecting: the
  device ends the views a client set when that client goes.
- **Two clients:** if two clients set a view on the same node, the last one wins.

Typical use: on every screen change, send one `VIEW` per node, fast for the node on
display, slow for the others.

## Settings

The same settings as the console, with the same ranges. Each is saved at once.

| Id | Name | Default | Range | Meaning |
|---|---|---|---|---|
| 1 | can | 250 | 20, 50, 100, 125, 250, 500, 800, 1000 | CAN bit rate in kbit/s; the device restarts (status 9) |
| 2 | timeout | 50 | 10–60000 | SDO timeout, ms |
| 3 | alive | 1500 | 200–60000 | a node is offline after this many ms without a frame |
| 4 | probe | 2000 | 0, 100–600000 | probe an absent configured node every ms; 0 = never |
| 5 | ident | 6 | 1–255 | identification attempts of a node that doesn't answer |
| 6 | fails | 3 | 1–100 | failures in a row before a signal is suspended |
| 7 | retry | 30000 | 1000–3600000 | a suspended signal is read every ms |
| 8 | faultlist | 1 | 0–1 | read the fault list (0x5300) when a node comes online; 0 = nothing is ever written to a controller |
| 9 | sleep | 1 | 0–1 | deep sleep when the bus is silent |
| 10 | sleepidle | 60 | 5–86400 | seconds of a silent bus before deep sleep |
| 11 | bootdelay | 10 | 0–30 | seconds after a start or wake-up during which the device only listens; also the wait after a controller's boot-up message before it is identified (since 1.3.6; was 0–600) |
| 12 | bmskbit | 500 | 125, 250, 500, 1000 | battery CAN bus (CAN A) bit rate; the device restarts (status 9) |
| 13 | bmsbase | 0 | 0, 1–0x1FFFFFF8 | Batrium base address; 0 = detect it; the device restarts (status 9) |
| 14 | quiet | 1 | 0–1 | send nothing on the thruster bus while no client (BLE, USB console) listens |
| 15 | bmswake | 120 | 0, 10–3600 | s awake after the battery bus woke the device; 0 = it doesn't wake it |
| 16 | chgcheck | 5 | 0, 1–1440 | charger check: asleep (and the battery bus can't wake it), wake every … min and listen for the charger; 0 = never |
| 17 | pdo | 1 | 0–1 | read the controllers' TPDO set-ups when they come online; values from PDOs that arrive are not polled |
| 18 | chglisten | 5 | 2–120 | charger check: listen this many s, then sleep again unless the charger or the thrusters were heard |
| 19 | sleepconn | 0 | 0–1 | 1 = deep sleep also while a client is connected |
| 21–24 | vickey0–vickey3 | 0 | 32 bits each | the 12 V charger's (Victron) Instant Readout key, 16 bytes, bytes 0–3 … 12–15 big-endian; all 0 = off |
| 25 | chgbus | 0 | 0–1 | the TC charger's bus: 0 = CAN A (with the Batrium; listen only), 1 = CAN B (with the Gen4s; the device commands it, no charger-check wake-ups) |
| 26 | chgv | 0 | 0, 1–10000 | charge voltage, 0.1 V, when the Batrium sends no TC command; 0 = not set (no charging) |
| 27 | chga | 0 | 0, 1–3000 | charge current, 0.1 A; 0 = not set |
| 28 | chglowa | 0 | 0, 1–3000 | low-current mode current, 0.1 A; 0 = off |
| 29 | chglowmv | 0 | 0, 2000–5000 | low-current mode from this highest cell voltage on, mV; 0 = off |
| 30 | spoof | 0 | 0–1 | 1 = made-up charger statuses on CAN A until the charger charges: charger on CAN B, while the Batrium's charge flags say on; charger on CAN A (Elcon set-up), in bursts (35–37) while the charger is heard at 0 A and the Batrium's command says charge |
| 31 | spoofv | 0 | 0, 1–10000 | its voltage, 0.1 V; 0 = the shunt's voltage |
| 32 | spoofa | 10 | 1–3000 | its current, 0.1 A |
| 33 | chgon | 5 | 1–255 | the Batrium charge flag values meaning "charging on", bit n = value n (5: values 0 and 2) |
| 34 | blelock | 0 | 0–1 | hardware settings locked (since 1.3.6): CAN bit rates, Batrium base address, charger settings 25–33 and 35–37, WiFi (38, WIFI_SET), the spoof test (0x97), the sleep settings (9, 10, 15, 16, 18, 19), the PIN (20) and NAME (0x9A) give BUSY (6) "locked"; since 1.3.7 also older firmware (see "Firmware update"). A client can set 1; 0 only over USB (console, web flasher) |
| 35 | spoofn | 3 | 1–5 | charger on CAN A: made-up statuses per burst, one a second (since 1.5.0) |
| 36 | spoofpause | 60 | 10–3600 | … s between bursts while the charger still gives no current |
| 37 | spooftries | 5 | 1–20 | … bursts while the charger stays; new tries once it charged, or when it comes back |
| 38 | wifi | 1 | 0–1 | WiFi for the Batrium's data while the thrusters, the charger or a client is there (see "WiFi") |
| 20 | blepin | 654321 | 0–999999 | BLE pairing passkey (6 digits; always required); the device restarts (status 9) and forgets all pairings |

A client can only read and change the passkey once it is connected and paired. The clients
ask for a new passkey when they find the default one. Setting 16 was `bmsperiod` (wake-up only while the battery bus was busy)
before 1.3.0.

**Saving:** a client should send a changed setting only when the user saves it, and confirm
it by the value in the SETTINGS message that follows (the JS client's `set()` refreshes the
settings). For a setting that restarts the device, confirm it after reconnecting.

## A typical client

1. **Connect:** connect and enable notifications on *Event*.
2. **Load:**
   - `INFO`; while flags bit 0 is set, show "waiting for the controllers";
   - `CATALOG`: keep key, name, unit and scale per signal;
   - `SETTINGS`, `NODES`, `SELECTION 0`.
3. **Configure:**
   - list the nodes. A Gen4 that is alive but not configured can be added (`NODE_ADD`);
     you can also add a node ID that isn't on the bus yet;
   - per node, choose signals and periods (`SIG_SET`);
   - show the overview from `SELECTION`.
4. **Display:** show `SAMPLES` as they arrive. On `EVENT config`, reload `SELECTION`.
5. **Reconnect:** on disconnect (or after `EVENT sleep`), reconnect and go back to step 2.
   The device keeps polling its stored selection whether or not a client is connected.

## Versioning

- **New fields** are only appended to existing messages.
- **New message types and settings** may be added; ignore types you don't know.
- **INFO's protocol version** changes only for incompatible changes.

## Firmware update

A client sends a new firmware image (the `firmware.bin` of a build) in order:

1. **`OTA_BEGIN`** with its size. The device prepares its other app slot.
2. **`OTA_DATA`** with the image in parts of at most 960 bytes, each at its offset.
   - Every part is answered; send the next one after the answer.
   - A part sent again (its answer was lost) is accepted without being written twice.
3. **`OTA_END`.** The device checks the image (format, checksum, SHA-256, that it is
   firmware of this project) and makes it the boot image. It then answers status 9 and
   restarts.
   - A refused image gets status 10, with the reason as text.
   - The device keeps its current firmware.
   - **Rollback limit (since 1.3.6):** an image older than the version the device ran
     before its newest one is refused ("older than x.y.z (rollback limit)"). One step back
     works, further back not. A USB flash is not limited.
   - **Locked (since 1.3.7):** while setting 34 (`blelock`) is 1, an image older than the
     running firmware is refused ("locked: older firmware only over USB"): already at the
     first OTA_DATA (from the image's version), and again at OTA_END. An older version may
     not have the lock and would undo it. Newer firmware is accepted.

`OTA_ABORT`, or the client disconnecting, ends an update. Only one client at a time can
update. Since 1.3.8 an image that is refused, or an update ended after its first data, is
erased (its first sector), so that a fall-back can't start it. The slot's previous firmware
is overwritten from the first OTA_DATA on.

**Falling back:** a new firmware that doesn't confirm itself (it does so after running
30 s) is replaced by the previous one at the next start.

**Speed:** the fragments of an `OTA_DATA` may go as writes without response (since 1.5.3);
its `RESULT` acknowledges the whole part, and a part without one is sent again (the device takes
a part it already has without writing it twice). With a 15 ms connection interval and a
247-byte MTU: about 12 kB/s, a 1.25 MB image in 100 s (measured; with a response to every
fragment about 5 kB/s). `gen4link.js`: `updateFirmware(bytes, onProgress)`.


## BMS message: the 12 V charger block (since 1.3.2)

Appended after the charger block, 16 bytes; absent from older devices (decoders take it
only when all 16 bytes are there):

| Bytes | Field | Meaning |
|---|---|---|
| 1 | vic_flags | 1 = heard within the last 10 s |
| 4 | vic_age_ms | since its last advertisement; 0xFFFFFFFF never |
| 1 | vic_state | Victron charge state (0 off, 3 bulk, 4 absorption, 5 float, 6 storage, …) |
| 1 | vic_error | Victron error code, 0 = none |
| 4 | vic_v | output 1 voltage, float32; NaN unknown |
| 4 | vic_a | output 1 current, float32; NaN unknown |
| 1 | vic_temp | °C, int8; 127 unknown |

The T2 link reads the charger's Instant Readout advertisements (Bluetooth LE, receive only,
AES-128-CTR with the key of settings 21–24), only while the TC charger is heard.

## BMS message: the charger control block (since 1.3.4)

Appended after the 12 V charger block, 11 bytes; absent from older devices:

| Bytes | Field | Meaning |
|---|---|---|
| 1 | ctl_flags | 0x01 the charger is on CAN B (commanded); 0x02 the Batrium allows charging; 0x04 commanding charge; 0x08 low-current mode; 0x10 sending a made-up status to the Batrium; 0x20 the command comes from the Batrium's own TC command |
| 1 | ctl_why | why it doesn't charge: 0 charging (or charger on CAN A), 1 no Batrium flags or command, 2 the Batrium's flags say off, 3 no voltage / current set, 4 the Batrium's command says stop |
| 1 | ctl_charge_flags | the Batrium's charge control flags byte, raw |
| 4 | ctl_v | the commanded voltage, float32 |
| 4 | ctl_a | the commanded current, float32 (0 while stopped) |

0x40 in ctl_flags: a spoof test is running (request 0x97). 0x80 (since 1.5.0): pausing between
spoof bursts.

## BMS message: block 5, spoof bursts and WiFi (since 1.5.0)

Appended after the charger control block, 4 bytes; absent from older devices:

| Bytes | Field | Meaning |
|---|---|---|
| 1 | ctl_bursts | spoof bursts sent while this charger is there (charger on CAN A) |
| 1 | wifi_flags | 0x01 WiFi wanted now, 0x02 its radio on, 0x04 joined a network |
| 1 | wifi_rssi | dBm, int8; 0 when not joined |
| 1 | wifi_slot | the network joined, 1–3; 0 none |

The BMS message's protocol byte is 3 when the battery data comes over WiFi.

## WiFi (since 1.5.0)

The WatchMon broadcasts its telemetry over WiFi; the T2 link reads it while the Batrium's CAN
port runs its Elcon charger profile. The T2 link only receives, only from the WatchMon, sends
nothing to it, and never acts on the WiFi data (charger control takes CAN data only).

| Code | Name | Payload | Answer |
|---|---|---|---|
| `0x9B` | WIFI_GET | – | WIFI |
| `0x9C` | WIFI_SET | u8 slot (1–3), str SSID (1–32 bytes; empty deletes the slot), str password (empty: an open network, else 8–64 bytes) | – |
| `0x0D` | WIFI (device message) | u8 flags (as wifi_flags), i8 RSSI dBm, u8 slot joined (0 none), 4 × u8 IP address, u32 packets received, u32 decoded, str status, u8 n (3), n × { str SSID (empty: slot unused), u8 flags (0x01 a password is saved) } | |

- **Passwords never leave the device:** WIFI lists the names only.
- **WIFI_SET** is refused (BUSY, "locked") while setting 34 (`blelock`) is 1, counts against the
  flash budget, and is answered RANGE with a reason for a bad slot, name or password. A
  longer SSID or password than allowed is refused, never cut. Every client then gets EVENT
  config.
- **Older devices** answer BAD_REQUEST (1).

See settings 25–33 and `shared/components/batrium/include/chgctl.h`.

## Request 0x97: spoof test (since 1.3.4)

`[0x97, request id, u32 seconds]`: 1–60 s (more is cut to 60), 0 = stop. The made-up charger
status (settings 31–32) goes to the Batrium on CAN A every second, to see whether it closes its
"remote charger running" relay (it only does when charging is allowed). Whenever no charger is
heard on either bus, whatever the charger bus setting or the Batrium's flags (also a Batrium in
its Elcon profile); it ends early when a charger is heard. Otherwise BUSY (6) with the reason as
the result's text.

## Display layout and boat name (since 1.3.6)

The display's cards are stored on the device, so every client that connects shows the
same. The device keeps them as text (JSON) and only checks their form; the clients check
the content.

| Code | Name | Payload | Answer |
|---|---|---|---|
| `0x98` | LAYOUT_GET | – | LAYOUT × n (none: nothing stored) |
| `0x99` | LAYOUT_PUT | u16 total, u16 offset, u16 n, n bytes (n ≤ 900) | – (parts in order, offset 0 first; total 0 deletes) |
| `0x9A` | NAME | str boat name | – (advertised as `Gen4Link_<name>` at once; empty: `Gen4Link-XXXX`) |
| `0x0C` | LAYOUT (device message) | u16 total, u16 offset, u16 n, n bytes | |

- **Limits:** at most 3072 bytes; printable text that starts with `{` and ends with `}`;
  otherwise RANGE (5) with the reason as text. The flash is written only when the layout
  changed, at most once a second (BUSY, 6, otherwise), and only while enough of it stays
  free for the pairings and settings (STORAGE, 7, otherwise).
- **Event:** when a layout is stored, every client gets `EVENT` kind 6 (layout) and loads it.
- **Name:** 0–20 of A–Z a–z 0–9 space - _ (no space at either end).
- **Who changes it:** any paired client can; the Android app does (Display tab, and the
  name with the PIN), the website only reads it.
- **Older devices** answer BAD_REQUEST (1).

The app's layout (version 1):
`{"v":1,"boatName":"…","cards":[{"type":"node","id":1,"name":"BOW THRUSTER","size":1,"mark":"…","bars":true,"invert":false,"fields":[{"k":"rpm","big":1,"ms":200},…]},…]}`.
Card types `node`, `battery`, `charger`, `efficiency`; at most 3 node cards; field keys as in
the app (`NF`, `BF`, `CF`, `EF` in `app/base.js`). The efficiency card also has `"charging"`
(shown while charging) and `"avgS"` (energy per distance averaged over 10, 15, 20, 30, 45,
60, 90 or 120 s; other values mean 60).

**App (since 1.3.8):** a layout the T2 link didn't store (busy, another client sending, the
connection gone) stays pending on the tablet: it is sent again after 5 s, 10 s, ... (at most
every minute) and on connecting, and the T2 link's older one doesn't replace it meanwhile.

