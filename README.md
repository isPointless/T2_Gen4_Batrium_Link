# T2 Gen4 Batrium Link

**A dashboard for an electric boat on an Android tablet.** It shows your Gen4 thrusters
(speed, power, temperatures, faults), your Batrium battery (charge, power, current) and
your charger, plus the boat's speed from the tablet's GPS.

## What it is

Two parts work together:

1. **The T2 link:** a small board (a LilyGO T-2Can FD) that you connect to the boat's two
   CAN buses. It listens to the thrusters' motor controllers (BorgWarner/Sevcon Gen4),
   the battery management (Batrium WatchMon) and the charger (TC / Elcon), and sends what
   it reads over Bluetooth.
2. **The app:** runs on an Android tablet at the helm and shows a drawing of your boat,
   with a card for each part next to it. Tap a card for the details, such as fault
   messages with their cause and what to do.

**Why:** the motor controllers and the battery already know everything about your boat,
but they don't show it. This puts it in front of you, without changing anything on the
controllers. The T2 link only reads; it never drives the thrusters.

It sleeps when the boat is off and wakes up by itself when you switch the thrusters on.
Asleep it still draws about 12 mA, which adds up over a long lay-up: see
[Power use](#power-use).

A second screen shows an **offline map** of the water with your boat on it, its course and
speed, next to the most important figures (swipe left or right on the boat screen).

There is also a **website version** of the display, to look at the boat from a laptop or
phone. It only shows data, laid out as set in the app; settings are changed in the app.

## What you need

- a **LilyGO T-2Can FD** board, and a USB-C data cable;
- an **Android tablet** (Android 8 or newer; made for the Samsung Galaxy Tab Active3);
- a **computer with Chrome or Edge**, once, to put the software on the board;
- wires to the boat's two CAN buses, and power for the board (12–24 V, or USB-C).

## Step 1: put the software on the T2 link (once)

1. On the computer, open **https://ispointless.github.io/T2_Gen4_Batrium_Link/** in
   Chrome or Edge.
2. Plug the T2 link into the computer with the USB-C cable.
3. Click **Install firmware**, choose `USB JTAG/serial debug unit` in the list, and click
   *Connect*.
4. Leave **Erase device** ticked and wait about a minute. The board restarts by itself
   when it's done.

Later updates don't need the computer: the app installs them over Bluetooth.

## Step 2: connect it to the boat

The T2 link has two CAN connectors:

| Connector | Goes to |
|---|---|
| **CAN B** | the thrusters' CAN bus (the Gen4 controllers) |
| **CAN A** | the battery's CAN bus (the Batrium WatchMon, and the charger if it has CAN) |

- **Wiring:** on each connector, connect CAN H to CAN H, CAN L to CAN L, and GND to the
  bus's ground.
- **Ends of the bus:** a CAN bus needs a 120 Ω resistor at each of its two ends. The board
  has one built in on each connector, and it **can't be switched off** (no jumper or
  switch). So put the T2 link at one end of each bus, and remove or switch off the
  terminator that was at that end (e.g. a terminating plug, or a device's own termination).
  A bus with three terminators (about 40 Ω instead of 60 Ω between CAN H and CAN L, measured
  with everything off) gives errors.
- **Power:** 12–24 V on the screw terminal, or a 5 V USB-C supply.

More detail, including bit rates and what to do if the charger and the battery talk at
different speeds: [FUNCTION_GUIDE.md](FUNCTION_GUIDE.md).

## Step 3: install the app on the tablet

1. On the tablet, open
   **https://github.com/isPointless/T2_Gen4_Batrium_Link/releases/latest** and download
   the `gen4boat-….apk` file.
2. Open the downloaded file. Android asks whether to allow installing from this source:
   allow it, then tap *Install*.
3. Start **Gen4 Boat**. Allow Bluetooth (to reach the T2 link) and location (for the
   speed from the GPS).
4. The app finds the T2 link by itself (`Gen4Link-…`) and connects.

> **Bluetooth PIN: `654321`**
>
> The T2 link only talks to devices that are paired with this PIN (it can't be switched
> off). The app enters it by itself. A laptop or phone with the website version asks for it
> once. Change it in the app: Settings → Basic → *Change Bluetooth PIN*; the T2 link then
> forgets every device paired before, so each has to pair again with the new PIN.

**Once the boat is set up:** lock the hardware settings in the app (Settings → Advanced →
Lock). The CAN bit rates, the charger and sleep settings, the Bluetooth PIN and the boat name can
then no longer be changed over Bluetooth, not even by someone who knows the PIN. Only USB
unlocks them: "Settings lock" on the flasher page, with the T2 link on a computer.

## Step 4: set it up for your boat

Open the settings (⚙ at the top right). There are four tabs:

| Tab | What you set there |
|---|---|
| **Display** | your boat's name; your own boat drawing if you like (an SVG file: [how to make one](docs/BOAT_DRAWING.md)); which thrusters you have (up to 3, each with its node ID); what each card shows |
| **Basic** | units (kW or W, km/h or knots); the screen; the T2 link: connection, the Bluetooth PIN and the boat name it shows up under in Bluetooth, sleep on or off, the charger check; About (versions, a QR code to this manual, credits and licences) |
| **Advanced** | technical settings, in four parts: CAN &amp; controllers (bit rates, Batrium address, polling, thruster directions), Sleep (when, the charger check's listening time, the battery wake-up), Chargers (TC charger control and its test, the Victron 12 V key) and Lock: only change these if you know you need to |
| **Updates & kiosk** | new versions of the app and the T2 link (from GitHub); the offline map (download over Wi-Fi, about 830 MB); kiosk mode, so the tablet only runs this app |

- **Saving:** settings stored on the T2 link are only sent when you press **Save**. The
  app shows a ✓ once the T2 link has confirmed each one. On the Display tab, Save also
  tells the T2 link which controllers to read, and stores the cards on the T2 link: every
  tablet, phone or website that connects to it shows the same. The app keeps a copy per
  T2 link, so it also works between boats.
- **Updates:** nothing is installed or flashed until you confirm.
- **Time to set up:** after the T2 link is first powered up, it stays awake for 5 minutes,
  so you can connect and set things up even with the thrusters off.

## Advanced: controller set-up through DVT (optional)

The T2 link works with the controllers as delivered. Two optional changes make it lighter
on the bus and let DVT work alongside it.

**An SDO server of its own** for the T2 link, per controller (node ID `n`), in `0x1201`
(SDO server 2):

| Sub | Value | Node 1 | Node 2 |
|---|---|---|---|
| 1 (request, to the controller) | `0x680 + n` | `0x681` | `0x682` |
| 2 (answer, from the controller) | `0x6A0 + n` | `0x6A1` | `0x6A2` |

The T2 link finds and uses it by itself. DVT then keeps the default server (`0x600 + n` /
`0x580 + n`) to itself.

**Values in PDOs:** map the values you show to a transmit PDO. The T2 link reads which
TPDOs are enabled and takes those values from them instead of polling them; any COB-ID
works. The ones on the home screen:

| Value | Register |
|---|---|
| speed | `0x606C` |
| battery voltage / current | `0x5100` sub 1 / sub 2 |
| torque | `0x4602` sub 12 |
| demand % (the side bars) | `0x6074` |
| heatsink / motor temperature | `0x5100` sub 4 / `0x4600` sub 3 |

All registers the T2 link reads, with their scaling:
[shared/components/gen4core/gen4_signals.c](shared/components/gen4core/gen4_signals.c).

## The website version

Open https://ispointless.github.io/T2_Gen4_Batrium_Link/app/ in Chrome or Edge (on a
computer or Android), or in the **Bluefy** browser on an iPhone or iPad. Tap *Connect*
and choose the T2 link; the first time, the browser asks for the PIN (654321 unless you
changed it). To try it without a boat, open `app/#demo`.

## Power use

Measured on the board's supply at 13 V (a 12 V LiFePO4 battery, 4S):

| State | Current |
|---|---|
| awake, no CAN traffic | about 52 mA |
| asleep | about 11.7 mA |

**Why the sleep current is this high:** the board itself mostly sleeps. The ESP32 draws
about 10 µA in deep sleep, and the CAN A controller is put to sleep too. The rest goes
to the T-2Can FD's two isolated CAN transceiver modules (Mornsun TD501MCAN, each with a
built-in isolated DC-DC converter) and to the board's 5 V regulator. The transceivers are
wired straight to the 5 V supply, with no pin to switch them off, so the firmware can't
lower this. The CAN B transceiver must stay powered anyway: thruster traffic on it is
what wakes the T2 link.

**Charger check:** by default (`chgcheck` 5 min, `chglisten` 5 s) the T2 link wakes every
5 minutes for about 6 s to listen for the shore charger. That adds about 0.8 mA on
average, so about 12.5 mA in all. With `chgcheck` 0 (never) it stays at 11.7 mA.

**Over time** (charge taken from whatever feeds the board):

| Asleep for | Charger check off (11.7 mA) | Charger check every 5 min (12.5 mA) |
|---|---|---|
| 1 day | 0.3 Ah | 0.3 Ah |
| 1 week | 2.0 Ah | 2.1 Ah |
| 1 month | 8.4 Ah | 9.0 Ah |
| 3 months | 25.6 Ah | 27.3 Ah |
| 6 months | 51 Ah | 55 Ah |

At 13 V, one month is about 110–120 Wh: about 8–9 % of a 100 Ah 4S LiFePO4 battery, and
about half of it over six months. Time awake (thrusters on, charging, an app connected) comes on
top, at about 52 mA.

**For a long lay-up:** switch the T2 link's power off (the boat's main switch, or a
switch or fuse in its supply). It needs nothing when it starts again. To get the sleep
current down without a switch, the board's power would need changing: for example, power
the T2 link from a supply that is only live when the thrusters are switched on (or the
charger is on).

## More

- **How everything works, every setting and console command:** [FUNCTION_GUIDE.md](FUNCTION_GUIDE.md)
- **For developers (layout, building, releases, status):** [TECHNICAL.md](TECHNICAL.md)
- **The Bluetooth data protocol:** [shared/PROTOCOL.md](shared/PROTOCOL.md)

## Licence

[PolyForm Noncommercial 1.0.0](LICENSE): free to use, change and share for any
noncommercial purpose (your own boat, hobby, research, education). **Selling it, or using
it commercially, needs the author's permission:** ask via the GitHub repository.

The Gen4 fault texts (`shared/components/gen4core/gen4_faults_table.c`) come from
BorgWarner's fault list for the Gen4 controllers; they are not covered by this licence.
Gen4, Sevcon, BorgWarner, Batrium, WatchMon, LilyGO and TC are names of their owners.
