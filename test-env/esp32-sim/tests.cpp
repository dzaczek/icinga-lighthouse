// Host unit tests for pure firmware helpers. Build: make test
#include "MockESP.h"
#include "trelaylaatern.ino"

static int g_fail = 0, g_checks = 0;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void test_time() {
  // days / parse
  CHECK(daysFromCivil(1970, 1, 1) == 0);
  CHECK(daysFromCivil(2000, 3, 1) == 11017);
  time_t e = 0;
  CHECK(parseHttpDate("Sat, 13 Jun 2026 07:30:00 GMT", e) && e == 1781335800);
  CHECK(parseHttpDate("Date: Sat, 13 Jun 2026 07:30:00 GMT", e) && e == 1781335800);
  CHECK(!parseHttpDate("garbage", e));

  // tz table
  CHECK(String(tzPosixFor("Europe/Warsaw")) == "CET-1CEST,M3.5.0,M10.5.0/3");
  CHECK(String(tzPosixFor("nope")) == "UTC0");
  CHECK(tzNameForOffset(0) == "UTC");
  CHECK(tzNameForOffset(2) == "UTC+2");
  CHECK(tzNameForOffset(-5) == "UTC-5");
  for (int h = -12; h <= 14; h++) CHECK(String(tzPosixFor(tzNameForOffset(h))) != "UTC0" || h == 0);

  // DST: Warsaw summer = UTC+2, winter = UTC+1
  tz_name = "Europe/Warsaw"; applyTimeZone();
  sync_millis = 1000; sync_epoch = 1781335800; time_valid = true;
  struct tm lt;
  CHECK(localTm(lt));
  CHECK(epochAt(1000) == 1781335800);
  time_t t = 1781335800; localtime_r(&t, &lt); CHECK(lt.tm_hour == 9);
  t = 1797150600; /* 13 Dec 2026 08:30Z */ localtime_r(&t, &lt); CHECK(lt.tm_hour == 9);

  // epoch_survives_millis_wrap
  sync_millis = 0xFFFFF000UL; sync_epoch = 1000;
  CHECK(epochAt(0x00001000UL) == 1000 + 8);

  // schedule: block0 Mon-Fri 6-18
  bh_enabled = true; bh_days[0] = 0x1F; bh_s[0] = 6; bh_e[0] = 18;
  struct tm m = {}; m.tm_wday = 1; m.tm_hour = 7; CHECK(scheduleAllows(m));
  m.tm_wday = 6; CHECK(!scheduleAllows(m));            // Saturday
  m.tm_wday = 1; m.tm_hour = 18; CHECK(!scheduleAllows(m));

  // schedule_fails_open_without_time
  time_valid = false; CHECK(alertsAllowedNow());
  bh_enabled = false;

  // migration
  preferences.store.clear(); preferences.putInt("tz", 2); loadSettings(); CHECK(tz_name == "UTC+2");
  preferences.store.clear(); loadSettings(); CHECK(tz_name == "UTC");
  preferences.store.clear(); preferences.putString("tzn", "Europe/Warsaw"); preferences.putInt("tz", 5);
  loadSettings(); CHECK(tz_name == "Europe/Warsaw");
  preferences.store.clear();
}

static void test_icinga_modes() {
  CHECK(simpleUrlSvc("http://h:8080") == "http://h:8080/icingadb/services?service.state.soft_state=2&service.state.is_acknowledged=n&service.state.in_downtime=n&service.state.is_flapping=n&limit=1");
  CHECK(simpleUrlHost("http://h:8080") == "http://h:8080/icingadb/hosts?host.state.soft_state=1&host.state.is_acknowledged=n&host.state.in_downtime=n&host.state.is_flapping=n&limit=1");
  // simple_url_trailing_slash
  CHECK(simpleUrlHost("http://h:8080/icingaweb2/").startsWith("http://h:8080/icingaweb2/icingadb/hosts?"));
  CHECK(simpleUrlSvc("") == "");
  // fresh device -> simple, auth on
  preferences.store.clear(); loadSettings(); CHECK(icinga_mode == 0 && icinga_auth == true);
  // v5.3 upgrade -> advanced, URL kept
  preferences.store.clear(); preferences.putString("iurl_s", "http://old/x"); loadSettings();
  CHECK(icinga_mode == 1 && icinga_url_svc == "http://old/x");
  // simple mode derives URLs, keeps stored advanced ones
  preferences.store.clear(); preferences.putInt("imode", 0); preferences.putString("ibase", "http://ic:8080");
  preferences.putString("iurl_s", "http://keep/me"); loadSettings();
  CHECK(icinga_url_svc.startsWith("http://ic:8080/icingadb/services?"));
  CHECK(preferences.getString("iurl_s", "") == "http://keep/me");
  preferences.putInt("iauth", 0); loadSettings(); CHECK(icinga_auth == false);
  preferences.store.clear();
}

static void test_json_api() {
  wifi_ssid = "a\"b<c\\"; last_icinga_object_name = "Service: h!\"x\"";
  { DynamicJsonDocument d(4096); CHECK(!deserializeJson(d, statusJson()));   // status_json_escapes
    CHECK(String((const char*)d["version"]) == "5.5.1");
    CHECK(String((const char*)d["object"]) == "Service: h!\"x\""); }
  { DynamicJsonDocument d(8192); String c = configJson(); CHECK(!deserializeJson(d, c));
    CHECK(String((const char*)d["ssid"]) == "a\"b<c\\");
    CHECK((int)d["tz_list"].size() == TZ_COUNT);
    CHECK((int)d["blocks"].size() == BH_BLOCKS);
    wifi_pass = "SECRETwifi"; icinga_pass = "SECRETicinga"; web_pass = "SECRETweb";
    c = configJson(); CHECK(c.find("SECRET") == std::string::npos); }
  is_alarm_active = false; alarm_confirm_count = 1; icinga_reachable = true; manual_override_active = false;
  { DynamicJsonDocument d(4096); deserializeJson(d, statusJson());
    CHECK(String((const char*)d["state"]) == "confirming"); }
  is_alarm_active = true; bh_enabled = false;
  { DynamicJsonDocument d(4096); deserializeJson(d, statusJson()); CHECK(String((const char*)d["state"]) == "alarm"); }
  icinga_reachable = false;
  { DynamicJsonDocument d(4096); deserializeJson(d, statusJson()); CHECK(String((const char*)d["state"]) == "unreachable"); }
  is_alarm_active = false; alarm_confirm_count = 0; icinga_reachable = false;
  wifi_ssid = ""; wifi_pass = ""; last_icinga_object_name = "None";
}

static void test_panel_page() {
  String page(PANEL_HTML);
  CHECK(sizeof(PANEL_HTML) <= 30720);
  CHECK(page.find("<script src") == std::string::npos);
  CHECK(page.find("<link") == std::string::npos);
  CHECK(page.find("@import") == std::string::npos);
  for (const char* k : {"/api/status", "/api/config", "/save", "/toggle", "name=\"tzn\"", "name=\"iauth\"",
                        "name=\"iurl_c\"", "name=\"ibase\"", "name=\"imode\"", "name=\"ssid\"", "name=\"wpass\"",
                        "name=\"iurl_s\"", "name=\"iurl_h\"", "name=\"iuser\"", "name=\"ipass\"", "name=\"poll\"",
                        "name=\"rchk\"", "name=\"thr\"", "name=\"init\"", "name=\"rint\"", "name=\"rdur\"",
                        "name=\"ethdis\"", "name=\"bh_en\"", "name=\"wu\"", "name=\"wp\"", "name=\"fing\"", "name=\"lang\""})
    { if (page.find(k) == std::string::npos) printf("  missing: %s\n", k); CHECK(page.find(k) != std::string::npos); }
  CHECK(page.find("innerHTML") == std::string::npos);   // data only via textContent / value
}

static void test_reliability() {
  // manual_end_turns_relay_off
  digitalWrite(RELAY_1_PIN, RELAY_ON);
  manual_override_active = false; current_state = STATE_IDLE; is_alarm_active = false;
  is_network_error = false; bh_enabled = false;
  updateRelayLogic();
  CHECK(digitalRead(RELAY_1_PIN) == RELAY_OFF);
  // cooldown keeps the siren off even if something left it on
  digitalWrite(RELAY_1_PIN, RELAY_ON);
  current_state = STATE_COOLDOWN; is_alarm_active = true; state_start_time = millis();
  updateRelayLogic();
  CHECK(digitalRead(RELAY_1_PIN) == RELAY_OFF);
  current_state = STATE_IDLE; is_alarm_active = false;

  confirm_threshold = 3;
  // error_keeps_alarm
  alarm_confirm_count = 3; is_alarm_active = true;
  applyPollResult(false, true);
  CHECK(is_alarm_active && alarm_confirm_count == 3);
  // clean_none_clears
  applyPollResult(false, false);
  CHECK(!is_alarm_active && alarm_confirm_count == 0);
  // problem_counts
  applyPollResult(true, false);
  CHECK(alarm_confirm_count == 1 && !is_alarm_active);
  applyPollResult(true, true);               // a problem seen wins over another endpoint's error
  CHECK(alarm_confirm_count == 2);
  alarm_confirm_count = 0;

  // watchdog follows the poll interval
  poll_interval_ms = 120000; CHECK(effectiveWatchdogMs() == 270000);
  poll_interval_ms = 10000;  CHECK(effectiveWatchdogMs() == 60000);
  poll_interval_ms = 30000;
}

// Tiny local Icinga stand-in for end-to-end checkIcinga() tests.
static httplib::Server g_icinga;
static void start_fake_icinga() {
  static bool started = false; if (started) return; started = true;
  auto date = [](httplib::Response& r) { r.set_header("Date", "Sat, 13 Jun 2026 07:30:00 GMT"); };
  g_icinga.Get("/ok",   [date](const httplib::Request&, httplib::Response& r) { date(r); r.set_content("[]", "application/json"); });
  g_icinga.Get("/prob", [date](const httplib::Request&, httplib::Response& r) { date(r); r.set_content("[{\"name\":\"x\",\"display_name\":\"X\"}]", "application/json"); });
  g_icinga.Get("/bad",  [date](const httplib::Request&, httplib::Response& r) { date(r); r.set_content("<html>login</html>", "text/html"); });
  g_icinga.Get("/404",  [](const httplib::Request&, httplib::Response& r) { r.status = 404; r.set_content("nope", "text/plain"); });
  std::thread([] { g_icinga.listen("127.0.0.1", 18080); }).detach();
  for (int i = 0; i < 100 && !g_icinga.is_running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
}
#define U(p) String("http://127.0.0.1:18080" p)

static void poll_setup(String svc, String host, String custom) {
  icinga_mode = 1; icinga_url_svc = svc; icinga_url_host = host; icinga_url_custom = custom;
  alarm_confirm_count = 0; is_alarm_active = false; custom_error = "";
  icinga_reachable = true; is_network_error = false;
  last_successful_data_time = millis() - 1000000;   // stale
}
static bool fresh() { return millis() - last_successful_data_time < 5000; }

static void test_clean_poll() {
  start_fake_icinga();
  // clean poll -> fresh + reachable
  poll_setup(U("/ok"), U("/ok"), ""); checkIcinga();
  CHECK(icinga_reachable && fresh() && !is_alarm_active);
  // 200 but not JSON (e.g. SSO login page) -> not fresh, not reachable
  poll_setup(U("/bad"), U("/ok"), ""); checkIcinga();
  CHECK(!icinga_reachable); CHECK(!fresh());
  // services 404 while hosts OK -> not fresh, not reachable
  poll_setup(U("/404"), U("/ok"), ""); checkIcinga();
  CHECK(!icinga_reachable); CHECK(!fresh());
  // a real problem counts even if another endpoint errors
  poll_setup(U("/prob"), U("/404"), ""); checkIcinga();
  CHECK(alarm_confirm_count == 1); CHECK(fresh());
  // nothing configured -> never "OK"
  poll_setup("", "", ""); checkIcinga();
  CHECK(!icinga_reachable); CHECK(!fresh()); CHECK(last_connection_status == "No Icinga URL");
  // custom-only config: custom is the required source
  poll_setup("", "", U("/ok")); checkIcinga();
  CHECK(icinga_reachable && fresh());
  poll_setup("", "", U("/404")); checkIcinga();
  CHECK(!icinga_reachable); CHECK(!fresh());
  poll_setup("", "", U("/prob")); checkIcinga();
  CHECK(alarm_confirm_count == 1);
  // custom as optional 3rd query: its failure is a warning only
  poll_setup(U("/ok"), U("/ok"), U("/404")); checkIcinga();
  CHECK(icinga_reachable && fresh()); CHECK(custom_error != "");
  poll_setup(U("/ok"), U("/ok"), "http://127.0.0.1:1/x"); checkIcinga();
  CHECK(icinga_reachable); CHECK(custom_error != "");
  poll_setup(U("/ok"), U("/ok"), U("/ok")); checkIcinga();
  CHECK(custom_error == "");
  icinga_mode = 0; icinga_url_custom = "";
}

static void test_save_guard() {
  // A save from a form that never loaded (only lang posted) must not wipe settings.
  preferences.store.clear();
  preferences.putString("ssid", "home"); preferences.putULong("poll", 30000); preferences.putInt("imode", 1);
  server.test_args = { {"lang", "pl"} };
  CHECK(!saveSettingsFromArgs());
  CHECK(preferences.getString("ssid", "") == "home");
  CHECK(preferences.getULong("poll", 0) == 30000);
  CHECK(preferences.getInt("imode", 9) == 1);
  // A full form with a cleared number keeps the stored number.
  server.test_args = { {"imode", "1"}, {"ssid", "home"}, {"poll", ""}, {"rchk", "10"}, {"thr", "3"},
                       {"init", "30"}, {"rint", "5"}, {"rdur", "15"}, {"tzn", "UTC"}, {"lang", "en"} };
  CHECK(saveSettingsFromArgs());
  CHECK(preferences.getULong("poll", 0) == 30000);
  CHECK(preferences.getULong("rchk", 0) == 10000);
  server.test_args.clear(); preferences.store.clear();
}

static void test_ap_reconnect() {
  // Don't kick STA reconnects (channel scans) while a phone is on the config AP.
  wifi_ssid = "home"; WiFi.st = 0; config_ap_active = true; WiFi.stations = 1;
  last_wifi_check_time = millis() - 100000; WiFi.reconnects = 0;
  ensureWiFiConnection(); CHECK(WiFi.reconnects == 0);
  WiFi.stations = 0; last_wifi_check_time = millis() - 100000;
  ensureWiFiConnection(); CHECK(WiFi.reconnects == 1);
  WiFi.st = WL_CONNECTED; config_ap_active = false; wifi_ssid = "";
}

static void test_hostname() {
  // The device announces itself as "lighthouse" (router list, lighthouse.local).
  wifi_ssid = "home"; WiFi.hostname = "";
  setupWiFi();
  CHECK(WiFi.hostname == "lighthouse");
  wifi_ssid = "";
}

static void test_error_log() {
  start_fake_icinga();
  clearErrorLog();
  poll_setup(U("/404"), U("/ok"), ""); checkIcinga();
  CHECK(err_count == 1);
  CHECK(errAt(0).type == "Service");
  CHECK(errAt(0).what == "HTTP 404");
  CHECK(errAt(0).url == U("/404"));
  CHECK(errAt(0).detail.find("nope") != std::string::npos);
  CHECK(errAt(0).count == 1);
  checkIcinga();                                   // same error again -> counted, not duplicated
  CHECK(err_count == 1 && errAt(0).count == 2);
  poll_setup(U("/bad"), U("/ok"), ""); checkIcinga();
  CHECK(err_count == 2 && errAt(0).what.startsWith("Not JSON"));
  CHECK(errAt(0).detail.find("login") != std::string::npos);
  poll_setup("http://127.0.0.1:1/x", U("/ok"), ""); checkIcinga();
  CHECK(errAt(0).what == "Connection error");
  CHECK(errAt(0).detail == "connection refused");
  poll_setup(U("/ok"), U("/ok"), "http://127.0.0.1:1/x"); checkIcinga();   // optional custom is logged too
  CHECK(errAt(0).type == "Custom");
  { DynamicJsonDocument d(8192); CHECK(!deserializeJson(d, statusJson()));
    CHECK((int)d["errors"].size() == err_count);
    CHECK(String((const char*)d["errors"][0]["type"]) == "Custom");
    CHECK((int)d["errors"][3]["count"] == 2); }
  // alternating Service/Host errors are counted, not repeated
  clearErrorLog();
  for (int i = 0; i < 3; i++) { poll_setup(U("/404"), U("/404?h"), ""); checkIcinga(); }
  CHECK(err_count == 2);
  CHECK(errAt(0).type == "Host" && errAt(0).count == 3);
  CHECK(errAt(1).type == "Service" && errAt(1).count == 3);
  for (int i = 0; i < 20; i++) { poll_setup(String("http://127.0.0.1:18080/404?") + String(i), U("/ok"), ""); checkIcinga(); }
  CHECK(err_count == ERR_LOG_N);                   // bounded ring buffer
  clearErrorLog(); icinga_mode = 0; icinga_url_custom = "";
}

// A server that holds every request for 3 s (Icinga hanging / unreachable).
static httplib::Server g_slow;
static void start_slow_icinga() {
  static bool started = false; if (started) return; started = true;
  g_slow.Get("/hang", [](const httplib::Request&, httplib::Response& r) {
    std::this_thread::sleep_for(std::chrono::milliseconds(3000)); r.set_content("[]", "application/json"); });
  std::thread([] { g_slow.listen("127.0.0.1", 18081); }).detach();
  for (int i = 0; i < 100 && !g_slow.is_running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
}

static void test_poll_worker() {
  // The query runs in a worker; the main loop never waits for Icinga.
  start_slow_icinga();
  std::atomic<bool> stop{false};
  std::thread worker([&] { while (!stop) { pollWorkerStep(); std::this_thread::sleep_for(std::chrono::milliseconds(5)); } });
  poll_setup("http://127.0.0.1:18081/hang", "", "");
  poll_state = POLL_IDLE; last_poll_time = millis() - 1000000;
  unsigned long t0 = millis();
  icingaPollTick();                                  // starts the poll, does not wait
  CHECK(millis() - t0 < 100);
  CHECK(poll_state != POLL_IDLE);
  t0 = millis();
  String s = statusJson();                           // panel answers while Icinga hangs
  CHECK(millis() - t0 < 100 && s.length() > 10);
  icingaPollTick();                                  // still busy: nothing new starts, nothing blocks
  CHECK(millis() - t0 < 100);
  for (int i = 0; i < 300 && poll_state != POLL_DONE; i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  CHECK(poll_state == POLL_DONE);
  icingaPollTick();                                  // main loop applies the result
  CHECK(poll_state == POLL_IDLE);
  CHECK(icinga_reachable && fresh());
  CHECK(millis() - last_poll_time < 200);            // next interval counts from the end of the poll
  stop = true; worker.join();
  icinga_mode = 0; icinga_url_svc = ""; icinga_url_host = "";
}

static void test_skip_dead_server() {
  // A server that refused the connection is not asked again in the same cycle.
  start_fake_icinga();
  clearErrorLog();
  poll_setup("http://127.0.0.1:1/svc", "http://127.0.0.1:1/host", ""); checkIcinga();
  CHECK(err_count == 1);
  CHECK(errAt(0).type == "Service" && errAt(0).what == "Connection error");
  CHECK(!icinga_reachable); CHECK(!fresh());
  // a different server is still asked
  clearErrorLog();
  poll_setup("http://127.0.0.1:1/svc", U("/ok"), ""); checkIcinga();
  CHECK(err_count == 1); CHECK(!icinga_reachable);
  clearErrorLog(); icinga_mode = 0; icinga_url_svc = ""; icinga_url_host = "";
}

static void test_simple_saves_derived_urls() {
  // Simple mode fills "More options": the derived URLs are what gets stored.
  preferences.store.clear();
  server.test_args = { {"imode", "0"}, {"ibase", "http://ic:8080/"}, {"poll", "30"},
                       {"iurl_s", "http://stale/s"}, {"iurl_h", "http://stale/h"} };
  CHECK(saveSettingsFromArgs());
  CHECK(preferences.getString("iurl_s", "") == simpleUrlSvc("http://ic:8080/"));
  CHECK(preferences.getString("iurl_h", "") == simpleUrlHost("http://ic:8080/"));
  // More options is manual: what the user typed is stored.
  server.test_args = { {"imode", "1"}, {"poll", "30"}, {"iurl_s", "http://manual/s"}, {"iurl_h", "http://manual/h"}, {"iurl_c", "http://manual/c"} };
  CHECK(saveSettingsFromArgs());
  CHECK(preferences.getString("iurl_s", "") == "http://manual/s");
  CHECK(preferences.getString("iurl_c", "") == "http://manual/c");
  server.test_args.clear(); preferences.store.clear();
}

static void test_ntp() {
  uint8_t req[48];
  ntpBuildRequest(req);
  CHECK(req[0] == 0x23);                       // LI=0, VN=4, mode=3 (client)
  // Server reply: mode 4, stratum 1, transmit timestamp = 2026-06-13 07:30:00 UTC
  uint8_t r[48] = {0};
  r[0] = 0x24; r[1] = 1;
  uint32_t secs = (uint32_t)(1781335800UL + 2208988800UL);
  r[40] = secs >> 24; r[41] = secs >> 16; r[42] = secs >> 8; r[43] = secs;
  time_t e = 0;
  CHECK(ntpParse(r, 48, e) && e == 1781335800);
  CHECK(!ntpParse(r, 47, e));                  // short packet
  r[1] = 0; CHECK(!ntpParse(r, 48, e));        // stratum 0 = kiss-o'-death
  r[1] = 1; r[0] = 0x23; CHECK(!ntpParse(r, 48, e));   // not a server reply
  // NTP wins over Icinga's Date header while fresh; Icinga is the fallback
  time_valid = false; time_src = 0;
  captureHttpDate("Sat, 13 Jun 2026 07:30:00 GMT");
  CHECK(time_valid && time_src == 1 && sync_epoch == 1781335800);
  setClockFromNtp(1781339400);
  CHECK(time_src == 2 && sync_epoch == 1781339400);
  captureHttpDate("Sat, 13 Jun 2026 07:30:00 GMT");
  CHECK(sync_epoch == 1781339400);             // ignored: NTP is fresh
  ntp_ok_ms = millis() - 3 * 3600000UL;        // NTP stale -> Icinga may set it again
  captureHttpDate("Sat, 13 Jun 2026 07:30:00 GMT");
  CHECK(sync_epoch == 1781335800 && time_src == 1);
  { DynamicJsonDocument d(8192); CHECK(!deserializeJson(d, statusJson()));
    CHECK(String((const char*)d["time_src"]) == "icinga"); }
  time_valid = false; time_src = 0; ntp_ok_ms = 0;
}

static void test_alarm_phase() {
  String ph; long left = -1;
  bh_enabled = false; manual_override_active = false; is_network_error = false;
  is_alarm_active = false; current_state = STATE_IDLE;
  alarmPhase(ph, left); CHECK(ph == "");
  is_alarm_active = true; init_alarm_duration_ms = 10000; reminder_interval_ms = 900000; reminder_duration_ms = 5000;
  current_state = STATE_INITIAL_ALARM; state_start_time = millis() - 3000;
  alarmPhase(ph, left); CHECK(ph == "siren" && left >= 6 && left <= 7);
  current_state = STATE_COOLDOWN; state_start_time = millis() - 60000;
  alarmPhase(ph, left); CHECK(ph == "pause" && left >= 839 && left <= 840);
  current_state = STATE_REMINDER_ALARM; state_start_time = millis();
  alarmPhase(ph, left); CHECK(ph == "siren" && left >= 4 && left <= 5);
  // muted outside the schedule: Sat 13 Jun 2026 09:30 Warsaw, schedule Mon-Fri 6-18 -> Mon 06:00
  tz_name = "Europe/Warsaw"; applyTimeZone();
  bh_enabled = true; bh_days[0] = 0x1F; bh_s[0] = 6; bh_e[0] = 18;
  for (int i = 1; i < BH_BLOCKS; i++) bh_days[i] = 0;
  time_valid = true; sync_epoch = 1781335800; sync_millis = millis();
  alarmPhase(ph, left); CHECK(ph == "muted");
  CHECK(left >= 1781496000L - 1781335800L - 1 && left <= 1781496000L - 1781335800L);   // until Mon 06:00 CEST
  { DynamicJsonDocument d(8192); CHECK(!deserializeJson(d, statusJson()));
    CHECK(String((const char*)d["phase"]) == "muted"); CHECK(d["phase_left"].as<long>() > 0);
    CHECK(d.containsKey("next_poll")); }
  bh_enabled = false; is_alarm_active = false; current_state = STATE_IDLE; time_valid = false;
  tz_name = "UTC"; applyTimeZone();
}

static void test_static_ip() {
  CHECK(validIp("10.10.100.50"));
  CHECK(validIp("255.255.255.0"));
  CHECK(!validIp("10.10.100"));
  CHECK(!validIp("10.10.100.256"));
  CHECK(!validIp("10.10.100.5x"));
  CHECK(!validIp(""));
  // save: per-interface static settings
  preferences.store.clear();
  server.test_args = { {"imode", "0"}, {"poll", "30"},
    {"wst", "1"}, {"wip", "10.10.100.50"}, {"wmask", "255.255.255.0"}, {"wgw", "10.10.100.1"}, {"wdns", ""},
    {"est", "0"}, {"ntps", "ntp.metas.ch"} };
  CHECK(saveSettingsFromArgs());
  CHECK(preferences.getInt("wst", 0) == 1);
  CHECK(preferences.getString("wip", "") == "10.10.100.50");
  CHECK(preferences.getInt("est", 1) == 0);
  CHECK(preferences.getString("ntp", "x") == "ntp.metas.ch");
  // invalid static IP -> refused, nothing written
  preferences.store.clear();
  server.test_args = { {"imode", "0"}, {"poll", "30"}, {"ssid", "x"},
    {"est", "1"}, {"eip", "10.0.0.999"}, {"emask", "255.255.255.0"}, {"egw", "10.0.0.1"} };
  CHECK(!saveSettingsFromArgs());
  CHECK(preferences.store.empty());
  CHECK(save_error.length() > 0);
  // ntp custom + off + junk
  server.test_args = { {"imode", "0"}, {"poll", "30"}, {"ntps", "custom"}, {"ntpc", " time.lan "} };
  CHECK(saveSettingsFromArgs()); CHECK(preferences.getString("ntp", "") == "time.lan");
  server.test_args = { {"imode", "0"}, {"poll", "30"}, {"ntps", ""} };
  CHECK(saveSettingsFromArgs()); CHECK(preferences.getString("ntp", "x") == "");
  server.test_args = { {"imode", "0"}, {"poll", "30"}, {"ntps", "custom"}, {"ntpc", "bad host;rm"} };
  CHECK(!saveSettingsFromArgs());
  // load + config json
  preferences.store.clear();
  preferences.putInt("est", 1); preferences.putString("eip", "10.0.0.5");
  loadSettings();
  CHECK(eth_static && eth_ip == "10.0.0.5" && ntp_server == "pool.ntp.org");
  { DynamicJsonDocument d(8192); CHECK(!deserializeJson(d, configJson()));
    CHECK(d["est"].as<bool>()); CHECK(String((const char*)d["eip"]) == "10.0.0.5");
    CHECK(String((const char*)d["ntp"]) == "pool.ntp.org"); }
  server.test_args.clear(); preferences.store.clear(); loadSettings();
}

static void test_console() {
  preferences.store.clear(); loadSettings(); consoleLine("discard");
  CHECK(consoleLine("help").find("wifi ssid") != std::string::npos);
  CHECK(consoleLine("bogus").find("Unknown") != std::string::npos);
  // staged, not written until save
  consoleLine("wifi ssid My Home Net");
  consoleLine("wifi pass s3cret");
  CHECK(preferences.getString("ssid", "") == "");
  String sh = consoleLine("show");
  CHECK(sh.find("My Home Net") != std::string::npos);
  CHECK(sh.find("s3cret") == std::string::npos);          // passwords never printed
  consoleLine("wifi static 10.10.100.50 255.255.255.0 10.10.100.1");
  CHECK(consoleLine("eth static 10.0.0.5 255.255.255.0").find("Usage") != std::string::npos);
  CHECK(consoleLine("eth static 10.0.0.999 255.255.255.0 10.0.0.1").find("Invalid") != std::string::npos);
  consoleLine("eth off");
  consoleLine("admin pass newpw");
  consoleLine("icinga url http://ic:8080/");
  consoleLine("icinga login off");
  consoleLine("ntp ntp.metas.ch");
  consoleCommit();                                         // what `save` does before restarting
  CHECK(preferences.getString("ssid", "") == "My Home Net");
  CHECK(preferences.getString("wpass", "") == "s3cret");
  CHECK(preferences.getInt("wst", 0) == 1 && preferences.getString("wgw", "") == "10.10.100.1");
  CHECK(preferences.getInt("ethdis", 0) == 1);
  CHECK(preferences.getString("wp", "") == "newpw");
  CHECK(preferences.getInt("imode", 1) == 0 && preferences.getString("ibase", "") == "http://ic:8080/");
  CHECK(preferences.getString("iurl_s", "") == simpleUrlSvc("http://ic:8080/"));
  CHECK(preferences.getInt("iauth", 1) == 0);
  CHECK(preferences.getString("ntp", "") == "ntp.metas.ch");
  // discard drops staged changes
  consoleLine("wifi ssid Other"); consoleLine("discard"); consoleCommit();
  CHECK(preferences.getString("ssid", "") == "My Home Net");
  // wifi off, ntp off
  consoleLine("wifi off"); consoleLine("ntp off"); consoleCommit();
  CHECK(preferences.getString("ssid", "x") == "" && preferences.getString("ntp", "x") == "");
  // factory reset needs confirmation
  CHECK(consoleLine("factory-reset").find("yes") != std::string::npos);
  CHECK(preferences.getString("wp", "") == "newpw");
  // log quieting
  console_log = true; console_last_input = 0; CHECK(logAllowed());
  console_last_input = millis(); CHECK(!logAllowed());
  consoleLine("log off"); console_last_input = 0; CHECK(!logAllowed());
  consoleLine("log on"); CHECK(logAllowed());
  CHECK(consoleLine("status").find("State") != std::string::npos);
  // keyboard input: CR/LF ends a line, backspace edits, arrow keys are swallowed
  consoleLine("discard");
  Serial.in = "wifi ssid Labx\x08" "b\x1b[A\r\n"; pollConsole();
  CHECK(consoleLine("show").find("Lab") != std::string::npos);
  CHECK(consoleLine("show").find("Labx") == std::string::npos);
  Serial.out.clear(); Serial.in = "wifi pass hunter2\r"; pollConsole();
  CHECK(Serial.out.find("hunter2") == std::string::npos);   // password echo masked
  consoleLine("discard");
  // split screen: settings/commands on top, a fixed log window at the bottom
  Serial.out.clear(); consoleLine("ui on");
  CHECK(console_ui);
  CHECK(Serial.out.find("\x1b[1;16r") != std::string::npos);    // 24 rows: scroll region 1..16
  Serial.out.clear(); logLine("[test] hello");
  CHECK(Serial.out.find("[test] hello") != std::string::npos);
  CHECK(Serial.out.find("\x1b" "7") != std::string::npos);      // drawn with cursor save/restore
  Serial.in = "\x1b[40;120R"; pollConsole();                      // terminal size reply
  CHECK(term_rows == 40);
  Serial.out.clear(); consoleLine("ui off");
  CHECK(!console_ui && Serial.out.find("\x1b[r") != std::string::npos);
  // plain mode: logs held back while typing
  console_log = true; console_last_input = millis();
  Serial.out.clear(); logLine("[test] quiet"); CHECK(Serial.out.find("quiet") == std::string::npos);
  console_last_input = 0;
  Serial.out.clear(); logLine("[test] loud"); CHECK(Serial.out.find("loud") != std::string::npos);
  term_rows = 24;
  preferences.store.clear(); loadSettings();
}

int main() {
  test_skip_dead_server();
  test_poll_worker();
  test_ntp();
  test_alarm_phase();
  test_static_ip();
  test_console();
  test_error_log();
  test_simple_saves_derived_urls();
  test_hostname();
  test_clean_poll();
  test_save_guard();
  test_ap_reconnect();
  test_reliability();
  test_panel_page();
  test_json_api();
  test_time();
  test_icinga_modes();
  if (g_fail) { printf("%d/%d CHECKS FAILED\n", g_fail, g_checks); return 1; }
  printf("ALL TESTS PASSED (%d checks)\n", g_checks);
  return 0;
}
