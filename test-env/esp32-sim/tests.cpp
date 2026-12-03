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
    CHECK(String((const char*)d["version"]) == "5.4.0");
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

int main() {
  test_reliability();
  test_panel_page();
  test_json_api();
  test_time();
  test_icinga_modes();
  if (g_fail) { printf("%d/%d CHECKS FAILED\n", g_fail, g_checks); return 1; }
  printf("ALL TESTS PASSED (%d checks)\n", g_checks);
  return 0;
}
