# Function guide

How the two parts of the system work, and how to use them:

1. **T2 link**: a LilyGO T-2Can FD (ESP32-S3) on the boat. It reads the thrusters, the
   battery and the charger, and sends everything over Bluetooth LE.
2. **Gen4 Boat app**: an Android app on the Samsung Galaxy Tab Active3. It shows the boat,
   with cards you set up yourself, and the T2 link's settings. It also updates itself and
   the T2 link. A website version (view only) runs in Chrome, Edge or Bluefy.

Installing it step by step: [README.md](README.md).

```
 Gen4 main thruster (node 2) ─┐
                              ├─ CAN B, 250 kbit/s ──┐
 Gen4 bow thruster  (node 3) ─┘                      │
                                                     T2 link ── Bluetooth LE ── tablet (app)
 Batrium WatchMon ────────────┐                      │
                              ├─ CAN A ──────────────┘
 TC (Elcon) charger ──────────┘
```

---

## Part 1: the T2 link

### What it does

- **Thrusters (CAN B):**
  - finds the Gen4 controllers by their heartbeat and identifies them;
  - reads their values (speed, torque, currents, voltages, temperatures, cutbacks,
    status). Values the controllers already send in **PDOs** are taken from those
    PDOs; the rest is read with CANopen SDO, each value at its own rate;
  - reads each controller's active faults when it comes online, then follows its
    EMCY messages.
- **Battery bus (CAN A):**
  - **Batrium WatchMon:** finds out which protocol it uses (WatchMon CAN v1.4 or Native
    2.0) and, for Native 2.0, its base address;
  - **TC charger:** its status (output voltage and current, faults) and the BMS's
    command to it (allowed voltage and current, charge / stop).
  - It only listens on this bus and never sends.
- **Bluetooth LE:** up to 3 apps at a time.
- **Quiet:** while no app is connected (and no computer on USB), it sends nothing at all
  on the thruster bus.
- **Sleep:** deep sleep when the thrusters' bus has been quiet for a while. Thruster
  traffic wakes it, and so can the battery bus or a timer.
- **Updates:** its firmware can be updated from the app, over Bluetooth.

### Safety: what it may send to a controller

The T2 reads; it never drives or configures a controller. This is enforced in the
firmware itself (`shared/components/gen4core/gen4_safety.c`), hard-coded, so no setting,
console command or Bluetooth request can change it:

- **Writes:** only to two objects, both selectors of a read-only list:
  - 0x5300,2: which entry of the fault list to read next;
  - 0x5610,1: which fault's name to read (console `fault <id> ctrl`).

  Any other write is refused before it is queued (error "Refused: the T2 link doesn't
  write this object"): no parameters, no controlword, no login (0x5000), no SDO-server
  set-up. `faultlist off` stops even the fault-list index write; faults then come from
  EMCY messages only.
- **Frames:** a second, independent check on every frame the T2 sends on the thruster
  bus: only SDO requests (identifiers 0x600–0x6FF, standard, not RTR). Of those only reads
  (upload), aborts, and expedited writes to the two objects above. So it never sends NMT
  (start / stop / reset), SYNC, TIME, EMCY, PDOs or heartbeats, whatever code produced the
  frame.
- **Battery bus and the charger:** the T2 sends nothing for the charger unless it is set
  to be on CAN B (setting `chgbus 1`, below). Then exactly one frame per bus, each checked
  where it is sent (`tc_tx_ok_*` in `tc_charger.c`), whatever code built it:
  - CAN B: only the TC charger's command, 0x1806E5F4 (extended identifier). It goes
    through its own send function, not through the controllers' check above, which is not
    widened: SDO requests stay the only frames the controllers can get from the T2. The
    Gen4s use 11-bit identifiers only and don't act on 29-bit frames.
  - CAN A: only a charger status, 0x18FF50E5 (the charger's own, passed on, or the
    made-up one), for the Batrium.
- **Bluetooth:** the protocol has no request that reads or writes a controller's objects
  directly; an app only chooses which known values are polled, at most every 200 ms.
- **Listen-only first:** after every start and wake-up, CAN B is listen-only: the T2
  doesn't acknowledge, send or signal errors. It goes to normal mode after 2 valid frames,
  i.e. once the bit rate is proven right. At a wrong bit rate it stays silent instead of
  destroying the controllers' frames with error flags. In normal mode, if it is error
  passive or bus-off and hasn't received a valid frame for 3 s, it goes back to
  listen-only (`can` shows `listen-only` and a `silenced` count).
- **Paced:** the T2's own SDO requests are limited to about 20 % of the bus (with their
  answers), whatever the apps ask for (`paced` in `can` counts the held-back ones). SDO
  requests rank above heartbeats on the bus, so this keeps the heartbeats on time.
- **Lock:** the hardware settings can be locked: the CAN bit rates, the Batrium base
  address, all charger settings (and the spoof test), the sleep settings (a T2 link kept
  awake drains the battery), the Bluetooth PIN and the boat name can then not be changed
  over Bluetooth, and no firmware older than the running one is installed over Bluetooth
  (an older version may not have the lock; newer still works) ("locked: change it over USB"). The app can lock
  (Settings → Advanced → Lock, with a confirmation that lists them; setting `blelock` 1), but
  never unlock: only USB does (`ble lock off` or `blelock 0` in the console, or "Settings
  lock" on the flasher page). Locked rows are greyed out in the app; a tap says why. Off by
  default; the Victron key, the controllers, polling and the display stay changeable.
- **Flash budget:** changes from Bluetooth that write the flash may come 30 at once, then
  one per 20 s ("too many changes"), so a client can't wear out the settings' flash.
  Connections that don't pair within 60 s are closed and don't keep the T2 awake; an
  update that gets no data for 30 s is given up.
- **Console:** the bench commands `write`, `login`, `logout` and `sdo setup` are gone. The
  dev kit's PC tools are separate programs for the bench and not bound by this.

### Connectors

| T-2Can connector | Controller | Connect to | Default bit rate |
|---|---|---|---|
| **CAN B** | ESP32-S3's own CAN controller (TWAI, GPIO7 TX / GPIO6 RX) | thrusters | 250 kbit/s |
| **CAN A** | MCP2518FD on SPI, 40 MHz (older T-2Can: MCP2515, found by itself) | Batrium + charger | 500 kbit/s |

- **Gen4s on B, battery bus on A:** this is the right split.
  - The thrusters need a controller that also sends (SDO reads); the battery bus is
    listen-only.
  - B's receive line can wake the ESP32 directly.
  - A's controller can wake it too: in its sleep mode it pulls its interrupt line
    (GPIO8) low on bus activity.
- **Termination:** both connectors have a 120 Ω terminating resistor on the board (RZ1,
  RZ2 in LilyGO's schematic), fixed: it can't be switched off. The T2 link therefore has
  to sit at one end of each bus, in place of the terminator that was there. Without
  proper termination at both ends of a bus, or with a third terminator, you get errors
  (`can` shows `bus-err`, REC, TEC). Check with everything off: about 60 Ω between CAN H
  and CAN L is right, about 40 Ω means one terminator too many.
- **Power:** USB-C, or 12–24 V on the screw terminal.
- **Batrium and charger on one bus:** they must use the same bit rate. The WatchMon's
  default is 500 kbit/s, the TC charger's standard 250 kbit/s (125 / 500 to order). Set
  CAN A to match with `bmskbit`.

### Starting up

1. **Listen only.** After power-on or a wake-up it only listens for 10 s (`bootdelay`,
   0–30 s), so the controllers can start first. The same wait applies to one controller
   whose key is switched on while the T2 link runs: after its boot-up message it is left
   alone for `bootdelay` s, then identified. A controller that answers with errors while
   it starts is tried again (after 2 s, 10 s, …), not taken for another device.
2. **Ready.** It prints `R,<ms>,READY` and identifies the controllers it hears:
   `N,...,2,Gen4,...,0705.0015`.
3. **SDO channel.** For each configured node it checks whether the controller has an SDO
   server of its own (server 2, e.g. 0x682 / 0x6A2) and uses it if so:
   `C,...,2,0x682,0x6A2,server 2`. Otherwise it uses the default server (0x602 / 0x582).
4. **Online.** The node goes online (`S,...,2,ONLINE`).
   - Its fault list is read (`F,...`).
   - Its TPDO set-up is read (`P,...,2,1 TPDO,0x182:3`).
   - Polling starts.

The app adds nodes 2 and 3 the first time it connects. On the console: `node add 2 3`.

### PDOs: values the controllers send anyway

- **When a controller comes online**, the T2 reads the set-up of its TPDO1–8 once (about
  40 SDO reads, needing no login; nothing is written):
  - **enabled or not:** the COB-ID (0x1800+n,1; bit 31 set = disabled, skipped);
  - **how often:** the transmission type (cyclic on SYNC, or event / timer driven), the
    inhibit time and the event timer;
  - **what it carries:** the mapping (0x1A00+n).

  It stops at the first TPDO that doesn't exist. The mapping can't be learnt by listening:
  the frames only show that bytes arrive, not what they mean.
- **Only live PDOs count:** being enabled is not enough. A value is taken from a PDO only
  while its frames arrive. After a few frames the T2 knows the real interval, and stops
  polling the values the PDO carries. That holds even when it comes less often than the
  screen asked for.
- **When the PDO stops** (controller not operational, mapping changed): SDO polling of
  those values comes back by itself, within about two PDO intervals.
- **Controller goes offline:** everything is forgotten and read again when it is back.
- **Console:**
  - `pdo` shows per controller the enabled TPDOs (type, inhibit, timer, the interval
    actually seen, mapping) and the frames per default COB-ID;
  - `mon <node> list` shows per value how many came from PDOs;
  - `pdo on|off`.
- **Verified** with the simulator on the CANable (TPDO1 every 50 ms): set-up read on
  online, speed, voltage and current taken from about 700 PDOs with 2 SDO reads each, the
  rest polled.
- **Note:** on the bench controller all five TPDOs are disabled. What the boat's
  controllers send depends on how they are configured.

### Polling and views

- **Stored selection:** the signals and periods set with `mon` are stored. They are
  polled whenever no app asks for something else.
- **Views:** the app tells the T2 what each screen needs (`VIEW`). For example, on a
  thruster's details screen that thruster gets 23 values at 200–1000 ms, and the other
  only speed and current once a second.
- **200 ms minimum:** the T2 polls nothing faster than every 200 ms for an app (it slows
  faster requests down to that). Only the USB console can ask for faster, for bench work.
- **Fault list:** read when a controller comes online and each time its details screen
  opens. In between, the controller's EMCY messages (sent for every fault set or cleared)
  keep it current. `faults <node> resync <ms>` re-reads it on a timer.
  - A view is never stored. It ends when the app disconnects.
- **Unknown values:** a value the controller doesn't have is marked **n/a** and dropped.
- **Failing values:** a value that fails 3 times in a row is **suspended** and retried
  every 30 s (`fails`, `retry`).

### Quiet when nobody listens

- **When:** with `quiet` on (the default), no app connected and no computer on USB.
- **What stops:** after 5 s the T2 sends **nothing** on the thruster bus: no
  identification, polling, probes or fault-list reads.
- **What goes on:** it still listens (heartbeats, EMCY, boot-ups), and the console works.
- **Coming back:** when an app connects, it picks up where it was. `Q,<ms>,QUIET` and
  `Q,<ms>,ACTIVE` show the changes.

### Sharing the bus with DVT

- **Own SDO server:** a controller with its own SDO server keeps being polled through it
  while DVT works on the default server.
- **Default server:** on the default server, the T2 pauses that node when it sees a
  request it didn't send, and resumes after 5 s of quiet: `S,...,PAUSED` /
  `S,...,RESUMED`.

### Battery bus

- **Batrium Native 2.0:** eight frames at a base address + 0 … + 7.
  - Standard (11-bit) or extended IDs: the boat's WatchMon (base 10) sends standard IDs
    0x00A … 0x011. Both are taken; detection keeps them apart.
  - The base address is found by itself (`bmsbase 0`): +1, +4 and +7 come every
    100 ms, and the address whose +8 is *not* on the bus is the one.
  - Or set it with `bmsbase <address>` (then either ID format).
  - Set the WatchMon's CAN scaling to 1 for Native 2.0 (with 10, left from the Elcon profile,
    the capacity reads ten times too small).
- **Batrium WatchMon CAN v1.4** (fixed identifiers 0x0011xx00 / 0x0014xx00): decoded up to
  1.3.8, no longer (the boat's WatchMon speaks Native 2.0 or its Elcon profile).
- **TC charger (protocol 1000):**
  - 0x18FF50E5 from the charger: output voltage and current, status bits (hardware
    failure, over temperature, input voltage, battery not connected, no command from the
    BMS);
  - 0x1806E5F4 from the BMS: maximum voltage and current, charge / stop;
  - both every second.
- **Console:** `bms` shows everything. Once a second it prints `B,...` (battery) and
  `T,...` (charger) lines. `bms ids [reset]` lists every ID heard on CAN A (format, length,
  count, interval, last data): what a WatchMon profile or another device sends.
- **The WatchMon's CAN port runs one profile:** Native 2.0 gives the battery data but no
  charger messages; the Elcon (TC) profile (250 kbit/s, scaling 10) commands the charger, and
  then the battery data comes over WiFi (below). It ignores remote requests: in the Elcon
  profile it sends only its charger command (0x1806E5F4, every 2.2 s; stop = 0 A, control 1).

### WiFi: the Batrium's data (since 1.5.0)

The WatchMon broadcasts its telemetry over WiFi (UDP port 18542). The T2 link reads it when
CAN A carries the Elcon profile:

- **Networks:** up to three (the boat's router, the WatchMon's own network), the strongest in
  range is joined. App: Basic → WiFi; console `wifi add <1-3> <ssid> [password]`, `wifi del`.
  The passwords stay on the T2 link: nothing sends them back.
- **When:** setting `wifi` on, and thruster traffic, the TC charger or an app connected (and a
  minute after). Not on a charger check that hears nothing. Off before deep sleep.
- **What:** only what Native 2.0 has: SoC (0.01 %), pack V and A (about 3 times a second),
  cells min / max / avg, temperatures, cells in bypass, Ah, the charge / discharge / heat / cool
  states (messages 0x3F34 shunt, 0x3E33 cell stats, 0x5732 discovery; layouts from Batrium's own
  listener, github.com/Batrium/WatchMonUdpListener; see `batrium.h`). `wifi pkts` lists every type heard,
  `wifi pkt <type>` shows one in hex.
- **Locked down:** a WiFi client that only receives. One UDP socket, never sent from; packets
  only from its own subnet, and once a WatchMon packet decoded, only from that device. No TCP,
  no ping replies, no DNS or time requests, no IPv6: it sends nothing but what joining a network
  takes. It can't change anything on the WatchMon (it never sends to it), and the WiFi data
  never drives the charger control (that takes CAN data only). Changing the networks over
  Bluetooth is locked with the hardware settings.
- **Radio:** BLE and WiFi share one radio. The T2 link asks the tablet for a 45-60 ms
  connection interval (values come 5 times a second), and WiFi listens in between; the
  battery data goes to the app at most twice a second.

### The charger's relay: the Elcon set-up (charger on CAN A, the usual one)

For a Batrium whose charge contactor hangs on its expansion relay "remote charger
running": that relay only closes once a charger reports a current, and the charger can't
deliver one while the contactor is open. With the Batrium in its Elcon profile and the
charger on CAN A (`chgbus 0`), the Batrium commands the charger itself (live: its voltage,
current, charge / stop) and the T2 link only breaks that circle (`spoof 1`; app: Advanced →
Chargers, Auto):

- **When:** the charger is heard (shore power), gives no current yet, and the Batrium's
  command says charge (control 0, current above 0).
- **What:** a burst of `spoofn` made-up charger statuses (1-5, one a second; voltage: the
  Batrium's command's, or `spoofv`; current `spoofa`), then `spoofpause` s, and again while it
  still gives no current: at most `spooftries` bursts. New tries once it charged, or when the
  charger comes back. Nothing else is sent; the charger isn't commanded.
- **Wake-ups:** the charger check (`chgcheck`) finds the charger while asleep; then the T2 link
  stays awake while it talks.

### Charger control (charger on CAN B)

With the TC charger moved to CAN B (the thrusters' bus, 250 kbit/s) and the Batrium in
Native 2.0 on CAN A, the T2 link sits between them (`chgbus 1`; app: Advanced → Chargers):

- **When to charge:** while the Batrium's charge control flags byte (Native 2.0 +7, byte 1)
  has one of the values in `chgon` (default values 0 and 2, as the boat's WatchMon shows
  while charging is on; Battery → Status shows the byte raw), and its data is fresh.
- **The command** (CAN B, every second, at once on a change): the Batrium's own TC command
  if it sends one on CAN A (then the Batrium is in control, the T2 link only stops it
  early); otherwise `chgv` / `chga`. Stop (control 1) whenever charging isn't allowed or
  the Batrium is silent. The charger itself stops after 5 s without a command.
- **Low current:** from the highest cell `chglowmv` on, at most `chglowa` until charging
  stops, so the contactor doesn't open on full current (the Batrium switches its relay at
  the cutoff rather than ramping down).
- **To the Batrium** (CAN A): the charger's status as it arrives, so it sees the real
  current. With `spoof 1`, while its flags say charging is on and the charger doesn't charge
  yet: a made-up status every second (`spoofv`, empty = the shunt's voltage; `spoofa`), so
  the relay closes. At most a minute, then a minute's pause. Never while charging is off.
- **Sleep:** the charger's messages on CAN B wake the T2 link, so there are no charger-check
  wake-ups (`chgcheck` is not used), and it stays awake while the charger talks.
- **Console:** `bms` shows the control state; a `C,...` line on every change.
- **Spoof test** (app: Advanced → Charger control → Test 30 s; console `chgtest [s]`): with no
  charger connected, the made-up status goes to the Batrium for 30 s (at most 60): does it
  close its relay? It only does when charging is allowed, so the T2 link doesn't check that.
  Works with the charger on either bus, also in the Elcon set-up; the voltage then comes from
  the Batrium's own charger command. Verified on the boat (2026-12): in the Elcon profile the
  relay closes; in Native 2.0 the Batrium ignores the made-up status. Its Remote scaling must be 10 for
  voltage and current (Batrium wiki, TC/Elcon charger): the TC protocol is 0.1 V and 0.1 A per
  bit, and the T2 link reads and writes those frames so. The app shows the Batrium's bytes
  or its charger command meanwhile. Refused, and ended, while a charger is heard (that is the
  real case: the spoof setting handles it with the charger on CAN B).
- **Charger commands** go out only while the charger is heard on CAN B (it reports every second
  once powered): nothing is repeated into an empty bus.

### Sleep and wake-up

- **When it sleeps:** after the thrusters' bus has been quiet for `sleepidle` seconds
  (60). Not:
  - while a computer is on USB;
  - while an app is connected (unless `sleepconn` 1);
  - in the first 5 minutes after power-up (time to connect and set it up);
  - while the charger is heard (with the charger check on: it keeps reading a charging
    battery);
  - while an app changes settings, or during a firmware update.

  Before sleeping it prints `Z,...,SLEEP,wake on ...` and tells the app.
- **What wakes it:**

  | Source | When it is armed | Then |
  |---|---|---|
  | Thruster traffic (CAN B) | always | awake while there is thruster traffic, Bluetooth on |
  | Battery-bus traffic (CAN A) | only if the battery bus was **silent** when it went to sleep (e.g. the Batrium switched off), and `bmswake` > 0 | awake at least `bmswake` s (120), Bluetooth on |
  | Charger check (timer) | otherwise, every `chgcheck` minutes (5; 0 = never) | listens `chglisten` s (5) with Bluetooth off |

- **Battery bus or charger check:** a Batrium that is on sends all the time, so then its
  bus can't be the wake-up (it would never sleep); the charger check is used instead. The
  battery-bus wake-up is only for a battery bus that falls silent, such as a Batrium
  switched off with the main switch: it wakes the T2 when it starts talking again.
- **The charger check:** a Batrium sends all the time, so its bus can't be the wake-up
  signal. Instead, the T2 wakes now and then and listens for the TC charger, which reports
  every second while it has shore power (also when it isn't charging).
  - Charger heard: Bluetooth goes on and the T2 stays awake while the charger is on, so the
    app already shows the charging battery when you come aboard.
  - Nothing heard within `chglisten` s: back to sleep. Bluetooth stays off on those short
    checks, to save energy.
  - Thruster traffic during a check also switches Bluetooth on and keeps it awake.
- **Bluetooth:** on at once after power-up and after a thruster or battery-bus wake-up.
  After a charger check only once the charger or the thrusters are heard (or a computer is
  on USB). The console shows `Z,<ms>,BLE ON,<why>`.
- **Power while asleep:** only the ESP32 sleeps. The board's 5 V converter and both
  isolated CAN transceivers stay powered (the board can't switch them off), so the board
  still draws some current. Measure it if the battery budget is tight.
- `sleep off` disables deep sleep; `sleep` shows all of the above.

### Firmware updates and versions

- **Version:** the firmware version comes from the repository's `VERSION` file. `status`
  shows it (`firmware 1.2.0 …, partition ota_0`).
- **Sending it fast (since 1.5.2):** during an update the app asks Android for a fast
  Bluetooth connection and the T2 switches its WiFi off, so the radio is all Bluetooth's; a part
  whose answer is late (15 s) is sent again, up to 3 times (the T2 doesn't write it twice).
  Since 1.5.3 a part's packets go without a response each (the T2 answers the whole part): 1.25
  MB in about 100 s. Corrupt data can't get in: Bluetooth checks and resends every packet, the
  T2 drops an incomplete part, and checks the whole image (SHA-256, signature) before using it.
- **How an update works:** the app sends a new firmware over Bluetooth into the other
  flash slot. The T2 then:
  - checks it (format, checksum, SHA-256, that it is T2 link firmware) and its
    **signature**: since 1.3.1 an update is only installed when it is signed with the
    project's private key (RSA-3072, ESP-IDF "signed apps", checked against the public key
    in the firmware already running). No eFuses are burnt; a USB flash with the board in
    hand still works. Only a device paired with the Bluetooth PIN can send an update at all;
  - switches to it and restarts.
- **Falling back:** a new firmware that doesn't run for 30 s without a reset is replaced
  by the previous one at the next start.
- **Firmware check in the app:** on connect the T2 reports the fingerprint of the key its
  firmware is signed with and the firmware's SHA-256. The app compares the fingerprint
  with the project key (built in), warns about unsigned or foreign firmware, and names the
  release file with the same checksum (Settings → Updates & kiosk → Firmware check). It
  also refuses to send a file not signed with the project key.
- **The key:** `private/firmware/t2link_signing_key.pem` (not in git; back it up: without
  it no update can be made for T2 links in the field, only USB flashes). Its public half
  and fingerprint are in `Gen4_Batrium_T2LINK/signing/`. GitHub needs it as the secret
  `T2LINK_SIGNING_KEY` to build the web flasher's firmware.
- **Bluetooth PIN and pairing:** after 3 failed pairings the T2 refuses new pairings for 10
  minutes (paired devices are not affected).
- **First time:** a new board gets its firmware once over USB: in the browser
  (https://ispointless.github.io/T2_Gen4_Batrium_Link/, Chrome or Edge) or with
  `pio run -t upload`. From then on, Bluetooth is enough.

### Console

USB-C to a computer, 115200 baud (`pio device monitor`, or any serial terminal). Type `help`
for the full list.

| Command | Does |
|---|---|
| `status` | nodes, settings, BLE, firmware, why it started, CAN state |
| `nodes` | every node heard on the bus: Gen4 or not, product, software |
| `node` / `node add <id..>` / `node del <id>` | configured nodes (stored) |
| `mon <node> add <ms> <key..>` / `del <key>` / `clear` / `list` | stored polling selection; `list` also shows PDO counts |
| `mon start` / `mon stop` / `mon reset` | polling on / off / all signals afresh |
| `pdo [on/off]` | the controllers' TPDOs as read and seen / use them |
| `sig` / `sig <key> [node]` | list the signals / read one now |
| `faults [node]`, `fault <id>` | active faults; description, cause and action of a fault |
| `sdo <node> [auto / default / use <req> <resp>]` | which SDO server a node is read through |
| `read`, `write`, `login`, `logout`, `level`, `use <node>`, `info` | direct access to one node (bench work) |
| `can [kbit]` | thruster bus state; set its bit rate (stored, restarts) |
| `busload [reset]` | thruster bus load per kind of traffic, and our own share |
| `bms` | battery bus: controller, Batrium, charger |
| `bmskbit <kbit>`, `bmsbase <address>` | battery bus bit rate; Native 2.0 base address (0 = find) |
| `quiet <0/1>` | send nothing on the thruster bus while nobody listens |
| `sleep [on/off] [s]`, `sleepconn`, `bootdelay <s>`, `bmswake <s>`, `chgcheck <min>`, `chglisten <s>` | sleep, start-up delay, battery-bus wake-up, charger check |
| `ble`, `ble pin <6 digits>` | Bluetooth state; pairing passkey (a new one forgets all pairings) |
| `timeout`, `alive`, `probe`, `ident`, `fails`, `retry`, `faultlist` | polling tuning (see `help`) |
| `config`, `config save`, `config reset` | show / store / reset the stored configuration |

### Console output lines

Lines start with one letter, then the T2's time in ms:

| Line | Meaning |
|---|---|
| `R,<ms>,READY` | the start-up delay is over |
| `N,<ms>,<node>,Gen4,<vendor>,<product>,<revision>,<software>` | a node was identified |
| `C,<ms>,<node>,<req>,<resp>,server 2 / default / manual` | the SDO channel chosen for a node |
| `P,<ms>,<node>,<n> TPDO,<cob>:<mapped>,...` | its TPDO set-up was read |
| `S,<ms>,<node>,ONLINE / OFFLINE / PAUSED / RESUMED` | node state |
| `F,<ms>,<node>,<count>,<fault ids..>` | a node's active faults |
| `E,<ms>,<node>,SET / CLEAR,<fault id>,<text>,<EMCY code> <text>,<bytes>` | a fault set or cleared (EMCY) |
| `M,<ms>,<node>,<key>=<value>,...` | polled values |
| `B,<ms>,<V>,<A>,<SoC>,<temps>,<cells>` | battery, once per second |
| `T,<ms>,<V>,<A>,status <bits>,max <V> <A>,<BMS command>` | charger, once per second |
| `Q,<ms>,QUIET / ACTIVE` | nobody listens / somebody does again |
| `Z,<ms>,SLEEP,wake on ...` | going to deep sleep |

### Settings stored on the T2

| Setting | Default | Meaning |
|---|---|---|
| `can` | 250 | thruster bus bit rate, kbit/s (restarts) |
| `bmskbit` | 500 | battery bus bit rate, kbit/s (restarts) |
| `bmsbase` | 0 | Batrium Native 2.0 base address, 0 = find |
| `pdo` | on | read the TPDO set-ups; values from PDOs that arrive are not polled |
| `quiet` | on | nothing on the thruster bus while nobody listens |
| `timeout` | 50 | SDO timeout, ms |
| `alive` | 1500 | a node is offline after this many ms without a frame |
| `probe` | 2000 | an absent configured node is probed every … ms |
| `ident` | 6 | identification attempts |
| `fails` / `retry` | 3 / 30000 | failures before a value is suspended / its retry period |
| `faultlist` | on | read the fault list when a node comes online |
| `sleep` / `sleepidle` | on / 60 | deep sleep after … s of a quiet thruster bus |
| `sleepconn` | 0 | 1 = sleep also while an app is connected |
| `bmswake` | 120 | awake s after a battery-bus wake-up (0 = it can't wake it) |
| `chgcheck` / `chglisten` | 5 / 5 | charger check: every … min, listen … s (0 = never) |
| `bootdelay` | 10 | 0–30: listen only for … s after a start, and wait as long after a controller's boot-up |
| `chgbus` | 0 | the charger's bus: 0 = CAN A (listen only), 1 = CAN B (the T2 commands it) |
| `chgv` / `chga` | 0 / 0 | charge voltage / current, 0.1 V / 0.1 A (0 = not set) |
| `chglowmv` / `chglowa` | 0 / 0 | low current from this highest cell (mV) / that current (0.1 A); 0 = off |
| `spoof` / `spoofv` / `spoofa` | 0 / 0 / 10 | made-up charger status for the Batrium; voltage (0 = shunt) / current, 0.1 units |
| `chgon` | 5 | charge flag values meaning "on", bit n = value n (5 = 0 and 2) |
| `blepin` | 654321 | Bluetooth PIN, 6 digits, always required (`ble pin <digits>`; restarts and forgets all pairings) |

All of these can be changed in the app too (Basic and Advanced tabs), with Save and a
confirmation per setting.

### Building and flashing over USB

```
cd Gen4_Batrium_T2LINK
pio run -t upload          # board: boards/lilygo_t2can_fd.json, partitions.csv (two OTA slots)
pio device monitor
```

### Testing without the boat

The simulators are in the dev kit (`Gen4_T2LINK_DevKit/`), which is kept locally and is not
in this repository. With a CANable (slcan firmware) on **CAN B**, two simulated thrusters:

```
python Gen4_T2LINK_DevKit/sim/gen4_sim.py --bitrate 250000 --node 2 3 --demo --server2 0x681 0x6A1
python Gen4_T2LINK_DevKit/sim/gen4_sim.py --bitrate 250000 --node 2 3 --demo --pdo 50 --op
```

- **Typing while it runs:** `2 fault set 0x4F01`, `3 offline`, `3 online`, `2 op`,
  `2 preop`, …
- **`--pdo 50 --op`:** operational controllers that send speed, battery voltage and
  current in a TPDO every 50 ms.

With the CANable on **CAN A**, a simulated WatchMon (Native 2.0) and charger:

```
python Gen4_T2LINK_DevKit/sim/batrium_sim.py --charger --run-for 300
```

---

## Part 2: the Gen4 Boat app

### Installing it the first time

The app isn't in the Play Store. It is installed from its APK file.

**Once, on the tablet:**
1. **Settings → About tablet → Software information**. Tap **Build number** 7 times.
2. **Settings → Developer options** → switch on **USB debugging**.
3. Connect the tablet to the computer. Answer "Allow USB debugging?" with **Always allow
   from this computer**.

**Then, from the computer:**

```
cd Gen4_Android_App
./gradlew assembleRelease
adb install -r app/build/outputs/apk/release/app-release.apk
```

**Without a computer:** copy the APK to the tablet and tap it in **My Files**. Android
asks once to allow "Install unknown apps".

**After that,** updates come from GitHub through the app itself (see Updates).

### First start

The T2 link pairs only with its Bluetooth PIN (**654321** unless changed). The app enters
it by itself when Android asks, so no dialog appears; if the stored PIN is wrong, the next
request is left to Android's own dialog.

1. **Permissions:** allow **Nearby devices** (Bluetooth; Location on Android 11), and
   **Location** for the speed over ground from the tablet's GPS.
2. **Connecting:** the app looks for T2 links and connects to the first one it finds. It
   remembers that one, and reconnects by itself whenever the connection is lost.
3. **Controllers:** the controllers of the cards (by default nodes 2 and 3) are added on
   the T2 if they aren't configured there yet.

### Kiosk mode

The app is meant to be the only thing on the tablet. Settings → Updates & kiosk → **App only** (on by
default).

- **Basic (works right away): screen pinning.**
  - Android pins the app; Back and Home don't leave it.
  - To unpin, hold Back and Recents together. Android can ask for the lock-screen PIN
    then: Settings → Security → Pin windows → "Ask for PIN before unpinning".
  - Installing an app update ends the pinning.
- **Full (recommended for the boat): make the app the device owner.** Once, over USB:

  ```
  adb shell dpm set-device-owner app.gen4boat.monitor/.AdminReceiver
  ```

  This only works while the tablet has **no accounts** (Google, Samsung). Remove them
  first, or start from a factory reset. Then:
  - the app is the tablet's home screen and starts when the tablet starts;
  - no status bar, no notifications, no lock screen;
  - the screen stays on while charging;
  - the power menu still works (switch off / restart);
  - app updates install without Android asking again, and the app restarts by itself.
- **Leaving the kiosk:** Settings → Updates & kiosk → App only **Off**, with the kiosk PIN.
  - The PIN is **0000** until you change it (Kiosk PIN → Change).
  - With the kiosk off, Settings → Android settings opens Android's own settings.
- **Before uninstalling a device-owner app:** Settings → Updates & kiosk → **Release device
  owner** (PIN).

### The boat screen

- **Left:** a drawing of the boat seen from above, bow up. The default is the Panta Rhei
  (`Gen4_Android_App/web/boats/panta-rhei.svg`); you can load your own (Display tab).
  Each card points at an element of the drawing (its "mark"): by default the bow
  thruster, the motor and the two battery boxes. The mark takes the card's state colour;
  touching it opens the details.
- **Right:** a card per part, in the order set in the Display tab. A line joins each mark
  to its card. Default cards:

  | Card | Size | Big | Small |
  |---|---|---|---|
  | Bow thruster (node 3) | slim | speed (rpm), power | direction bars |
  | Main thruster (node 2) | large | speed (rpm), power, speed over ground (GPS) | torque, controller and motor temperature |
  | Charger (only while it is on) | normal | charging current, charging power, battery charge | output voltage, what the BMS allows |
  | Battery | normal | state of charge (with bar), power out, current out | voltage, highest temperature |

  - **The charger card** appears only while the TC charger reports. When the thrusters
    are off it takes their place (typical at the berth); when they are on it is added.
    Its mark is the steering console (`stuurstand`).
  - **Charging estimates** on the charger card: *time to 98 %* and *98 % at* (clock time),
    from the Batrium's state of charge and capacity and the charging current (the
    battery's shunt, averaged over a minute); *Full (Batrium estimate)* when the Batrium
    sends one. Not to 100 %: at the top the Batrium balances the cells (bypass), which
    takes minutes to hours. The (i) on the card explains this. No estimate for the 12 V
    (Victron) battery: its state of charge isn't known.
  - **A controller heard but not polled yet** (boot delay, identification) shows
    STARTING UP… instead of OFF.

  - **Thruster power** is the controller's battery voltage × battery current.
  - **Battery power out and current out** are positive while discharging.
  - **Charge bars:** the battery boxes in the drawing fill with 5 bars, one per 20 %,
    muted red at the bottom to green at the top; while charging the next bar blinks.
  - **Power** in kW or W, **speed over ground** in km/h or knots (Basic tab).
  - The big figures grow with the card.
- **No battery data:** while the T2 link doesn't hear the Batrium (or isn't connected), the
  battery card keeps its last figures in grey for 30 s, then shows "--"; the charge stays at
  its last known value, grey, and so do the drawing's battery bars.
- **Charging:** when a charger is on the battery bus, a line under the battery card
  shows it, e.g. "⚡ Charging 38.5 A at 55.2 V · BMS allows 56.0 V, 40.0 A", or the
  charger's fault.
- **Colours:** mark, line and card border take the part's state colour.

  | Colour | Chip | Meaning |
  |---|---|---|
  | green | ON | running, no faults |
  | amber | WARNING | a fault of level 1–2; the BMS limits charging / discharging; a charger fault |
  | red | FAULT | a fault of level 3–5; the BMS reports "critical not OK" |
  | blue | STARTING | the T2 is in its start-up delay |
  | grey | OFF / NO LINK / NOT GEN4 | not heard, no connection, or not a Gen4 |

- **Fault banner:** across the top of a card, with the most severe fault and "(+n)" for
  how many more.
- **Grey values:** not updated for 3 s (GPS: 5 s).
- **Speed under a bridge:** the GPS then falls to 0–1 km/h or has no fix. When the speed drops
  by 1.8 km/h or more while the motor's power stays the same (and it pushes: 350 W or more), or
  there is no fix, the last speed stays, in grey. It becomes "--" when the power changes (by
  20 %, at least 300 W). It ends when the speed is back; after 45 s the GPS is believed again
  (without a fix: "--"). A held speed is only shown: it isn't logged or used for the
  efficiency, the trips or the arrival time, and the 15 s of the trip it falls in don't count
  as steady.
- **Touch** a card or a mark for its details. **⚙** opens the settings.

### The map

Swipe left or right on the boat screen (or tap **MAP** in the header) for the map; swipe on
its cards or tap **BOAT** to go back.

- **Left:** an offline map of the water, with your boat (the boat drawing, turned to the
  course) and a dashed line showing where you'll be in one minute at the current speed
  and course. The speed over ground is shown big at the bottom left.
- **Right:** the cards, a quarter of the width, with their big figures only. Tap one for
  its details.
- **Panning** stops following the boat; **◎ Centre** follows it again. **+ / −** zoom.
- **North up**, except while navigating: then the same button switches between **N North
  up** and **⬆ Course up** (the map turns with the course; lit while on). Panning shows
  **◎ Centre** again, which returns to the orientation you had. Stopping the route goes
  back to north up. **Course up from** (Maps & navigation): the GPS course (default: the
  direction of travel, needs some speed) or the tablet's compass (also standing still; true
  north, for the screen's rotation, smoothed), but a magnetic mount, motors and cables can
  turn a compass.
- **Offline:** the map is a file on the tablet (`nl-<date>.pmtiles`, about 830 MB for the
  Netherlands). Download it under Settings → Updates & kiosk → the release "Map" (the map, the
  waterways for routing and the names for the search). Over
  Wi-Fi only: the app refuses it on a metered connection (the boat's 4G router, a hotspot).
  The newest map file in the updates folder is used; one copied there over USB works too.
- **The map data:** OpenStreetMap, cut out of Protomaps' daily build by
  `.github/workflows/map.yml` (monthly; `tools/make_map.sh` does the same locally, also for
  another region). Water, waterways and their names, bridges (in amber), roads,
  buildings, places. Style and fonts are in the app (`assets/map`).
- **Route planner:** tap **Route**: the cards make way for the pin list. Every tap on the map
  adds a numbered pin; per pin: coordinates and leg distance, ↑ ↓ to reorder, × to remove. A pin goes on the nearest waterway (the
  point the route uses), not on the exact spot tapped.
  The list (pins, routes, summary) scrolls; **Start**, **Clear** and **Close** stay at the
  bottom right.
  The route runs from the boat (without a GPS fix: from pin 1) through all pins in order.
  It snaps a tap onto the nearest point *along* a waterway (not only its junctions).
  **Start** begins the navigator: the cards come back; the panel shows the distance, time
  and arrival left, the next pin, and **Stop**. Pins within 40 m count as passed; more than
  60 m off the route for 10 s gives a new route from where you are (setting).
- **Pins:** drag a pin by its number to another place in the list; when pins change places
  they slide there and light up briefly.
- **Route summary** (in the planner): the bridges passed (and how many open), the lowest
  fixed bridge, bridges without a known clearance, the narrowest stretch, and the shallowest
  one with how much of the way has a known depth, each with **Show**. Depth and width are known for few waterways from OpenStreetMap
  (in the Dutch network about 5 % have a depth); the map data from 1.5.5 adds the authorities'
  own limits by hand (tools/waterway_rules.json):
  - **Waterschap AGV** (outside Amsterdam: the Vecht in three stretches, Angstel, Gein, Gaasp,
    Weespertrekvaart, Kromme Mijdrecht, Smal Weesp and about 25 more): the largest boat allowed
    (draft, length, beam), the fairway kept free, and the speed where OpenStreetMap has none.
    Where AGV allows a second set (the Vecht: boats drawing at most 1.30 m may be 39 m long and
    6.6 m wide), a boat may meet either. Where AGV splits a waterway at a point it doesn't
    publish (Angstel, Nieuwe Wetering), the stricter limits apply to all of it and the note
    gives both;
  - **Gemeente Amsterdam** ("Doorvaartprofielen Binnenstad": about 70 canals of the centre, by
    stretch where the class changes along a canal): the largest boat (beam, length) and the
    depth of the profile, given there below NAP and shown as **water at the canal level (NAP
    −0.40 m)**: class A1 2.60 m, A2 2.35 m, B and C 1.80 m, D 1.50 m, E 1.40 m.
  The app shows one figure, **Depth**, everywhere (1.5.7 showed two). The data has two kinds:
  the water depth (Amsterdam's profiles, some OpenStreetMap waterways) and the deepest boat
  allowed (AGV, some OpenStreetMap waterways). Depth is the one that is known, or the smaller
  of the two. The planner still treats them rightly: a water depth needs your draft plus the
  room under the keel; the deepest boat allowed needs your draft alone (the room is already in
  it). The waterway's panel names the source (AGV, Gemeente Amsterdam, OpenStreetMap).
  Bridges: the clearance FIS gives above the waterway's reference level (the panel
  names it, e.g. "the normal canal level (kanaalpeil)"); FIS's other height, usually measured
  from NAP, is shown beside it and not used.
- **Battery usage** (since 1.5.0): each route shows "≈ n % battery usage", and the chosen one the
  energy (kWh) and the charge left on arrival (a warning below 20 %). From "recent" (the
  efficiency details): the steady energy per distance at the planning speed (its 1 km/h band
  with 1 km, else between the nearest such bands), times the recent trips' stop-and-go (all
  they used against what their distance takes at steady speeds: shown as "with n % for
  speeding up and slowing down"); without that, recent's overall figure. The battery's size: the
  Batrium's capacity × voltage (without it 32 × 3.2 V × 280 Ah). The log starts with a known
  trip of the Panta Rhei (42.6 km for 35 %: 236 Wh/km), weighted as 5 km, so real runs take over quickly.
- **Locks** (map data from 1.5.5): every lock of Rijkswaterstaat's FIS (about 1,000 in the
  Netherlands) is on the stretches that run through it (OpenStreetMap often has one per
  chamber, side by side). Tap one on the map: per chamber its length × gate width and the
  depth over the sill (at the reference level FIS names), whether your boat fits, and how
  it is operated: phone, VHF channels, the authority, today's hours and whether it is
  operated now. A route lists the locks it passes (with their VHF channel and Show), and
  warns when no chamber is wide and deep enough for your boat. Older apps ignore the locks.
- **Bridges:** the network has every bridge over the water from OpenStreetMap (in
  Noord-Holland about 4,000), with Rijkswaterstaat's FIS openings where it has them (about
  1,250 there; the national and provincial fairways, a few in Amsterdam's canal ring).
  A bridge can have several openings (FIS: 416 bridges in the Netherlands, e.g. the
  Coenbrug with five); the boat gets through when one of them fits: one that opens, or a
  fixed one that is high and wide enough.
- **Clearances** are FIS's *clearance* (ClearanceHeightClosed): above the waterway's
  reference level, for most canals the normal canal level (KP; Amsterdam NAP −0.40 m). Not
  the live water level: higher water means less room. FIS's other height
  (HeightClosed) is 0.40 m off from it either way and is only shown. Checked against the
  Amsterdam-Rijnkanaal's 9.10 m and the Berta de Vriesbrug (FIS 1.06 m, measured 0.98 m).
- **Opening bridges** (Rijkswaterstaat FIS, where it has them): operated remotely or locally,
  phone number, VHF channel, the managing authority (name, phone), today's operating hours
  (each window with how: on request, request in advance, self-service, no service, … and its
  note, e.g. rush-hour closures), whether it is operated now and from when next, and the notes.
  FIS codes without a plain translation are shown as the code.
- **Tap the map** (outside the planner): a bridge within 25 m shows its name, number,
  each opening (fixed or opens, clearance, width), the source and the reference level, and
  whether your boat fits; you can **enter your own clearance** for its fixed passage (kept
  on the tablet, used by the planner from then on; for all the map's points of that
  bridge). On a bridge that only has an opening part in the data (e.g. the Venserbrug),
  your clearance adds the fixed passage beside it. Otherwise the
  waterway there: length, class, speed limit, width, depth, height and draft limits,
  one-way, bridges; the map zooms to that waterway (the connected stretches of that name, not
  every waterway of the same name elsewhere), shown as a yellow band on the map; a bridge gets a
  yellow ring. Its bridge count counts bridges, not their map points. **Close** returns the cards.
- **Search:** a name in the search panel: waterways, bridges (also by number: "brug 181") and
  locks from the routing network; streets, towns, lakes and marinas from the file
  `nl-names-<date>.json.gz` of the release "Map" (`tools/make_names.py`; without it the panel
  says so). Case, accents and spaces don't matter, a few wrong letters neither ("prinsegragt"),
  and a town can be added ("kalverstraat amsterdam"). Better matches come first, then nearer
  ones (from the boat, without a GPS fix from the middle of the map). A tap shows the place
  with its details and **Route here**; with the planner open it adds a pin.
- **Speed limit:** where the waterway has one (OpenStreetMap `maxspeed`), a Dutch speed sign
  (red ring) next to the speed over ground: on the map and on the cards.
  Where OpenStreetMap has none, local rules from `tools/speed_rules.json` fill in (the map
  build, per stretch inside the municipal boundary): in **Amsterdam** 6 km/h, and 7.5 km/h on
  the Amstel, the Kostverlorenvaart and the Schinkel; not on the big fairways (CEMT class IV and
  up: the IJ, the port, the canals of the state), which have their own rules. The waterway panel
  shows such a speed as "(Amsterdam rule; not in the map data)".
- **Your boat's dimensions** (settings → Maps & navigation: draft, beam, air draft, length
  (since 1.5.5), a **margin under bridges**, default 10 cm, on top of the air draft, and
  (since 1.5.7) **room under the keel**, default 20 cm, on top of the draft): the planner
  checks them against the bridges' openings, the locks' chambers and the depth, width,
  height, draft, beam and length limits the waterway data has. Water depths and lock sills
  need the draft with the room under the keel; an authority's deepest boat allowed the draft alone.
  When the shortest route may not fit, the planner offers two routes: **Shortest** (with
  the number of problems) and **Avoids the problems** (with how much longer). The one that
  fits is chosen; tap the other to take it. The chosen route is yellow on the map, the
  other grey. The problems of the chosen one are listed (with **Show**); **Start anyway**
  when you take one with problems. A new route after leaving it (off route) avoids the
  problems as well when the chosen one did. OpenStreetMap has little depth data yet (in
  Noord-Holland on about 5 % of the waterways).
- **Settings → Maps & navigation:** planning speed (slider, in your speed unit; default
  7 km/h); arrival from the planning speed or dynamic (your average over the last 5
  minutes while under way); new route when off the route; your boat and the margin under
  bridges; map layers on/off (names, bridges, roads, buildings, land use: fewer draw faster;
  routing always uses all networks); the maps and networks on the tablet.
- **Several regions:** every map file on the tablet is shown (the newest per region, its
  name up to the first `-`), and the waterway networks are joined where they meet.
  `tools/regions.txt` lists the regions; only the Netherlands is on for now.
- *(Before 1.3.2: one destination per route.)* Tap **Route**, then the destination on the map. The shortest way over the
  water from the boat's GPS position (without a fix: tap the start, then the
  destination), with one-way canals only in their direction (OSM `oneway`,
  `oneway:boat`, as in Amsterdam). It shows distance, time and arrival at 7 km/h and the
  waterways it follows, and counts down as you go. **Clear route** removes it. The
  network is the file `nl-waterways-<date>.json.gz` of the release "Map" (a few MB; made
  with the map by `tools/make_map.sh` from Geofabrik's OpenStreetMap extract and
  `tools/make_waterways.py`).
- **Not yet:** locks; live water levels.
- **How it is built:** the map is native (MapLibre Android, `MapController.kt`) and lies
  *under* the web page; the page leaves its map area transparent, and touches there go to
  the map. Position and course come straight from the GPS, not through the page.

### Direction bars

- **Bars:** 5 to each side, PORT left and STBD right. One bar lights per 20 % of torque
  demand. On by default for the bow thruster (Display tab: "Direction bars").
- **Arrow:** one appears in the drawing beside the mark, on the side being pushed.
- **Checking the sign:** if a starboard push lights the PORT bars, change Advanced →
  Thruster directions.

### Details screens

- **Thruster:**
  - 24 values;
  - the active faults, most severe first, with code, level, cause and action;
  - the controller's identity.
  - While it is open, that thruster is polled faster.
- **Battery:**
  - 16 values (voltage, current, power, SoC, SoH, capacity, cells, temperatures, data
    age);
  - the WatchMon's status flags;
  - the **charger** (output, status, what the BMS allows and says);
  - the WatchMon's identity.

### Settings

Four tabs. Settings on the **tablet** apply at once (Display: with Save). Settings on the
**T2** are marked when changed and sent only with **Save on the T2 link**. The app then
reads them back: each row shows "✓ received by the T2 link", or what went wrong. Settings
that restart the T2 (bit rates, Batrium base, Bluetooth PIN) ask first, and are checked
again when it reconnects.

**Basic**

| Setting | Stored on | Default |
|---|---|---|
| Power in kW / W; speed in km/h / knots | tablet | kW, km/h |
| Brightness: System / Night / 50 % / Full | tablet | System |
| Speed from the tablet's GPS | tablet | on |
| Choose another T2 link | tablet | the first one found |
| Sleep when the thrusters are off; after … | T2 | on, 1 min |
| Sleep also while this app is connected | T2 | no |
| Asleep: look for the shore charger every …; listening for … | T2 | 5 min, 5 s |
| Change Bluetooth PIN: enter the new PIN twice (always on; the T2 link then forgets all pairings, the tablet pairs again by itself) | T2 and tablet | 654321 |

**Display**

- **Boat name** (top bar) and **boat drawing**: Load… takes an SVG file; Default goes back.
  Scripts and links in a loaded drawing are removed.
- **Cards:** up to 3 Gen4 controllers and the battery. Per card:
  - name, order (↑ ↓), size (Slim / Normal / Large);
  - **Node ID:** a node already used by another card can't be chosen;
  - **Marks:** which element of the drawing it points at (all elements with an id);
  - **Direction bars** (controllers);
  - **values:** add / remove, Big or Small, and for a controller how often each is
    polled (100 ms to 2 s). Speed over ground (GPS) can go on any card. The battery's
    values are sent by the battery itself and cost nothing.
  - **Remove** (controllers) or Hidden (battery).
- **More cards than fit:** **Make them fit** (default: the cards get smaller, slim cards
  keep room for their title and bars, the small figures go first) or **Scroll** (full-size
  cards; the list scrolls, the lines to the drawing follow).
- **Bus load (estimate):** reads per second per controller (a Gen4 answers about
  100–200 per second; above 100 the card warns) and the share of the thruster bus. Values
  that arrive in PDOs aren't polled, so the real load can be lower.
- **Save** keeps it on the tablet and tells the T2 which controllers to read: it adds new
  ones and removes the ones taken off, and confirms each ("node 4 added on the T2 link
  ✓"). **Undo** goes back to what is saved.

**Advanced** (T2, with Save)

- Thruster directions (tablet);
- CAN bit rates (thruster bus, battery bus), Batrium base address;
- PDO mode (off / listen / read), quiet, start-up delay, battery-bus wake-up;
- SDO timeout, offline time, probing, identification attempts, failures and retry, fault
  list on online;
- Poll all signals afresh; the battery bus state.

**Updates & kiosk:** see below.

### Updates (app and T2 firmware)

Settings → **Updates & kiosk**:

- **Releases:** "Check now" lists the releases of the GitHub repository (needs internet).
  - Each release can hold the app (`gen4boat-<version>.apk`) and the T2 firmware
    (`t2link-<version>.bin`).
  - Each file is marked newer / installed / older.
- **Download:** stores the file on the tablet, so it can be used later without internet
  (e.g. download at home, flash on the water).
  - Files can also be put in the folder shown there (`Android/data/app.gen4boat.monitor/
    files/updates`) over USB. They then appear under "Other files on the tablet".
- **Install (app):** after you confirm, the app closes and starts again with the new
  version. Its settings are kept.
  - Without device owner, Android asks once to allow this app to install updates, and
    confirms each install itself.
- **Flash (T2 firmware):** after you confirm, the firmware is sent over Bluetooth.
  - This takes about 2½ minutes.
  - The thrusters are not affected, but the screens show no new values meanwhile.
  - The T2 checks the firmware, restarts, and the app reconnects.
  - If anything goes wrong, the T2 keeps (or goes back to) its old firmware.

### Fault texts

The Gen4 fault descriptions (message, cause, action) are part of the app and the T2
firmware: `shared/components/gen4core/gen4_faults_table.c`, generated from the
controller's fault list.

### Header

- **Link dot:** blue when connected; amber, blinking while searching, connecting or
  loading.
- **Next to the dot:** what the link is doing, e.g. "T2 link asleep (thrusters' CAN bus
  quiet)".
- **ECO (battery saver):** tap to switch on (lit green, kept). The GPS goes off (it stays on
  while a route is being navigated) and the screen dims after 30 s without a touch; the next
  touch, anywhere (also on the map), only brightens it again. Screen sleep goes on as set.
- **Screen sleep** (Basic tab, default 3 min): without a touch for that long, while the boat
  is idle (thrusters off, not charging, no route), the screen goes black at the lowest
  brightness and the app lets go of the T2 link, so that the T2 can sleep too. Every 90 s
  it looks whether the T2 is up with something going on; then, or at a touch, it wakes.
- **Efficiency card** (Display → + Add an efficiency card): energy per distance (Wh/km or
  Wh/NM), range, time until empty, power draw (now, W or kW), energy left, and (since
  1.5.8, to add in Display) energy used on the trip on (kWh, since moving off). Power comes from the
  Batrium's shunt when there is one (else the thrusters), speed from the GPS, energy left
  from the Batrium's remaining Ah × voltage. Energy per distance (and so the range) is the
  current run's while moving (above 0.6 m/s; stopped again below 0.4 m/s, with a GPS fix
  under 5 s old): a moving average over the card's "averaged over" time (10–120 s,
  default 60 s), shown once the run has that much data (at most 30 s). Otherwise, when
  stopped, without a GPS fix or at the start of a run, it is the average of earlier runs
  (kept on the tablet), marked **(avg)**; the card is green only while it shows the current
  run, grey for the average. Hidden while charging, unless its "While charging" is set to
  Shown.
- **Efficiency details** (tap the efficiency card). The list on the right chooses what the
  graphs show: **Recent** or one trip.
  - **Recent** is what the boat uses lately: per 1 km/h speed band from the last 10 hours
    under way (a band with less than 1 km in them: the last 30 hours, then the all-time log);
    overall those 10 hours' total (without trips yet: the all-time log with its first figure). The efficiency card's
    (avg) figure, its range and the route planner's battery usage use it too, so a change
    (growth on the hull) shows instead of being averaged away.
  - **Energy vs recent** (a %): the energy used against what recent needs at the same speeds
    (each part of the way at its own speed: going faster costs more per km, that is not
    counted against it). 100 % = as recent, 112 % = 12 % more energy, 95 % = 5 % less. The
    tile (and a field for the efficiency card on the boat screen): the last 10 minutes of the
    trip on (from 300 m, with 70 % of it at speeds recent knows);
  - **steady**: every figure per speed (the bars, recent, energy vs recent, at the time)
    counts only the steady parts of a trip: 15 s points where the speed varied less than
    1.25 km/h and the power less than 20 % (at least 300 W), and that are not a step away
    from the 15 s before (the same limits between their averages; not after a stop): a
    change right at the boundary of two points is caught too. Speeding up and slowing down
    (stop-and-go in a busy canal) would otherwise make a busy trip look like a worse boat.
    The energy itself is all counted: the trip's total and Wh/km, the % of the battery, the
    card's figure and range, and the route planner (its stop-and-go). The chosen trip shows
    its steady share ("steady: 64 % of the way"); its graph draws the rest in grey;
  - tiles: now, recent, energy vs recent (10 min), the distance logged;
  - **energy by speed**: a bar per 1 km/h, energy per distance or mean power (the switch);
    the axis covers the speeds with data. Recent: its bars (faint: less than 1 km). A trip:
    that trip's bars, a white line on each at recent now, and grey bars (recent) at speeds
    the trip didn't do. A dashed line at the boat's speed; tap a bar for its figures (with a
    trip: also its % of recent now). The mean power is energy over the time in the band
    (logs from before 1.5.4: energy per distance x the band's middle);
  - **trips**: a trip runs from moving off until 10 minutes stopped (a lock or a bridge
    stays in it), kept from 1 km and 2 minutes of moving: date and time, moving time,
    distance, mean speed, energy per distance and its energy vs recent now. Recent moves
    (it is the last 10 hours under way; the trip itself is left out, "--" when the others
    know too little of its speeds): an old trip at 92 % used 8 % less than the boat does now.
    The chosen trip also shows **at the time**: against recent as it was when the trip
    ended (was the trip itself unusual then). The last 40 trips keep their points; older
    ones (up to 500) keep their figures per speed band (their bars and % stay, not their
    graph over time). The trip on is at the top (it carries on after a restart of the app);
  - **over time**: Recent: every trip as a dot, its energy vs recent now by date (the dashed
    line: 100 %); tap a dot (also its figure at the time). A trip: speed, power or energy
    per distance (the buttons), a point per 15 s of moving (the mean); gaps where it stood
    still or had no GPS fix or power. Energy per distance spikes when slow: its axis goes to
    the 95th percentile. Zoom with + / − or two fingers, drag to move, Full for all; tap
    for the values;
  - **energy**: a point's energy is the drop of the Batrium's remaining Ah x the voltage
    (its own count of the shunt, 0.01 Ah: every bit of current, also between the app's
    samples and while it missed some), when that fits the point (the time sampled is the
    time that passed, the count went down: no recount at full); else the app's own count
    (power x time, about once a second). Each trip also keeps the Batrium's state of charge
    and remaining Ah at its start and end;
  - **Export / Import** (next to TRIPS; the file's format: TECHNICAL.md): the trips and the all-time log as a JSON file, through
    Android's file screen (Downloads, a USB stick, Drive ...; not in kiosk mode: switch it
    off first). Importing adds the trips this tablet doesn't have (by their start) and keeps
    whichever all-time log covers more distance (adding both would count trips twice).
  The demo (website) shows made-up figures and stores none of them.
- **12 V charger** (Victron Blue Smart): on the charger card (state, V, A) and in the battery
  details. Its Instant Readout key goes under Advanced (one field, saved as four T2
  settings and confirmed). The T2 link listens for it only while the TC charger is on (the two
  are on shore power together; not during a firmware update). While charging with the
  thrusters' bus quiet, it listens in bursts (1.5 s without a break every 6 s: it hears a
  charger that advertises once a second every time) and sends the battery to the app at
  most once a second instead of twice; with the thrusters' bus busy, the thrusters come
  first: a light listen (40 ms of every 320 ms), which can miss such a charger for a while.
  After 30 s without a reading it counts as not heard. The
  charger card's badge shows BLE next to CAN while it is heard, and the card turns to WARNING
  with its error number when it reports one.
- **Advanced motor parameters** (Basic tab, default off): the thruster details show 10
  everyday values; on, all 24 (cutbacks, modulation, voltages, status words, estimates).
  Off also means they aren't polled.
- **Tablet battery:** its charge, with ⚡ while charging; red below 20 %, amber below 40 %.
- **GPS:** with the number of satellites used in the fix: red below 5 (speed
  unreliable), amber 5–7, green 8 or more; grey without a fix. (Website version: by the
  stated accuracy, ≤ 5 m green, ≤ 15 m amber.)
- **Clock:** on the right.

### Website version

The same display in a browser, for a laptop or phone:
https://ispointless.github.io/T2_Gen4_Batrium_Link/app/

- **Browsers:** Chrome or Edge (computer, Android), Bluefy (iPhone, iPad): they have Web
  Bluetooth. Tap *Connect to a T2 link* and choose it in the browser's list.
- **View only:** the Basic tab (units, GPS) and the Display tab (stored in the browser)
  are there; nothing is changed on the T2 link (no Advanced, no Save on the T2, no
  controllers added). It does ask the T2 to poll the cards' values while it is connected.
- **Speed over ground:** from the device's location, if allowed.
- **Phones** (since 1.5.7): below 700 px wide or 500 px high (a phone upright or on its
  side) no boat drawing; cards, details and settings full width and scrolling. The page
  keeps clear of the notch and the home bar.
- **Full screen** (Basic tab, since 1.5.7): only where the browser lets a page ask for it;
  where it doesn't, the row is not shown.
- **Efficiency:** logged in that browser only, and only while the page is open and in front.
- **Demo:** `app/#demo`.

### Installing the T2 firmware from the browser

https://ispointless.github.io/T2_Gen4_Batrium_Link/ (Chrome or Edge on a computer)
installs the firmware over USB with ESP Web Tools. "Erase device" is ticked for a first
install; untick it to keep the T2's settings on a re-install. The bootloader, partition
table, OTA data and app are written separately, so without erasing, the stored settings
(NVS) stay.

### How it is built

- **Kotlin shell** (`app/src/main/java/…`):
  - `MainActivity`: a full-screen, landscape, always-on WebView;
  - `BleBridge`: Bluetooth LE (scan, connect, MTU 247, notifications, writes with
    retries);
  - `Updater`: GitHub releases, downloads, app install;
  - `Kiosk` + `AdminReceiver`: kiosk mode.
- **GPS:** `Gps` (the GPS receiver only, 1 Hz; no network location).
- **The screens are a web page** (`Gen4_Android_App/web`): `app/*.js` (one file per
  area: base, values, home, details, effview, settings, system, map, route, mapinfo, search, link, main),
  `router.js` (routing), `search.js`, `speedhold.js` (the speed under a bridge), `ble.js`, `fwimage.js`, `app.css`, `boats/`. `tools/build_web.py` joins
  them, with the protocol client, the fault texts and the default drawing, into one `app.js`
  in one function scope, for the app (Gradle runs it) and for the website. One scope, so that
  names a browser adds to the page (Bluefy's Web Bluetooth on the iPhone) cannot clash with
  ours; the build also refuses syntax newer than ES2018.
  - **Demo:** `index.html#demo` shows made-up values in any browser, for working on the
    screens without a T2.
- **Protocol:** the tested JavaScript client `shared/clients/js/gen4link.js`, copied in at
  build time.
- **Fault texts:** from `shared/components/gen4core/gen4_faults_table.c`.

### Troubleshooting

| Symptom | Check |
|---|---|
| "Looking for the T2 link…" stays | Is the T2 powered and awake? It wakes on thruster traffic. Bluetooth on? |
| Values grey | No new values for 3 s: node offline, T2 paused (DVT), or a slow connection |
| Thruster OFF while it runs | Node ID in Settings matches the controller? `nodes` on the T2 console shows what it hears |
| Battery OFF | `bms` on the T2 console: frames counted? Right bit rate (`bmskbit`)? Wiring on CAN A? |
| Many `bus-err` in `can` | Termination at both ends, CAN-H / CAN-L swapped, ground |
| Firmware update failed | Try again close to the T2. The T2 keeps its old firmware. |
