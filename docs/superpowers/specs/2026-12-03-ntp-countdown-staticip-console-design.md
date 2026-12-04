# NTP, alarm countdown, static IP, USB console

Date: 2026-12-03 · Firmware v5.4.0 → v5.5.0 · Approved by the owner in conversation ("1 osobno, 2 all in one").

## Intent
- The clock comes only from Icinga's HTTP `Date` header. It should also work from a real time source (Swiss METAS, NTP pools or the owner's own server).
- The panel should say when the siren sounds next and how long until then.
- The device can be configured over the USB cable if the network config is broken (emergency path, no panel needed).
- Static IP addresses (WiFi and Ethernet set separately), in the panel and on the console.

## Approaches
- NTP: **A (chosen)** a small own SNTP client (one 48-byte UDP request) over `WiFiUDP` or `EthernetUDP`, so it also works on the W5500 shield. B (the ESP32's built-in SNTP) works only on WiFi, so on Ethernet NTP would silently do nothing. Rejected.
- Countdown: the device sends its phase plus the seconds left in `/api/status`, and the browser counts down between polls. No new timers on the ESP32.
- Console: line commands with `help`, rather than a numbered menu, which breaks in serial monitors.

## Design
### NTP
- Key `ntp`: a host name, or `""` = off. Default `pool.ntp.org`.
- Panel presets:
  - `ntp.metas.ch` (METAS, Switzerland)
  - `ch.pool.ntp.org`
  - `europe.pool.ntp.org`
  - `pool.ntp.org`
  - custom
  - off
- Sync once the link is up, then every hour. After a failure, retry every 60 s.
- NTP wins: the HTTP `Date` from Icinga is ignored while an NTP sync is less than 2 h old. Icinga stays the fallback.
- `/api/status` adds:
  - `time_src` (`ntp` | `icinga` | `none`)
  - `time_host`
  - `time_age` (s)

### Countdown
- `/api/status` adds `phase` and `phase_left` (s).
- `phase` values:
  - `siren`: the siren is sounding; `phase_left` is the time until it stops;
  - `pause`: `phase_left` is the time until the next reminder;
  - `muted`: outside business hours; `phase_left` is the time until the schedule next allows the siren, searched hour by hour up to 7 days;
  - `""`: none of the above.
- `/api/status` also adds `next_poll` (s), the time until the next Icinga query.

### Static IP
- Keys are separate per interface:
  - WiFi: `wst` (0 = DHCP, 1 = static) plus `wip`, `wmask`, `wgw`, `wdns`;
  - Ethernet: `est` plus `eip`, `emask`, `egw`, `edns`.
- When DNS is empty, the gateway is used.
- How it is applied:
  - WiFi: `WiFi.config()` before `WiFi.begin()`;
  - Ethernet: `Ethernet.begin(mac, ip, dns, gw, mask)` instead of DHCP.
- Saving with static mode and an invalid IP, mask or gateway is refused, and nothing is written.

### USB console (115200, line based)
- Commands:
  - `help`, `status`, `show`
  - `wifi ssid <name>`, `wifi pass <pw>`, `wifi off`
  - `wifi dhcp`, `wifi static <ip> <mask> <gw> [dns]`
  - `eth on|off`, `eth dhcp`, `eth static <ip> <mask> <gw> [dns]`
  - `admin user <u>`, `admin pass <p>`
  - `icinga url <base>`, `icinga user <u>`, `icinga pass <p>`, `icinga login on|off`
  - `ntp <host>|off`
  - `log on|off`
  - `save` (write and restart), `discard`, `reboot`, `factory-reset yes`
- Changes are staged in memory until `save`.
- Passwords are never printed. While a `pass` command is typed, its echo is masked.
- There is no console login: physical access already allows reflashing.
- Noisy logs (poll results, Icinga errors, core debug output) are silent for 2 min after the last keystroke. `log off` silences them for good.
- `wifi off` clears the SSID. The config AP still comes up when no link is available.

## Left to the builder
Wording, layout of the new cards, the exact help text.
