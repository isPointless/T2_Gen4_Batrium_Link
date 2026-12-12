# T2 Gen4 Batrium Link: technical overview

For builders and developers. Installing and using it: [README.md](README.md) and
[FUNCTION_GUIDE.md](FUNCTION_GUIDE.md).

Monitoring for a boat with two BorgWarner (Sevcon) Gen4 thrusters, a Batrium battery and a
TC (Elcon) charger:

| Part | Hardware | Does |
|---|---|---|
| **Gen4_Batrium_T2LINK** | LilyGO T-2Can FD (ESP32-S3) | reads the Gen4 controllers on CAN B (SDO, and their PDOs), the Batrium WatchMon and the charger on CAN A; serves everything over Bluetooth LE |
| **Gen4_Android_App** | Android tablet (Samsung Galaxy Tab Active3) | the display: boat screen, details, settings; kiosk mode; GPS speed; updates itself and the T2 link from GitHub releases |
| **web-flasher** (GitHub Pages) | any computer with Chrome / Edge | first install of the T2 link's firmware over USB; the display's website version (view only, Web Bluetooth) |

## Layout

```
VERSION                       one version for firmware and app
Gen4_Batrium_T2LINK/          firmware of the T2 link
  main/                       console, BLE service, TWAI, SPI CAN (MCP2518FD / MCP2515), battery bus, OTA, sleep
  boards/lilygo_t2can_fd.json PlatformIO board; partitions.csv: two OTA slots
Gen4_Android_App/             the Android app
  app/                        Kotlin: activity, Bluetooth LE bridge, updater, kiosk, GPS, map (MapLibre)
  app/src/main/assets/map     map style and label fonts (Noto Sans, OFL)
  web/                        the screens (index.html#demo: made-up values in any browser); app/: the code, one
                              file per area (build_web.py joins them into app.js); boats/: the default drawing
Gen4_T2LINK_DevKit/           (local only, not in git) simulators, host build of the core, bench tools
shared/
  components/gen4core         Gen4 over CANopen: SDO, discovery, polling, PDOs, views, faults, configuration
  components/gen4proto        the BLE data protocol (C)
  components/batrium          Batrium WatchMon and TC charger decoders
  clients/js                  JavaScript client of the protocol (used by the app)
  clients/esp32               BLE client component for an ESP32 display (not used now)
  PROTOCOL.md                 the data protocol
  tests/host                  host tests
  tools/                      fault table generator
tools/release.sh              build the release files (firmware .bin, app .apk), optionally publish
tools/build_web.py            the display's web files, for the app (Gradle runs it) or the website
tools/web_flasher.py          firmware parts + manifest for the browser flasher, and the website version
tools/make_map.sh             the offline maps and waterway networks per region (tools/regions.txt); .github/workflows/map.yml runs it monthly
tools/make_waterways.py       the routing network from OSM waterways and bridges (Geofabrik extract + osmium)
tools/fis_openings.py         bridge openings, clearances, hours, phone, VHF from Rijkswaterstaat FIS (open data)
tools/speed_rules.json        local speed limits where OSM has none (Amsterdam), applied by make_waterways.py
shared/components/victron     Victron Instant Readout decoder (12 V charger), with AES-128
web-flasher/index.html        the flasher page (ESP Web Tools); .github/workflows/pages.yml publishes it
docs/SOURCES.md               the documents the code is based on (the documents themselves are not in git)
private/                      not in git (see below)
```

## Build

```
cd Gen4_Batrium_T2LINK && pio run -t upload && pio device monitor
cd Gen4_Android_App && ./gradlew assembleRelease && adb install -r app/build/outputs/apk/release/app-release.apk
```

- **Android build:** needs JDK 17 and the Android SDK (platform 35). Put
  `sdk.dir=<path>` in `Gen4_Android_App/local.properties`.
- **Signing:** the app is signed with the key named in `private/android/keystore.properties`
  (not in git; without it, release builds get the debug key). **Every version must be signed with the same key**, or Android won't
  install it over the existing app. Keep a backup of the key file and its properties.

## Releases

```
tools/release.sh              release/t2link-<version>.bin, release/gen4boat-<version>.apk (clean build)
tools/release.sh --publish    and: create the GitHub release v<version>, remove the older releases,
                              deploy the website from main (gh CLI, logged in: gh auth login)
tools/release.sh --prune      only remove the older releases
python3 tools/web_flasher.py  the website locally (web-flasher/; serve it with python3 -m http.server)
```

**Making a release:**

1. Set the new version in `VERSION` (one version for the firmware and the app).
2. Run the tests (`shared/tests/host/run.sh`; in `shared/`: `node clients/js/test/test.js`).
3. Commit on `main`, tag it and push both: `git tag -a v<version> -m "..."`,
   `git push origin main v<version>`.
4. `tools/release.sh --publish`. It builds both, signed (the firmware with
   `private/firmware/`, the app with `private/android/`), creates the release with the two
   files, deletes every versioned release except the newest two (their git tags stay; the
   release `map` isn't touched), and starts the website workflow on `main`.

- **Why only two releases:** the app lists only the newest two, and a T2 link refuses
  firmware older than the version it ran before its newest (rollback limit, `ota.c`).
- **The app's view of a release:** it lists the GitHub releases and uses their `*.apk`
  and `*.bin` files.
- **The website:** `.github/workflows/pages.yml` (host tests, firmware build, flasher and
  display on GitHub Pages) runs only when started: by `--publish`, or by hand (Actions →
  Run workflow, on `main`). Not on the tag push: the github-pages environment deploys only
  from `main`. The page says `v<version>` when that tag exists and the firmware and app
  sources haven't changed since it, else "development build". One-time: Settings → Pages
  → Source: "GitHub Actions", and the secret `T2LINK_SIGNING_KEY`. The `.apk` is not
  built there (it needs the app's signing key).

## Not in this repository: `private/`

Kept locally in `private/` (gitignored as a whole):

| What | Where | Why |
|---|---|---|
| the app's signing key | `private/android/` (`keystore.properties`, `*.jks`) | secret; **keep a backup**: without it, updates can't be installed over the app |
| BorgWarner's EDS, dumps of the bench controller (serial number), bench logs, older code | `private/devkit/` (`data`, `logs`, `proposals`, `backup_*`) | not ours to publish. The Gen4 simulator finds the EDS there |
| datasheets, schematics, protocol documents | `private/docs/` | third-party; see `docs/SOURCES.md` for where to get them |

The Gen4 fault texts (`shared/components/gen4core/gen4_faults_table.c`, generated from
the fault list by `shared/tools/gen_fault_table.py`) are part of the repository.

## Status (2026-12-12, version 1.5.0)

**Verified on the boat (2026-12-12):**
- **Gen4s on CAN B:** both thrusters identified and polled.
- **Batrium Native 2.0 on CAN A:** standard IDs at base 10, all values (106 V, 77 %, cells,
  temperatures); in the Elcon profile (250 kbit/s) only its TC command 0x1806E5F4, every
  2.2 s (charge 113.6 V 15 A; stop = 0 A, control 1); it answers no remote requests.
- **Spoof:** in the Elcon profile the made-up charger status closes the "remote charger
  running" relay; in Native 2.0 the Batrium ignores it.
- **WiFi:** joined the WatchMon's own network; SoC, V, A (− while the thrusters ran, −7 A
  burst), Ah, cells, temperatures and states decoded from its broadcasts.

**Verified at home (bench, 2026-12-12):** WiFi against a WatchMon simulator (the boat's
recorded packets) on the home network with the tablet connected: about 5-7 % of the
broadcasts lost at a 50 ms BLE interval; a broken connection back with data in 7.5 s; the
WiFi networks set from the app; the battery card's grey / "--" without data; the route
planner's battery usage.

**Attack and failure tests (2026-12-12):**
- **Fuzzing** (AddressSanitizer, UBSan; 3 million inputs each): the BLE message decoder and
  fragments, the CAN Batrium and TC decoders, the WiFi UDP decoder, the configuration text,
  the charger control fed with all of it, the Victron decoder. No crash; found and fixed:
  NaN / infinite / impossible values from WiFi (now dropped; they would have spoilt the app's
  efficiency log for good).
- **Network:** no open TCP port, no ping answer; fake WatchMon packets from another device
  dropped; 1.1 million malformed, oversized and NaN packets from the WatchMon's own address:
  no crash, no memory change, no bad values.
- **BLE, through the paired tablet, past the app's checks:** with the lock on every setting,
  WiFi and charger request refused by the T2 itself; out-of-range and oversized fields refused
  (never cut); 150 garbage fragments: no effect.
- **Bad connections:** WiFi broken four times in a row, 60 % packet loss, silences of 5, 15 and
  45 s: back by itself each time. Bluetooth off for 70 s: the T2 turned WiFi off after 60 s;
  found and fixed: the app didn't reconnect after Bluetooth came back on (Android closes the
  connection without telling); now back within 6 s.
- **USB console:** wrong, negative, too large and too long arguments refused (fixed: a
  negative number was read as a huge one).

**Not verified yet:**
- **The spoof bursts** with shore power and the Batrium commanding charge (Elcon set-up).
- **The WatchMon on the boat's router** (RUT956; its client isolation must be off).
- **Course up from the compass**, and the direction bars from torque.
- **Sleep and the charger check** on the boat (without USB).

**Tests:**
- host tests: core 423, bus load 14, Batrium 74, charger control 2401, Victron 8,
  protocol 479 checks;
- JavaScript client: 1720 checks;
- all pass, and both builds are clean.

```
shared/tests/host/run.sh                     (from the repository root)
node clients/js/test/test.js                 (run in shared/)
```

## Load and priorities

**Thruster CAN bus (250 kbit/s).** Estimated load from our own reads (less when the
controllers' PDOs carry some of the values, none while nobody listens):
- boat screen, default cards: about 75 reads per second, ~8 % (the app's settings >
  Display shows the estimate for the cards as set up);
- a thruster's details: about 95 per second, ~10 %.

On top of that comes whatever the controllers exchange themselves (PDOs).

**Who goes first:** on CAN the lowest identifier wins.

| Traffic | Identifiers | Priority |
|---|---|---|
| NMT / SYNC / EMCY | 0x000–0x0FF | highest |
| PDOs | 0x180–0x57F | high |
| SDO responses / requests (our polling) | 0x580–0x67F | lower |
| Heartbeats | 0x700+ | lowest |

- **Our reads use the gaps.** A PDO that is ready always goes before them, and a frame that
  loses arbitration is simply sent again as soon as the bus is free.
- **The only delay a PDO can get from us** is waiting for a frame that has already
  started: at most one frame, about 0.5 ms at 250 kbit/s. Any CAN node causes that.
- **On a busy bus we wait, the PDOs don't.** Our reads get slower (`late` in `mon list`).
- **Exception:** a PDO given a custom identifier above 0x600 would lose to our requests.

**Measuring it:** `busload` on the T2LINK console shows the thruster bus load per kind of
traffic (NMT/SYNC/EMCY, PDO, SDO, heartbeat, other) and our own share:
- over 10 s and over the last second;
- the peak since start (`busload reset` clears it).

`can` and `status` show a one-line summary.

**BLE.** About 25–30 notifications per second, ~1.1 kB/s, including the battery (up to 4
per second). One notification per message, as both sides negotiate a 247-byte MTU. The
Android app asks for a 247-byte MTU and high connection priority (Android: an 11.25–15 ms
interval).
