# Panel redesign: modern UI, simple Icinga setup, time zones, kiosk access

Date: 2026-12-03 · Firmware: `trelaylaatern.ino` (v5.3.0 → v5.4.0)

## Intent

The current web panel is a long server-rendered form. It is hard to use on a phone
during first setup in AP mode, and the Icinga section expects two complete
Icinga DB Web URLs, which is a lot to type by hand. The owner wants:

1. A modern panel that follows `~/Downloads/esp32_panel_ux_guide.md`: dark theme,
   card ("bento") grid, 48 px touch targets, tabs: Dashboard / Settings / System.
2. A simple Icinga setup: enter the server address and tick whether it needs a
   login. If the box is unticked, the device queries Icinga with **no** Authorization
   header ("kiosk" access, i.e. anonymous Icinga Web).
3. An advanced ("More options") mode with separate URLs for Services (critical),
   Hosts (down), and a **Custom** URL. The custom URL is a **third query**: if it
   returns any element, that counts as a problem, the same as services or hosts.
4. Time zone picked from a list instead of a numeric UTC offset, with daylight
   saving time handled automatically (the business-hours schedule must not shift
   by an hour twice a year).

## Goals / non-goals / anti-goals

- Goals: the four points above. The existing alarm logic is unchanged:
  confirmation threshold, initial alarm → cooldown → reminder, business hours,
  Ethernet/WiFi/AP fallback, brute-force lockout.
- Non-goals (explicitly dropped by the owner): WebSockets, ESPAsyncWebServer,
  OTA, LittleFS, gzip build pipeline, PWA manifest.
- Anti-goals: a stored config from v5.3.0 must not break on upgrade (URLs,
  credentials, tz offset keep working). The panel must work offline in AP mode
  (no CDN, no external fonts or icons). No new library dependencies.

## Approaches

- **A. Static page + small JSON API (chosen).** One static HTML/CSS/JS document
  is compiled into the firmware and served as is. JS loads `/api/config`, polls
  `/api/status` every 3 s, and saves through `POST /save`. Pro: the dashboard
  updates live, C++ loses about 130 lines of HTML concatenation, and the look is
  separate from the logic. Con: a larger one-time change.
- B. New styling on top of the current server-rendered HTML. Smaller change, but
  no live updates, and the basic/advanced switching stays tangled in C++.
  Rejected.
- (Dropped earlier) ESPAsyncWebServer + WebSockets, as in the guide: a new
  dependency and a rewrite of the server and the simulator mock, for live updates
  that 3 s polling already gives.

## Design

### Page delivery
- The page is a C++11 raw string literal (`static const char PANEL_HTML[] = R"PANEL(...)PANEL";`)
  inside `trelaylaatern.ino`. On ESP32, `const` data stays in flash. A single
  file keeps `build.sh`, the Arduino IDE, Wokwi and the Docker simulator (which
  mounts only the `.ino`) working unchanged.
- `GET /` → `requireAuth()`, then the page is sent with `text/html`. No templating:
  every dynamic value comes from the JSON API.
- Inline SVG icons only (a few Lucide-style paths). Colours and the layout come
  from the guide (`#0f172a` / `#1e293b` / `#f8fafc`, status green/amber/red,
  `grid-template-columns: repeat(auto-fit, minmax(290px,1fr))`).
- Translations (EN/PL) move from the C++ `LangText` struct into a JS dictionary in
  the page. `LangText`, `txt` and `setLanguage()` are removed once nothing uses
  them. `system_lang` stays as a stored setting, and the JS reads it from
  `/api/config`.

### Endpoints (all behind `requireAuth()`)
| Method / path | Purpose |
|---|---|
| `GET /` | the static panel |
| `GET /api/status` | live state JSON (below) |
| `GET /api/config` | current settings JSON, **without any passwords** (only `has_wpass`, `has_ipass` booleans) |
| `POST /save` | form-encoded (sent by JS with `fetch` + `URLSearchParams`, so `server.arg()` keeps working). Responds `{"ok":true}`, then restarts after ~1 s. The JS shows "Restarting…" and polls `/api/status` until the device answers |
| `POST /toggle?r=N` | manual relay test. Responds with JSON instead of a 303 redirect |

`/api/status` fields: `version, state` (`ok|confirming|alarm|alarm_muted|unreachable|manual`),
`object` (last problem name), `confirm, threshold, link` (`ethernet|wifi|ap`), `ip,
info` (last_connection_status), `next_check, time` (local, or "--"), `tz` (zone name),
`schedule` (`24/7|scheduled`), `uptime, rssi, heap, eth_present, eth_link,
relay1, manual`.

JSON is built with ArduinoJson (already a dependency) and serialized to a String.
Free-text values are not HTML-escaped there; the JS inserts them with
`textContent`, never `innerHTML`.

### Tabs
- **Dashboard:** a large status card (colour by `state`, problem name, confirm
  progress), a link card (Ethernet/WiFi/AP, IP, info), a time card (local time,
  zone, siren 24/7 or scheduled), a siren test card (toggle relay 1, end test).
- **Settings** (one form, one Save button at the bottom):
  - *WiFi*: SSID, password (blank = unchanged).
  - *Icinga*: segmented control **Simple / More options**.
    - Simple: `Server address` (e.g. `http://192.168.1.100:8080`, may include a path
      prefix like `/icingaweb2`), a checkbox `Requires login`, and user/password
      shown only when ticked.
    - More options: Services URL, Hosts URL, Custom URL (each optional and may be
      empty), plus the same login checkbox and credentials.
  - *Alarm timing*: poll, recheck, threshold, initial alarm, reminder interval,
    reminder duration (same fields and units as today).
  - *Business hours*: enable switch, 4 blocks (day chips + from/to hour), and
    the **time zone** `<select>`.
  - *Ethernet*: Auto / Disabled.
- **System:** uptime, IP, RSSI, free heap, firmware version, Ethernet
  shield/link; *Admin* (panel user/password, TLS fingerprint field kept as
  today); *Language* EN/PL.

### Icinga query config
New stored keys (Preferences namespace `trelay_cfg`):
- `imode`: `0` = simple, `1` = advanced. On upgrade (key missing) → `1`, so a
  v5.3.0 device keeps its exact stored URLs. Fresh device (no `iurl_s` stored)
  → `0`.
- `ibase`: base URL for simple mode.
- `iurl_c`: custom URL (advanced only; empty = not queried).
- `iauth`: `1` = send Basic auth, `0` = kiosk/anonymous. Default `1` (as today).

Simple mode builds the URLs at load time, with no trailing slash on `ibase`:
- services: `ibase + "/icingadb/services?service.state.soft_state=2&service.state.is_acknowledged=n&service.state.in_downtime=n&service.state.is_flapping=n&limit=1"`
- hosts: `ibase + "/icingadb/hosts?host.state.soft_state=1&host.state.is_acknowledged=n&host.state.in_downtime=n&host.state.is_flapping=n&limit=1"`
- custom: none.

`checkIcinga()`: services → if none, hosts → if none, custom (if set, labelled
`"Custom"`). Same short-circuit style as today. `queryIcingaEndpoint()` and
`queryViaEthernet()` send `Authorization` only when `iauth == 1`.

- The custom URL must be an **Icinga DB Web list endpoint returning a JSON array**
  (same shape as services/hosts, e.g. `/icingadb/services?servicegroup.name=x&...`).
  Any element means a problem. *(Builder's call.)*
- A failing custom query (bad URL, 404, JSON error) is a **warning only**: it does
  not set `icinga_reachable = false` or `is_network_error`. Reachability comes from
  the services/hosts queries. The failure shows in `info` as `Custom: HTTP 404`
  and in a `custom_error` field of `/api/status`. *(Builder's call: otherwise a typo
  in an optional field would leave the dashboard stuck on "unreachable".)*

Other builder's calls:
- Saving in simple mode keeps the stored advanced URLs (switching back restores them).
- The form posts every field, including language and admin (`handleSave` blanks missing fields).
- The time zone table contains all 27 fixed `UTC−12…UTC+14` entries plus the named zones,
  so every old offset migrates.
- The simulator override sets `imode=1` plus the existing URLs. The mock gets any route
  or method it lacks (e.g. a POST `/toggle`).
- JS stops polling `/api/status` on HTTP 401, so it never triggers the login lockout.

### Time zone
- A fixed table in the firmware: `{ name, posix }`, about 30 entries. It covers
  Europe (Warsaw, Berlin, London, Lisbon, Helsinki, Athens, Kyiv, Moscow,
  Istanbul), the Americas (New York, Chicago, Denver, Los Angeles, Sao Paulo),
  Asia/Oceania (Dubai, Kolkata, Bangkok, Shanghai, Tokyo, Sydney, Auckland),
  plus `UTC` and fixed `UTC±N` entries (−12…+14) as a fallback.
  The page gets the names from `/api/config` (`tz_list`).
- Stored as `tzn` (zone name). Migration: `tzn` missing and the old `tz` offset ≠ 0
  → the matching fixed `UTC±N` entry; otherwise `UTC`. *(Builder's call: the device
  cannot know its location, and the old default was offset 0 = UTC; the user
  picks the zone in the panel.)*
- Clock: `captureHttpDate()` parses the **full** IMF date (day, month, year,
  hh:mm:ss) into a UTC epoch (own `days_from_civil`, no `timegm` dependency)
  and stores `sync_epoch` + `sync_millis`. "Now" = `sync_epoch + (millis() − sync_millis)/1000`,
  so the clock keeps running between polls. Local time comes from `setenv("TZ", posix); tzset(); localtime_r()`.
  No `settimeofday`, so the Linux simulator does not touch the host clock.
- `alertsAllowedNow()` and `localTimeStr()` use that local `tm` (weekday, hour).
  The old `tz_offset` arithmetic and the `cur_utc_*` globals are removed. The `tz`
  key is still read once for migration.

## Constraints
- Single sketch file; the sync `WebServer`; ArduinoJson 6; no new libraries.
- Flash is at 75.7% (≈318 KB free). Target: the page stays ≤ 30 KB uncompressed.
- The Linux simulator (`test-env/esp32-sim/MockESP.h`) must still compile
  (`make` in the sim container). Any new `WebServer` call used (e.g. `send_P`,
  `hasArg`) must exist in the mock or be added there.

## Verification
- `./build.sh` compiles with no new warnings, and flash usage is reported.
- The simulator builds, and against the test-env Icinga: `set-critical.sh` → the
  dashboard goes confirming → alarm; `ack.sh` → ok. Checked in a browser via the
  sim's port.
- Flash the T-Relay over USB, join `icinga-lighthouse-cfg`, open the panel on a
  phone-size viewport, save a simple-mode config, and the device reboots.
- Upgrade path: config saved by v5.3.0 → after flashing v5.4.0, URLs and offset
  are preserved (advanced mode, the matching fixed UTC zone).

## Left to the builder
Exact CSS, icon choice, wording of hints, ordering of zones, JS structure.
