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

It sleeps when the boat is off, so it doesn't drain the battery, and wakes up by itself
when you switch the thrusters on.

A second screen shows an **offline map** of the water with your boat on it, its course and
speed, next to the most important figures (swipe left or right on the boat screen).

There is also a **website version** of the display, to look at the boat from a laptop or
phone. It only shows data; settings are changed in the app.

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
  has one on each connector, so put the T2 link at one end of each bus.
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

## Step 4: set it up for your boat

Open the settings (⚙ at the top right). There are four tabs:

| Tab | What you set there |
|---|---|
| **Display** | your boat's name; your own boat drawing if you like (an SVG file: [how to make one](docs/BOAT_DRAWING.md)); which thrusters you have (up to 3, each with its node ID); what each card shows |
| **Basic** | units (kW or W, km/h or knots); screen brightness; how the T2 link sleeps; the Bluetooth PIN |
| **Advanced** | CAN bit rates and other technical settings: only change these if you know you need to |
| **Updates & kiosk** | new versions of the app and the T2 link (from GitHub); the offline map (download over Wi-Fi, about 830 MB); kiosk mode, so the tablet only runs this app |

- **Saving:** settings stored on the T2 link are only sent when you press **Save**. The
  app shows a ✓ once the T2 link has confirmed each one. On the Display tab, Save also
  tells the T2 link which controllers to read.
- **Updates:** nothing is installed or flashed until you confirm.
- **Time to set up:** after the T2 link is first powered up, it stays awake for 5 minutes,
  so you can connect and set things up even with the thrusters off.

## The website version

Open https://ispointless.github.io/T2_Gen4_Batrium_Link/app/ in Chrome or Edge (on a
computer or Android), or in the **Bluefy** browser on an iPhone or iPad. Tap *Connect*
and choose the T2 link; the first time, the browser asks for the PIN (654321 unless you
changed it). To try it without a boat, open `app/#demo`.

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
