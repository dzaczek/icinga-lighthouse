# Panel Redesign Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Firmware v5.4.0 with a modern static web panel driven by a JSON API, simple/advanced Icinga setup with optional (kiosk) auth and a custom third query, and named time zones with automatic DST.

**Architecture:** All code stays in `trelaylaatern.ino`. The panel is one raw-string HTML/CSS/JS constant. It talks to `/api/status`, `/api/config`, `POST /save` and `POST /toggle`. The clock becomes a UTC epoch synced from the HTTP `Date` header, converted to local time with POSIX TZ strings. Pure helpers are unit-tested on the host through the existing Linux simulator mock.

**Tech Stack:** ESP32 Arduino core 2.x (PlatformIO `esp32dev`), sync `WebServer`, ArduinoJson 6, WIZnet Ethernet. Host tests: g++/clang++ with `-D LINUX_SIM` + `test-env/esp32-sim/MockESP.h`.

**Spec:** `docs/superpowers/specs/2026-12-03-panel-redesign-design.md`

## Global Constraints

- Single sketch file `trelaylaatern.ino`; no new libraries; sync `WebServer`; ArduinoJson 6.
- Page must work offline: no CDN, no external `<script src>`, `<link href>` or fonts.
- `PANEL_HTML` ≤ 30 KB (`sizeof(PANEL_HTML) <= 30720`).
- Flash usage after build ≤ 85% (was 75.7%).
- `/api/config` never contains any password value (only `has_wpass`, `has_ipass`, `has_webpass` booleans).
- Preference keys kept as is: `ssid wpass iurl_s iurl_h iuser ipass wu wp fing lang poll rchk thr ethdis bh_en bd0..3 bs0..3 be0..3 init rint rdur`. New keys: `imode ibase iurl_c iauth tzn`. Old `tz` is read only for migration.
- Upgrade from v5.3.0 must keep stored URLs (→ `imode=1`) and map `tz` offset N≠0 to zone `UTC+N`/`UTC-N`; fresh device → `imode=0`, zone `UTC`, `iauth=1`.
- Simple-mode URLs (exact):
  - `ibase + "/icingadb/services?service.state.soft_state=2&service.state.is_acknowledged=n&service.state.in_downtime=n&service.state.is_flapping=n&limit=1"`
  - `ibase + "/icingadb/hosts?host.state.soft_state=1&host.state.is_acknowledged=n&host.state.in_downtime=n&host.state.is_flapping=n&limit=1"`
- Free text reaches the DOM only through `textContent` (never `innerHTML` with data).
- `FW_VERSION` = `"5.4.0"`.

## Review Focus

1. Panel opened before the first successful Icinga poll: time is unknown → `time` = `"--"`, and the schedule fails open (siren allowed). → Task 1 test `schedule_fails_open_without_time`.
2. Base URL typed with a trailing slash or a path prefix (`http://h:8080/icingaweb2/`) → no `//icingadb`. → Task 2 test `simple_url_trailing_slash`.
3. SSID or Icinga object name containing `"`, `<`, `\` → `/api/status` and `/api/config` stay valid JSON. → Task 3 test `status_json_escapes`.
4. Save from a phone in AP mode: the device reboots, the page shows "Restarting…" and retries without tripping the 5-strike login lockout (stops on 401). → Task 4 manual check in the sim.
5. Clock across `millis()` wraparound (49.7 days): `epochAt(ms)` with `sync_millis` near `ULONG_MAX` keeps counting forward. → Task 1 test `epoch_survives_millis_wrap`.

---

### Task 1: Host test harness + epoch clock + named time zones

**Files:**
- Create: `test-env/esp32-sim/tests.cpp`
- Modify: `test-env/esp32-sim/Makefile` (add `test` target)
- Modify: `trelaylaatern.ino`: globals (≈110-145), `captureHttpDate` (≈420-434), `alertsAllowedNow` (≈436-452), `localTimeStr` (≈454-465), `handleSave` tz lines, `loadSettings`, and `handleRoot`'s tz field (until Task 4 removes it)

**Interfaces:**
- Produces:
  - `struct TzEntry { const char* name; const char* posix; };`, `extern const TzEntry TZ_TABLE[]; extern const int TZ_COUNT;`
  - `const char* tzPosixFor(const String& name)`: returns `"UTC0"` for unknown names
  - `String tzNameForOffset(int hours)`: `0 → "UTC"`, `2 → "UTC+2"`, `-5 → "UTC-5"`
  - `long daysFromCivil(int y, int m, int d)`: days since 1970-01-01
  - `bool parseHttpDate(const String& d, time_t& out)`: accepts `"Sat, 13 Jun 2026 07:30:00 GMT"`, optionally prefixed with `"Date:"`
  - `time_t epochAt(unsigned long ms)`: `sync_epoch + (ms - sync_millis)/1000` (unsigned subtraction)
  - `bool localTm(struct tm& out)`: false if `!time_valid`
  - `bool scheduleAllows(const struct tm& lt)`: pure check against `bh_days/bh_s/bh_e`
  - Globals: `String tz_name = "UTC"; time_t sync_epoch; unsigned long sync_millis; bool time_valid;`
  - `void applyTimeZone()`: `setenv("TZ", tzPosixFor(tz_name), 1); tzset();`

- [ ] **Step 1: Write the test harness and failing tests.** `tests.cpp`: `#include "MockESP.h"`, `#include "trelaylaatern.ino"`, a `CHECK(cond)` macro counting failures, and `main()` returning non-zero on failure. Tests:

```cpp
// days / parse
CHECK(daysFromCivil(1970,1,1) == 0);
CHECK(daysFromCivil(2000,3,1) == 11017);
time_t e; CHECK(parseHttpDate("Sat, 13 Jun 2026 07:30:00 GMT", e) && e == 1781335800);
CHECK(parseHttpDate("Date: Sat, 13 Jun 2026 07:30:00 GMT", e) && e == 1781335800);
CHECK(!parseHttpDate("garbage", e));
// tz table
CHECK(String(tzPosixFor("Europe/Warsaw")) == "CET-1CEST,M3.5.0,M10.5.0/3");
CHECK(String(tzPosixFor("nope")) == "UTC0");
CHECK(tzNameForOffset(0) == "UTC"); CHECK(tzNameForOffset(2) == "UTC+2"); CHECK(tzNameForOffset(-5) == "UTC-5");
for (int h = -12; h <= 14; h++) CHECK(String(tzPosixFor(tzNameForOffset(h))) != "UTC0" || h == 0);
// DST: Warsaw summer = UTC+2, winter = UTC+1
tz_name = "Europe/Warsaw"; applyTimeZone();
sync_millis = 1000; sync_epoch = 1781335800; time_valid = true;      // 13 Jun 2026 07:30Z
struct tm lt; CHECK(localTm(lt) /*uses millis()*/); 
CHECK(epochAt(1000) == 1781335800);
time_t t = 1781335800; localtime_r(&t, &lt); CHECK(lt.tm_hour == 9);
t = 1797150600 /*13 Dec 2026 08:30Z*/; localtime_r(&t, &lt); CHECK(lt.tm_hour == 9);
// epoch_survives_millis_wrap
sync_millis = 0xFFFFF000UL; sync_epoch = 1000;
CHECK(epochAt(0x00001000UL) == 1000 + 8);  // 0x2000 ms later
// schedule: block0 Mon-Fri 6-18
bh_enabled = true; bh_days[0] = 0x1F; bh_s[0] = 6; bh_e[0] = 18;
struct tm m = {}; m.tm_wday = 1; m.tm_hour = 7;  CHECK(scheduleAllows(m));
m.tm_wday = 6; CHECK(!scheduleAllows(m));          // Saturday
m.tm_wday = 1; m.tm_hour = 18; CHECK(!scheduleAllows(m));
// schedule_fails_open_without_time
time_valid = false; CHECK(alertsAllowedNow());
// migration
preferences.store.clear(); preferences.putInt("tz", 2); loadSettings(); CHECK(tz_name == "UTC+2");
preferences.store.clear(); loadSettings(); CHECK(tz_name == "UTC");
preferences.store.clear(); preferences.putString("tzn", "Europe/Warsaw"); preferences.putInt("tz", 5); loadSettings(); CHECK(tz_name == "Europe/Warsaw");
```

Makefile `test` target: `$(CXX) -std=c++17 -D LINUX_SIM -I. $(EXTRA_INC) -o unit-tests tests.cpp -lcurl -pthread && ./unit-tests`. Add `unit-tests` to `clean`. Locally on macOS pass `EXTRA_INC="-I<ArduinoJson src dir> -I<dir with httplib.h>"`; in Docker the headers are already in `/usr/include`.

- [ ] **Step 2: Run tests and see them fail.** Run: `make -C test-env/esp32-sim test` (or `docker compose -f test-env/docker-compose.yml run --rm --entrypoint "make test" esp32-sim`). Expected: compile errors for `daysFromCivil`, `tzPosixFor`, etc.

- [ ] **Step 3: Implement.** Write the zone table with these exact names, plus the 27 fixed entries `UTC-12`…`UTC+14` (POSIX sign is inverted, e.g. `UTC+2` → `"<+02>-2"`, `UTC-5` → `"<-05>5"`, `UTC` → `"UTC0"`):

| name | posix |
|---|---|
| Europe/Warsaw, Europe/Berlin | `CET-1CEST,M3.5.0,M10.5.0/3` |
| Europe/London | `GMT0BST,M3.5.0/1,M10.5.0` |
| Europe/Lisbon | `WET0WEST,M3.5.0/1,M10.5.0` |
| Europe/Helsinki, Europe/Athens, Europe/Kyiv | `EET-2EEST,M3.5.0/3,M10.5.0/4` |
| Europe/Moscow | `MSK-3` |
| Europe/Istanbul | `<+03>-3` |
| America/New_York | `EST5EDT,M3.2.0,M11.1.0` |
| America/Chicago | `CST6CDT,M3.2.0,M11.1.0` |
| America/Denver | `MST7MDT,M3.2.0,M11.1.0` |
| America/Los_Angeles | `PST8PDT,M3.2.0,M11.1.0` |
| America/Sao_Paulo | `<-03>3` |
| Asia/Dubai | `<+04>-4` |
| Asia/Kolkata | `IST-5:30` |
| Asia/Bangkok | `<+07>-7` |
| Asia/Shanghai | `CST-8` |
| Asia/Tokyo | `JST-9` |
| Australia/Sydney | `AEST-10AEDT,M10.1.0,M4.1.0/3` |
| Pacific/Auckland | `NZST-12NZDT,M9.5.0,M4.1.0/3` |

`parseHttpDate` reads day at [5..6], month name at [8..10], year at [12..15], hh:mm:ss at [17..24] and returns `daysFromCivil*86400 + secs`. `captureHttpDate(String)` keeps its name and calls it: on success it sets `sync_epoch`, `sync_millis = millis()`, `time_valid = true`. `daysFromCivil` uses Howard Hinnant's civil algorithm. `alertsAllowedNow()` = `!bh_enabled || !localTm(lt) || scheduleAllows(lt)`, with the day bit `1 << ((lt.tm_wday + 6) % 7)`, and the same `s<=e` / midnight-spanning window as today. `localTimeStr()` formats `"%a %H:%M"` from `localTm`, `"--"` if invalid. Remove `tz_offset`, `cur_utc_hour`, `cur_utc_min`, `cur_wday`. `loadSettings`: `tz_name = preferences.getString("tzn", "")`; if empty → `tzNameForOffset(preferences.getInt("tz", 0))`; then `applyTimeZone()`. `handleSave`: read arg `tzn`, store it only if `tzPosixFor(arg) != "UTC0" || arg == "UTC"`. Until Task 4, replace the panel's numeric `tz` input with a `<select name='tzn'>` over `TZ_TABLE`.

- [ ] **Step 4: Run tests and see them pass.** `make -C test-env/esp32-sim test` → `ALL TESTS PASSED` and exit 0. Then `./build.sh` → `[SUCCESS]`.

- [ ] **Step 5: Commit.** `git add trelaylaatern.ino test-env/esp32-sim/tests.cpp test-env/esp32-sim/Makefile && git commit -m "feat: named time zones with DST, epoch clock from HTTP Date, host unit tests"`

---

### Task 2: Icinga simple/advanced modes, kiosk (no-auth), custom query

**Files:**
- Modify: `trelaylaatern.ino`: globals (≈88-100), `checkIcinga`, `queryViaEthernet`, `queryIcingaEndpoint`, `handleSave`, `loadSettings`, the `LINUX_SIM` override in `setup()`
- Test: `test-env/esp32-sim/tests.cpp`

**Interfaces:**
- Consumes: the harness from Task 1.
- Produces:
  - Globals: `int icinga_mode` (0 simple, 1 advanced), `String icinga_base`, `String icinga_url_custom`, `bool icinga_auth`, `String custom_error` ("" if the last custom query was OK or not run)
  - `String simpleUrlSvc(String base)`, `String simpleUrlHost(String base)`: strip trailing `/` characters, then append the exact suffixes from Global Constraints; return `""` for an empty base
  - `void applyIcingaMode()`: when `icinga_mode == 0`, sets `icinga_url_svc/host` from `icinga_base` and leaves `icinga_url_custom` unused; when `1`, uses the stored URLs
  - `queryIcingaEndpoint(String url, String typeName, bool critical = true)`: when `critical == false`, failures set `custom_error` only and never touch `icinga_reachable`, `is_network_error` or `last_connection_status`. The same flag goes to `queryViaEthernet`.

- [ ] **Step 1: Write failing tests**

```cpp
CHECK(simpleUrlSvc("http://h:8080") == "http://h:8080/icingadb/services?service.state.soft_state=2&service.state.is_acknowledged=n&service.state.in_downtime=n&service.state.is_flapping=n&limit=1");
// simple_url_trailing_slash
CHECK(simpleUrlHost("http://h:8080/icingaweb2/").startsWith("http://h:8080/icingaweb2/icingadb/hosts?"));
CHECK(simpleUrlSvc("") == "");
// migration / defaults
preferences.store.clear(); loadSettings(); CHECK(icinga_mode == 0 && icinga_auth == true);
preferences.store.clear(); preferences.putString("iurl_s", "http://old/x"); loadSettings();
CHECK(icinga_mode == 1 && icinga_url_svc == "http://old/x");
preferences.store.clear(); preferences.putInt("imode", 0); preferences.putString("ibase", "http://ic:8080");
preferences.putString("iurl_s", "http://keep/me"); loadSettings();
CHECK(icinga_url_svc.startsWith("http://ic:8080/icingadb/services?"));
CHECK(preferences.getString("iurl_s", "") == "http://keep/me");   // advanced URL preserved
preferences.putInt("iauth", 0); loadSettings(); CHECK(icinga_auth == false);
```

- [ ] **Step 2: Run, expect a FAIL (undefined `simpleUrlSvc`).** `make -C test-env/esp32-sim test`

- [ ] **Step 3: Implement.** `loadSettings`: `icinga_mode = preferences.getInt("imode", preferences.getString("iurl_s","") != "" ? 1 : 0)`, `icinga_base = getString("ibase","")`, `icinga_url_custom = getString("iurl_c","")`, `icinga_auth = getInt("iauth",1) == 1`, then `applyIcingaMode()`. Simple mode overwrites only the in-RAM `icinga_url_svc/host`, never the stored `iurl_s/iurl_h`. `checkIcinga`: services → hosts → `if (!problem && icinga_mode == 1 && icinga_url_custom.length() > 5) queryIcingaEndpoint(icinga_url_custom, "Custom", false)`; clear `custom_error` on success. When the custom query is non-critical and fails, `custom_error` = `"HTTP 404"` / `"Conn Fail"` / `"JSON err"` (matching the existing wording). Auth: `if (icinga_auth) http.setAuthorization(...)` and wrap the Ethernet `Authorization:` line the same way. `handleSave` stores `imode` (0/1), `ibase` (trimmed), `iurl_c`, `iauth` (checkbox `"1"` → 1, missing → 0). It stores `iurl_s/iurl_h` only when `imode == 1`, so simple-mode saves keep them. Sim override in `setup()`: set `icinga_mode = 1; icinga_auth = true;` next to the URLs.

- [ ] **Step 4: Run tests and see them pass**, plus `./build.sh` → `[SUCCESS]`.

- [ ] **Step 5: Sim check against test-env Icinga.** `cd test-env && docker compose --profile sim up -d --build`, then `./scripts/set-critical.sh`. `docker logs il-esp32-sim` shows `confirm=1/3` … `alarm=1`. Then `./scripts/set-ok.sh` → `alarm=0`.

- [ ] **Step 6: Commit.** `git commit -am "feat: simple/advanced Icinga config, optional auth (kiosk), custom query as non-critical third check"`

---

### Task 3: JSON API (`/api/status`, `/api/config`, JSON `/save` and `/toggle`)

**Files:**
- Modify: `trelaylaatern.ino`: new functions after `esc()`; route registration in `setup()`; `handleSave`; `handleToggle`
- Modify: `test-env/esp32-sim/MockESP.h`: only if a call used here is missing (e.g. `on()` registering both GET and POST for `/toggle` is fine as is)
- Test: `test-env/esp32-sim/tests.cpp`

**Interfaces:**
- Consumes: `localTimeStr()`, `tz_name`, `TZ_TABLE`/`TZ_COUNT` (Task 1); `icinga_mode`, `icinga_base`, `icinga_url_custom`, `icinga_auth`, `custom_error` (Task 2).
- Produces:
  - `#define FW_VERSION "5.4.0"` (also used in the boot banner)
  - `String statusJson()`: keys `version state object confirm threshold link ip info next_check time tz schedule uptime rssi heap eth_present eth_link relay1 manual custom_error`. `state` is one of `manual|unreachable|alarm_muted|alarm|confirming|ok`, with the same precedence as the old status banner. `link` is one of `ethernet|wifi|ap`. `schedule` is `"24/7"` or `"scheduled"`.
  - `String configJson()`: keys `ssid has_wpass imode ibase iurl_s iurl_h iurl_c iauth iuser has_ipass wu has_webpass fing lang poll rchk thr init rint rdur ethdis bh_en blocks:[{days,s,e}×4] tzn tz_list:[names]`. `poll/rchk/init/rdur` are in seconds and `rint` in minutes, the same units the form posts. `iurl_s/iurl_h` are the **stored** advanced URLs, not the derived ones.
  - Handlers `handleApiStatus()`, `handleApiConfig()`; `/save` responds `application/json` `{"ok":true}` and then calls `delay(1000); ESP.restart();`; `/toggle` responds `{"ok":true,"relay1":0|1,"manual":true|false}`.

- [ ] **Step 1: Write failing tests**

```cpp
wifi_ssid = "a\"b<c\\"; last_icinga_object_name = "Service: h!\"x\"";
{ DynamicJsonDocument d(4096); CHECK(!deserializeJson(d, statusJson()));          // status_json_escapes
  CHECK(String((const char*)d["version"]) == "5.4.0");
  CHECK(String((const char*)d["object"]) == "Service: h!\"x\""); }
{ DynamicJsonDocument d(8192); String c = configJson(); CHECK(!deserializeJson(d, c));
  CHECK(String((const char*)d["ssid"]) == "a\"b<c\\");
  CHECK(d["tz_list"].size() == TZ_COUNT);
  CHECK(d["blocks"].size() == BH_BLOCKS);
  wifi_pass = "SECRETwifi"; icinga_pass = "SECRETicinga"; web_pass = "SECRETweb";
  c = configJson(); CHECK(c.indexOf("SECRET") < 0); }
is_alarm_active = false; alarm_confirm_count = 1; icinga_reachable = true; manual_override_active = false;
{ DynamicJsonDocument d(4096); deserializeJson(d, statusJson()); CHECK(String((const char*)d["state"]) == "confirming"); }
```

- [ ] **Step 2: Run, expect a FAIL (undefined `statusJson`).**

- [ ] **Step 3: Implement** with `DynamicJsonDocument` and `serializeJson(doc, out)`. Register routes in `setup()`: `server.on("/api/status", handleApiStatus); server.on("/api/config", handleApiConfig); server.on("/toggle", HTTP_POST, handleToggle);`. Keep the GET `/toggle` until Task 4 removes the old page. `rssi` = `WiFi.RSSI()` when WiFi is connected, else 0; `heap` = `ESP.getFreeHeap()`. Add `RSSI()` / `getFreeHeap()` to the mock if they are missing (returning 0 is fine).

- [ ] **Step 4: Tests pass; `./build.sh` succeeds; `curl -u admin:admin localhost:8081/api/status | python3 -m json.tool` against the sim prints valid JSON.**

- [ ] **Step 5: Commit.** `git commit -am "feat: JSON API for panel status and config"`

---

### Task 4: Static panel page (`PANEL_HTML`) and removal of the old renderer

**Files:**
- Modify: `trelaylaatern.ino`: replace the body of `handleRoot()` (≈919-1050) with sending `PANEL_HTML`; delete `LangText`, `txt`, `setLanguage()` and its calls; delete the GET `/toggle` route; `handleSave` reads the new form names
- Test: `test-env/esp32-sim/tests.cpp`

**Interfaces:**
- Consumes: every endpoint and JSON key from Task 3, and the form field names below (which must match `handleSave`).
- Produces: `static const char PANEL_HTML[] = R"PANEL(...)PANEL";`. Form field names POSTed (URL-encoded): `ssid wpass ethdis imode ibase iauth iuser ipass iurl_s iurl_h iurl_c poll rchk thr init rint rdur bh_en b{i}d{d} bs{i} be{i} tzn wu wp fing lang`.

- [ ] **Step 1: Write failing tests**

```cpp
String page(PANEL_HTML);
CHECK(sizeof(PANEL_HTML) <= 30720);
CHECK(page.indexOf("<script src") < 0 && page.indexOf("<link") < 0 && page.indexOf("@import") < 0);
for (const char* k : {"/api/status","/api/config","/save","/toggle","name=\"tzn\"","name=\"iauth\"","name=\"iurl_c\"","name=\"ibase\""})
  CHECK(page.indexOf(k) >= 0);
CHECK(page.indexOf("innerHTML") < 0);   // all data goes through textContent / value
```

- [ ] **Step 2: Run, expect a FAIL (undefined `PANEL_HTML`).**

- [ ] **Step 3: Build the page** following the spec's *Tabs* section and the guide's colours, grid and 48 px controls. It has three tabs: a top bar on wide screens and a bottom bar under 600 px. Inline SVG icons only. The JS:
  - (a) holds an `I18N = {en:{…}, pl:{…}}` dictionary with every label, including the old `txt.*` strings and their Polish texts;
  - (b) on load, fetches `/api/config`, fills the form and selects the language;
  - (c) polls `/api/status` every 3 s; on HTTP 401 it stops and shows "Session expired — reload";
  - (d) Simple/More-options toggle shows `ibase` or the three URLs, and `iauth` shows/hides user/password;
  - (e) Save posts `new URLSearchParams(new FormData(form))` to `/save`, sending unchecked `iauth` as nothing, then shows "Restarting…" and polls `/api/status` every 2 s (stopping on 401) until it gets 200, then reloads;
  - (f) Toggle siren posts `/toggle?r=1`, End test posts `/toggle?r=0`.

  Password inputs stay empty with the placeholder "(unchanged)". `handleRoot()` becomes `requireAuth()` + `server.send(200, "text/html", PANEL_HTML)`. Add a `send(int, const char*, const char*)` overload to the mock if needed.

- [ ] **Step 4: Tests pass; `./build.sh` succeeds and flash ≤ 85%.**

- [ ] **Step 5: Browser check against the sim** (`http://localhost:8081`, admin/admin) at a 390 px and a 1280 px viewport:
  - the dashboard turns amber → red after `set-critical.sh` without a reload;
  - EN/PL switch works;
  - switching to Simple, entering `http://icingaweb2:8080`, unticking login, then saving → "Restarting…" → the page comes back;
  - review focus #4: after a save, no 429 lockout in the sim logs.

- [ ] **Step 6: Commit.** `git commit -am "feat: modern static web panel (dark, cards, tabs, live status)"`

---

### Task 5: Docs, version, hardware verification

**Files:**
- Modify: `README.MD`: sections *Key Features*, *UX*, *Configuration Guide → API Setup* (simple vs more options, kiosk/no-login, custom URL), *Business Hours* (time zone list, DST)
- Modify: `trelaylaatern.ino` only if the hardware check finds a bug

- [ ] **Step 1: Update the README sections listed above.** Nothing else changes; keep the existing style.
- [ ] **Step 2: Flash the T-Relay:** `./flash.sh /dev/cu.wchusbserial58750009841 --monitor`. Expected banner: `icinga-lighthouse v5.4.0`.
- [ ] **Step 3: On a phone, join `icinga-lighthouse-cfg` / `admin123`** and open `http://192.168.4.1` (admin/admin). The panel renders with no internet, and the dashboard shows `link: ap`.
- [ ] **Step 4: Commit.** `git commit -am "docs: README for v5.4.0 panel, Icinga modes and time zones"`

---

### Task 6: Long-uptime reliability fixes (from the audit)

**Files:**
- Modify: `trelaylaatern.ino`: `updateRelayLogic`, `handleToggle`, `loop`, `setupWiFi`, `ensureWiFiConnection`, `checkIcinga`, `queryIcingaEndpoint`, `queryViaEthernet`, `applyProblemJson`, `handleSave`, `getUptimeStr`, `setup`
- Test: `test-env/esp32-sim/tests.cpp`

**Interfaces:**
- Produces: `enum QueryResult { Q_OK_NONE, Q_PROBLEM, Q_ERROR };`. `queryIcingaEndpoint` / `queryViaEthernet` / `applyProblemJson` return `QueryResult` instead of `bool`. `void applyPollResult(bool problem, bool error)` holds the confirm/alarm bookkeeping that `checkIcinga` used to do. `unsigned long effectiveWatchdogMs()`.

Fixes, each pinned by a test where the sim allows:
1. **Siren stuck ON after a test:** `updateRelayLogic` drives relay 1 OFF every loop in `STATE_IDLE` (when no alarm) and in `STATE_COOLDOWN`. Ending the override (r=0 or the 60 s expiry) sets relay 1 OFF. Test `manual_end_turns_relay_off`: set relay ON, `manual_override_active=false`, `current_state=STATE_IDLE`, `is_alarm_active=false`, `is_network_error=false`, `bh_enabled=false`, call `updateRelayLogic()` → `digitalRead(RELAY_1_PIN)==RELAY_OFF` (add a pin-state map to the mock's `digitalWrite`/`digitalRead` if it has none).
2. **Stuck in AP after a slow router at boot:** replace `wifi_connected_mode` with `wifi_ssid != ""` in the reconnect condition and in `wifi_up_now`. When the boot connect fails, keep STA trying (`WiFi.mode(WIFI_AP_STA)`).
3. **A failed query is not "no problem":** `applyPollResult(problem, error)`: on a problem → count++ (capped); on a clean "none" → reset; on an error with no problem seen → leave `alarm_confirm_count` and `is_alarm_active` unchanged (the data watchdog handles stale data). Tests: `error_keeps_alarm` (count=3, thr=3, `applyPollResult(false,true)` → `is_alarm_active` still true, count 3); `clean_none_clears` (→ false, 0); `problem_counts` (0 → 1).
4. **TLS handshake stall:** `secureClient.setHandshakeTimeout(5);` (guard with `#ifndef LINUX_SIM` if the mock lacks it).
5. **Hardware watchdog:** `esp_task_wdt_init(90, true); esp_task_wdt_add(NULL);` in `setup()`, `esp_task_wdt_reset();` at the top of `loop()` and before each HTTP query in `checkIcinga`. Under `#ifndef LINUX_SIM`; include `esp_task_wdt.h`. 90 s is above the worst blocking path after fix 4 (≈2×(5 s handshake + 4 s + 4 s)).
6. **Config AP never closed:** in `loop()`, when not in `ap_mode` and `config_ap_active` and a link has been up continuously for 60 s → `WiFi.softAPdisconnect(true); config_ap_active=false;`.
7. **Watchdog vs long poll:** `effectiveWatchdogMs() = max(watchdog_timeout_ms, 2*poll_interval_ms + 30000)`, used in `loop()`. Test: poll 120000 → 270000; poll 10000 → 60000.
8. **WiFi reconnect thrash:** `ensureWiFiConnection` calls `WiFi.reconnect()` (no `disconnect()`) at most every 30 s while disconnected.
9. **Settings overflow:** `handleSave` clamps `poll`/`rchk` ≤ 3600 s, `init`/`rdur` ≤ 3600 s, `rint` ≤ 1440 min, `thr` ≤ 20.
10. **Uptime past 49.7 days:** `getUptimeStr` uses `esp_timer_get_time()/1000000ULL` (`millis()/1000` in the sim).

- [ ] Step 1: Write the tests listed above in `tests.cpp`; run `make -C test-env/esp32-sim test` → FAIL.
- [ ] Step 2: Implement fixes 1-10.
- [ ] Step 3: `make -C test-env/esp32-sim test` → ALL TESTS PASSED; `./build.sh` → SUCCESS.
- [ ] Step 4: Commit `fix: long-uptime reliability (siren stuck on, AP lock-in, errors clearing alarms, TLS stall, task WDT, AP teardown)`.

Task 6 runs **before** Task 5 (hardware flash), so the device gets everything at once.
