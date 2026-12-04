

# Icinga-lighthouse 🚨
**A robust, industrial-grade ESP32 monitor for Icinga2, running on LilyGO T-Relay.**


![Image ilustration project ](/docfiles/icinga-lighthouse.png)

icinga-lighthouse turns a LilyGO T-Relay board into a physical alarm system for your infrastructure. It monitors both Services (Critical) and Hosts (Down) through the **Icinga DB Web JSON API** (Icinga *Web*, not the Icinga 2 core API) — so acknowledged, in-downtime and flapping problems are filtered out server-side and never trip the siren. A problem must also be confirmed over several consecutive polls before the siren (Relay 1) fires, with a smart reminder logic afterwards.
-----

## 🌟 Key Features

  * **Dual Monitoring:** Checks the Icinga DB Web API for *Critical Services* AND *Down Hosts* — plus an optional **custom** Icinga DB Web query.
  * **Simple setup:** enter just the Icinga Web server address; the problem URLs are built for you (and shown pre-filled under *More options*, where you can edit each URL by hand).
  * **Error log:** the dashboard lists the latest Icinga query errors (HTTP code / connection error / not JSON, the URL and the start of Icinga's reply); repeats are counted.
  * **Finds itself on the network:** announces the DHCP hostname `lighthouse` and mDNS — open **http://lighthouse.local** (WiFi).
  * **Kiosk / anonymous Icinga:** untick *Requires login* to query Icinga Web without credentials.
  * **Noise-free by design:** Server-side filters (`is_acknowledged=n`, `in_downtime=n`, `is_flapping=n`) mean acknowledged / muted / flapping problems are ignored.
  * **Confirmation threshold:** A problem must be seen *N* polls in a row (default **3**, configurable) before the siren fires — debounces transient/false positives. While confirming, the device polls at a faster "recheck" cadence instead of waiting a full interval.
  * **Business-hours schedule:** Optionally mute the siren outside a schedule of up to 4 day+hour blocks (e.g. Mon–Fri 06–18 *and* Sat 08–14). Alerts are still shown; only the relay is silenced. Pick your **time zone** from a list — daylight saving time is handled automatically.
  * **Accurate clock (NTP):** time from **METAS** (Swiss official time), the CH / Europe / global NTP pools or your own server — over WiFi *and* Ethernet. Icinga's HTTP `Date` header remains the fallback.
  * **Alarm countdown:** the dashboard says what the siren does next and when — *sounding: 7 s left*, *pause — next reminder at 20:51 (in 12:34)*, *muted outside business hours — siren from Mon 06:00*, or *next check in 8 s* while confirming.
  * **Smart Alarm Logic:**
    1.  **Initial Alarm:** Continuous siren for a set time (e.g., 30s).
    2.  **Cooldown:** Silence to preserve sanity.
    3.  **Reminder:** Short bursts (e.g., 15s) every few minutes if the issue persists.
  * **Safe Mode Architecture:**
      * **No Bootloops:** Connection failures do not crash the device.
      * **Brownout Protection:** Disabled brownout detector to handle power spikes from relays.
      * **Heap JSON:** Uses dynamic memory allocation to prevent stack overflows.
      * **Self-healing network fallback:** if every link goes down (Ethernet unplugged and/or WiFi drops), the device raises its own config AP (`icinga-lighthouse-cfg`) so it stays reachable for reconfiguration — this is re-checked live, so it still triggers even after a WiFi hot-standby connection has previously succeeded, and WiFi keeps retrying in the background in the meantime.
  * **Ethernet (W5500) with WiFi fallback:** Auto-detects the LilyGo T-Relay W5500 shield (H671); if present it is used automatically, otherwise the device falls back to WiFi. Selectable in the panel (Auto / Disabled).
  * **DHCP or static IP:** set separately for WiFi and for Ethernet.
  * **USB serial console:** configure the device over the USB cable when the network setup is broken — WiFi, Ethernet, static IP, logins, Icinga, NTP — with an optional split screen that keeps a small live log window at the bottom.
  * **Web Configuration Panel:** a modern dark, mobile-first panel (Dashboard / Settings / System) with a live-updating status; works offline in AP mode. Everything is configurable there (WiFi, Ethernet, Icinga, timings, schedule, time zone, language).
  * **Multi-language:** **English** and **Polish**, switchable in the panel.
  * **Long-uptime hardening:** hardware task watchdog, bounded TLS handshake, a failed poll never clears an active alarm, WiFi keeps reconnecting after a slow router boot, and the setup AP closes itself once the network is back.
  * **Manual Test Mode:** Physical buttons in Web UI to toggle relays manually (pauses automation for 60s).

-----

## UX

![Image  ux](/docfiles/1.png)

## 🛠️ Hardware & Pinout

**Device:** LilyGO T-Relay (4-Channel ESP32)

| Component | GPIO Pin | Description |
| :--- | :--- | :--- |
| **Relay 1** | **GPIO 21** | **Main Alarm (Siren/Light)** |
| Relay 2 | GPIO 19 | *Disabled / Spare* |
| Relay 3 | GPIO 18 | *Disabled / Spare* |
| Relay 4 | GPIO 05 | *Disabled / Spare* |
| **Status LED** | **GPIO 25** | System Heartbeat / Error Indicator |

### 🔌 Wiring the Siren

> 📐 Full **power & beacon wiring diagram** (24 V supply, mains switch, Osram beacon):
> [`docs/wiring.md`](docs/wiring.md).

Connect your visual/audio signaling device to **Relay 1**:

1.  Connect Power Source (+) to **COM** (Common).
2.  Connect Siren (+) to **NO** (Normally Open).
3.  *The siren will only activate when the alarm is triggered.*

### 🌐 Ethernet — LilyGo T-Relay W5500 Shield (H671)

Plug in the W5500 shield and the device uses wired Ethernet automatically
(DHCP), falling back to WiFi if the shield is absent or the cable is unplugged.
It can be forced off in the panel (Ethernet mode → *Disabled*). Pinout (T-Relay-4):

| W5500 | GPIO | | W5500 | GPIO |
| :--- | :--- | :--- | :--- | :--- |
| SCLK | 22 | | CS | 27 |
| MISO | 13 | | RST | 23 |
| MOSI | 26 | | INT | 36 |

> These pins do not collide with the relays (21/19/18/5) or status LED (25).
> Uses the WIZnet **Ethernet** Arduino library (the ESP32 core 2.x built-in
> `ETH` has no SPI/W5500 support). icingadb-web is queried over plain HTTP on
> the Ethernet path.

-----

## 🧠 Application Logic (Mermaid Diagram)

This flowchart illustrates the core loop of the `icinga-lighthouse` firmware.

```mermaid
graph TD
    Start([System Boot]) --> Init[Disable Brownout & Init WiFi]
    Init --> Loop{Main Loop}

    %% Status LED Logic
    Loop --> LED[Update Status LED]
    LED -- Fast Blink --> ErrState[Error / No Connection]
    LED -- Slow Blink --> OKState[System OK]

    %% Manual Override Check
    Loop --> ManCheck{Manual Mode?}
    ManCheck -- Yes --> WebCtrl[Handle Web Buttons Only]
    WebCtrl --> Loop

    %% Automatic Logic
    ManCheck -- No --> WiFiCheck{WiFi Connected?}
    
    WiFiCheck -- No --> SetErr[Set Network Error Flag]
    WiFiCheck -- Yes --> PollTime{Poll Interval?}
    
    PollTime -- No --> Logic
    PollTime -- Yes --> CheckSvc[GET Icinga Services]
    
    CheckSvc -- Critical Found --> AlarmSet[Set Alarm ACTIVE]
    CheckSvc -- OK --> CheckHost[GET Icinga Hosts]
    
    CheckHost -- Down Found --> AlarmSet
    CheckHost -- OK --> AlarmClear[Set Alarm INACTIVE]
    
    %% Relay Logic Machine
    AlarmSet --> Logic
    AlarmClear --> Logic
    SetErr --> Logic
    
    subgraph Relay State Machine
    Logic[Update Relay Logic] --> StateCheck{Current State}
    StateCheck -- Idle --> R_Idle[Relay OFF]
    R_Idle -- Alarm Active --> R_Init[Relay ON - Initial]
    R_Init -- Time limit reached --> R_Cool[Relay OFF - Cooldown]
    R_Cool -- Reminder time reached --> R_Rem[Relay ON - Reminder]
    R_Rem -- Time limit reached --> R_Cool
    end
    
    Logic --> Loop
```

-----

## 🚦 Status Indicators

The onboard LED (GPIO 25) indicates the current health of the monitor:

  * **🟢 Slow Blink (1s):** System OK. Connected to WiFi and Icinga API reachable.
  * **🔴 Fast Blink (0.2s):** Error. WiFi disconnected OR Icinga API unreachable (check IP/Port).

-----

## ⚙️ Configuration Guide

1.  Connect the device to power.
2.  If not configured, connect to WiFi AP: `icinga-lighthouse-cfg` (Pass: `admin123`).
3.  Open `http://192.168.4.1` (or `http://lighthouse.local` / the assigned IP once it is on your WiFi).
4.  Login (Default: `admin` / `admin`).

### API Setup

The device talks to **Icinga Web 2 / Icinga DB Web** (default port 8080). In the panel's **Icinga** card:

  * **Simple:** enter the server address only, e.g. `http://192.168.1.100:8080` (a path prefix such as `/icingaweb2` is fine). The Services and Hosts URLs below are derived from it.
  * **More options:** set the **Services URL**, **Hosts URL** and an optional **Custom URL** yourself. The custom URL must be an Icinga DB Web list endpoint returning JSON (e.g. `/icingadb/services?servicegroup.name=db&service.state.soft_state=2&service.state.is_acknowledged=n&limit=1`); any result counts as a problem. If the custom query fails it is shown as a warning only and does not mark Icinga as unreachable.
  * **Requires login:** when ticked, HTTP Basic auth with an Icinga Web login is sent; untick it for kiosk / anonymous Icinga Web access.

Details: `http://` and `https://` are both supported (https uses an insecure/no-verify TLS connection). `limit=1` keeps the response tiny — the device only needs to know whether *any* unhandled problem exists.

  * **Services URL:** unhandled CRITICAL services.
      * *Example:* `http://192.168.1.100:8080/icingadb/services?service.state.soft_state=2&service.state.is_acknowledged=n&service.state.in_downtime=n&service.state.is_flapping=n&limit=1`
  * **Hosts URL:** unhandled DOWN hosts.
      * *Example:* `http://192.168.1.100:8080/icingadb/hosts?host.state.soft_state=1&host.state.is_acknowledged=n&host.state.in_downtime=n&host.state.is_flapping=n&limit=1`
  * **Web User / Pass:** an Icinga Web 2 login (e.g. `admin` / `admin` in the test-env).

> Note: Icinga DB Web is served at the web root (`/icingadb/...`), not under `/icingaweb2/...`, on the official container image.

### Timings & Logic

  * **Poll Interval:** normal query cadence (e.g. 30s).
  * **Fast recheck on problem:** while a fresh problem is being confirmed, poll this fast instead (e.g. 10s).
  * **Confirm threshold:** consecutive problem polls required before the siren fires (default 3).
  * **Alarm Duration:** how long the siren screams initially (e.g., 30s).
  * **Reminder Interval:** how often to remind if the error persists (e.g., every 5 min).
  * **Reminder Duration:** how long the reminder scream lasts (e.g., 15s).

During an alarm the dashboard's *Status* card counts down live: how long the siren still
sounds, when the next reminder comes (and in how long), or — outside business hours — when
the schedule will let the siren sound again. While a fresh problem is being confirmed it
shows the time to the next check. The device only sends the phase and the seconds left in
`/api/status`; the browser does the per-second counting, so this costs the ESP32 nothing.
The *at HH:MM* time is shown in the browser's own clock.

### Business Hours (siren schedule)

The siren can be restricted to a schedule built from up to **4 time blocks**. Each block
is a set of days (tick **Mon–Sun** individually) plus an hour window (**From/To**, To is
exclusive, and To < From spans midnight). The siren is allowed when *now* matches **any**
block — so you can mix rules like *Mon–Fri 06:00–18:00* **and** *Sat 08:00–14:00*. A block
with no days ticked is off; with the whole schedule off the siren runs 24/7.

Alerts are still *detected and shown* in the UI outside the schedule; only the relay is
kept silent. Choose your **time zone** (e.g. *Europe/Warsaw*); summer/winter time is applied
automatically. Fixed `UTC±N` zones are also available, and a v5.3 UTC offset is migrated to
the matching one on upgrade.

### Time (NTP)

*Settings → Business hours → Time server (NTP)*:

| Choice | Server |
|---|---|
| METAS (Switzerland) | `ntp.metas.ch` — official Swiss time |
| Pool: Switzerland | `ch.pool.ntp.org` |
| Pool: Europe | `europe.pool.ntp.org` |
| Pool: global (default) | `pool.ntp.org` |
| Custom… | any host name or IP, e.g. a time server in your LAN |
| Off | time from Icinga only |

The device syncs once the network is up, then every hour (after a failure it retries every
60 s). It uses its own small NTP client, so it works over **WiFi and the W5500 Ethernet**
alike (the ESP32's built-in SNTP only works on WiFi). While an NTP sync is less than 2 h old,
Icinga's `Date` header is ignored; if NTP stops answering, the clock falls back to Icinga.
The *Device time* card shows the source, e.g. *Time: NTP ntp.metas.ch, synced 3 min ago*.
NTP needs outgoing UDP port 123.

### Network: DHCP or static IP

WiFi and Ethernet each have an *IP address* choice: **DHCP** or **Static** (IP, mask,
gateway, DNS — an empty DNS uses the gateway). A save with an invalid static address is
refused as a whole (nothing is written, no restart). Careful: a static address outside your
subnet still joins the WiFi, but nobody can reach the device — use the USB console
(`wifi dhcp`, `save`) to recover.

-----

## 🖥️ USB serial console (emergency setup)

When the network settings are broken (wrong WiFi, bad static IP, forgotten panel password)
plug the board into a computer with the USB cable and configure it from a terminal.
115200 baud, no login (physical access already allows reflashing anyway).

### Connect

**macOS** — find the port and open it with `screen`:

```bash
ls /dev/cu.*                      # e.g. /dev/cu.wchusbserial58750009841 or /dev/cu.usbserial-XXXX
screen /dev/cu.wchusbserial58750009841 115200
```

**Linux:** `screen /dev/ttyUSB0 115200` (or `minicom -D /dev/ttyUSB0 -b 115200`; your user
needs the `dialout` group). **Windows:** PuTTY → *Serial*, `COMx`, speed `115200`.

- Opening the port **restarts the board** (the USB chip pulses the reset line). Wait ~15 s,
  press **Enter**, type `help`. The siren goes quiet for a moment; an active alarm comes
  back after it is confirmed again.
- Only **one program** can use the port: close `screen` before flashing firmware.

### Leave `screen`

- **Ctrl-A**, then **K**, answer **y** — ends the session and frees the port.
- If `ui on` is active, type `ui off` first; if the terminal is left in an odd state, type `reset`.
- **Ctrl-A**, then **D** only *detaches* — the port stays busy. Re-attach with `screen -r`, or
  kill it: `screen -ls`, then `screen -X -S <id> quit`.

### Commands

Changes are **staged** until `save` (which writes them and restarts); `discard` drops them;
`show` marks unsaved keys with `*`. Passwords are never printed and are echoed as `*`.

| Command | What it does |
|---|---|
| `help` | list of commands |
| `status` | state, alarm phase, link + IP, Icinga result, time + its source, uptime |
| `show` | current settings (passwords only as *set / empty*) |
| `wifi ssid <name>` / `wifi pass <pw>` | WiFi network (names with spaces are fine) |
| `wifi off` | clear the WiFi settings (the setup AP still comes up when there is no link) |
| `wifi dhcp` / `wifi static <ip> <mask> <gw> [dns]` | WiFi addressing |
| `eth on` / `eth off` | use the W5500 when present / force WiFi |
| `eth dhcp` / `eth static <ip> <mask> <gw> [dns]` | Ethernet addressing |
| `admin user <u>` / `admin pass <p>` | web panel login |
| `icinga url <http://server:port>` | Icinga Web address (switches to *Simple* setup) |
| `icinga user <u>` / `icinga pass <p>` / `icinga login on\|off` | Icinga Web credentials / kiosk access |
| `ntp <host>` / `ntp off` | time server, e.g. `ntp.metas.ch` |
| `ui on` / `ui off` | split screen (below) |
| `log on` / `log off` | poll / error log lines on the console |
| `save` · `discard` · `reboot` | apply + restart · drop staged changes · restart |
| `factory-reset yes` | erase **all** settings and restart |

Example — get back on the network with a fixed address:

```
> wifi ssid Office WiFi
> wifi pass ********
> wifi static 10.10.100.50 255.255.255.0 10.10.100.1
> show
> save
```

### Split screen with a log window (`ui on`)

`ui on` divides the terminal: commands and settings scroll at the top, and a fixed window at
the bottom keeps the last 6 log lines (Icinga polls, errors, NTP), redrawn in place so they
never interrupt your typing. The terminal size is detected automatically. Needs a terminal
that understands ANSI escape codes — `screen`, `minicom`, PuTTY, macOS Terminal / iTerm.
The Arduino IDE Serial Monitor does not: use the plain mode there.

In plain mode, log lines are held back for 2 minutes after your last keystroke, so they
don't land in the middle of a command; `log off` silences them completely.

-----

## 🚀 Deployment

The firmware is a single Arduino sketch (`trelaylaatern.ino`) for the ESP32. Flash it
with **PlatformIO** (CLI, scriptable) or the **Arduino IDE**. Libraries: `ArduinoJson`
(always) and `Ethernet` / WIZnet (only for the W5500 shield).

### Quick start — helper scripts (macOS / Linux)

Two scripts wrap the whole flow (they generate an isolated PlatformIO project in
`.build/`, which is gitignored):

```bash
./build.sh                 # compile only
./flash.sh                 # build + auto-detect the serial port + upload
./flash.sh --monitor       # ...and open the serial monitor afterwards
./flash.sh --erase         # also wipe NVS (clears saved WiFi/Icinga config)
./flash.sh /dev/ttyUSB0    # force a specific port (or set PORT=...)
```

`flash.sh` auto-detects the port (`cu.usbserial*` / `SLAB` / `wchusbserial` on macOS,
`ttyUSB*` / `ttyACM*` on Linux). Needs PlatformIO: `brew install platformio` or
`pipx install platformio`. The manual steps below do the same thing by hand.

### Option A — PlatformIO CLI (macOS / Linux / Windows)

```bash
# 1) Install PlatformIO Core
#    macOS:  brew install platformio        (or: pipx install platformio)
#    Linux:  pipx install platformio        (or: pip install --user platformio)

# 2) Create a project that points at this sketch
mkdir -p build/src && cp trelaylaatern.ino build/src/main.ino
cat > build/platformio.ini <<'INI'
[env:esp32dev]
platform = espressif32
board = esp32dev
framework = arduino
monitor_speed = 115200
upload_speed = 115200          ; some USB-serial bridges fail at 921600
lib_deps =
  bblanchon/ArduinoJson@^6.21.3
  arduino-libraries/Ethernet@^2.0.2
INI

# 3) Find the serial port
#    macOS:  ls /dev/tty.usbserial-*   or  /dev/tty.SLAB_USBtoUART
#    Linux:  ls /dev/ttyUSB*           (add yourself to the 'dialout' group)

# 4) Build, flash, watch the log
cd build
pio run                                              # compile
pio run -t upload --upload-port /dev/tty.usbserial-XXXX
pio device monitor -b 115200 -p /dev/tty.usbserial-XXXX
```

> Tip: a fresh board boots into a WiFi access point `icinga-lighthouse-cfg`
> (password `admin123`); open `http://192.168.4.1` to configure it. To start from
> known defaults instead, wipe stored settings first: `pio run -t erase`.

### Option B — Arduino IDE (macOS / Linux / Windows)

1. Install the **ESP32 board package** (Boards Manager → "esp32" by Espressif).
2. Install libraries (Library Manager): **ArduinoJson**, and **Ethernet** (WIZnet) for the shield.
3. Board: **ESP32 Dev Module**. Port: your USB-serial device.
4. Open `trelaylaatern.ino` and click **Upload**.

### Option C — flash a prebuilt binary with esptool (any OS)

```bash
pip install esptool
esptool.py --port /dev/tty.usbserial-XXXX --baud 115200 write_flash 0x10000 firmware.bin
```

### First-run configuration

(No network at all? Use the [USB serial console](#%EF%B8%8F-usb-serial-console-emergency-setup).)

1. Connect to the AP `icinga-lighthouse-cfg` (or reach the device IP if it already has
   Ethernet/WiFi) and open the web panel (default login `admin` / `admin`).
2. In **Settings** set WiFi (or just plug in the W5500 shield for auto Ethernet), the Icinga
   server address (tick *Requires login* + user/password if needed), timings, confirm
   threshold, business hours and time zone. Save → the device reboots.

### Try it without hardware (Docker/Podman test-env)

A full Icinga DB stack **and** a virtual ESP32 running this exact firmware are in
[`test-env/`](test-env/README.md):

```bash
cd test-env
docker-compose --profile icinga up -d --build   # Icinga DB stack (web on :8080)
./scripts/seed.sh                               # test objects
docker-compose --profile sim up -d --build      # virtual ESP32
./scripts/set-critical.sh                       # fire an alert; watch the relay react
docker logs -f il-esp32-sim | grep -E 'checkIcinga|RELAY'
```

-----

## 🔒 Security notes

- **Brute-force protection:** the web panel throttles every failed login (~0.8 s) and
  locks out after 5 wrong attempts in a row for 60 s (HTTP 429). The lockout is global
  and auto-expires — a sustained guessing attack briefly locks the panel for everyone,
  which is the intended trade-off on a single-admin device.
- **Change the defaults.** Panel login defaults to `admin` / `admin` and the setup AP to
  `admin123`; set your own in the panel (Security / Admin) and WiFi sections.
- **USB console has no login.** Anyone with the cable at the device can reconfigure it —
  the same as reflashing it. Physical access is the security boundary.
- **Transport is plaintext.** The panel and the Icinga DB Web polling run over HTTP (the
  ESP32 has no practical TLS server). Keep the device on a trusted VLAN/segment; the
  config AP and basic-auth credentials are sniffable on the local link.

## 🗼 3D-printable lantern

The [`lighthouse3d/`](lighthouse3d/) folder holds the printable lighthouse enclosure that
houses the board — STL parts (base, towers, door, stairs, feet), the assembled STEP model,
a CadQuery source script, and a render preview. Slicing guide (Bambu Studio):
[`lighthouse3d/slicer.md`](lighthouse3d/slicer.md).

## 📝 License


[https://github.com/dzaczek/icinga-lighthouse](https://github.com/dzaczek/icinga-lighthouse)
