/*
 * ======================================================================================
 * Project: icinga-lighthouse (IMPROVED)
 * Description: LilyGO T-Relay 4-Channel Monitor for Icinga2 API
 * Updates: Security Fixes (TLS/Auth), Memory Optimization (Chunked HTML), Reliability
 * ======================================================================================
 *
 * --- SIMULATION MODE (Uncomment to use with Wokwi Simulator) ---
 * // #define SIMULATION_MODE
 * 
 * Instructions:
 * 1. Install "Wokwi for VS Code" extension.
 * 2. Uncomment the line above (#define SIMULATION_MODE).
 * 3. Ensure "Wokwi IoT Gateway" is running on your PC.
 * 4. Press F1 -> "Wokwi: Start Simulation".
 * 
 * Note: In simulation, use your PC's IP address for Icinga, not localhost!
 */

// --- SIMULATION MODE ---
// To run in Podman/Docker (Linux Simulation):
// This block allows compiling the .ino file as a C++ Linux app.
#ifdef LINUX_SIM
  #include "MockESP.h"
  // REMOVED DEFINITIONS FROM HERE TO AVOID REDEFINITION ERROR
#else
  #include <WiFi.h>
  #include <WebServer.h>
  #include <HTTPClient.h>
  #include <WiFiClientSecure.h>
  #include <ArduinoJson.h>
  #include <Preferences.h>
  #include <Ethernet.h>            // WIZnet W5500 (T-Relay W5500 shield H671)
  #include <SPI.h>
  #include "soc/soc.h"
  #include "soc/rtc_cntl_reg.h"
  #include <esp_task_wdt.h>
  #include <esp_timer.h>
  #include <ESPmDNS.h>
  #include <WiFiUdp.h>
  #include <atomic>
  
  // Configuration for Real ESP32
  // ... (Wokwi or Physical)
#endif    

// --- PIN DEFINITIONS ---
#define RELAY_1_PIN 21
#define RELAY_2_PIN 19
#define RELAY_3_PIN 18
#define RELAY_4_PIN 5
#define STATUS_LED_PIN 25

// --- W5500 Ethernet (LilyGo T-Relay-4 W5500 shield H671) ---
// Pinout per LilyGo pin_config.h / ESPHome yaml. None clash with relays/LED.
#define ETH_W5500_SCLK 22
#define ETH_W5500_MISO 13
#define ETH_W5500_MOSI 26
#define ETH_W5500_CS   27
#define ETH_W5500_RST  23
#define ETH_W5500_INT  36

#define RELAY_ON  HIGH  
#define RELAY_OFF LOW   

#define FW_VERSION "5.5.1"
#define DEVICE_HOSTNAME "lighthouse"   // DHCP hostname + mDNS name (lighthouse.local)

Preferences preferences;
WebServer server(80);


// --- CONFIGURATION ---
String wifi_ssid = "";
String wifi_pass = "";

// Data source: Icinga DB Web JSON API (NOT the Icinga2 core API).
// We ask Icinga *Web* for unhandled problems, so acknowledged / in-downtime /
// flapping objects are filtered out server-side (is_acknowledged=n, etc.).
// http:// uses a plain socket; https:// uses TLS (insecure / no cert check).
// limit=1 keeps the JSON tiny — we only need "is there any problem?".
String icinga_url_svc = "http://192.168.1.100:8080/icingadb/services?service.state.soft_state=2&service.state.is_acknowledged=n&service.state.in_downtime=n&service.state.is_flapping=n&limit=1";
String icinga_url_host = "http://192.168.1.100:8080/icingadb/hosts?host.state.soft_state=1&host.state.is_acknowledged=n&host.state.in_downtime=n&host.state.is_flapping=n&limit=1";

String icinga_user = "admin";   // Icinga Web login (not the icinga2 API user)
String icinga_pass = "admin";
// Icinga setup mode: 0 = simple (base URL, URLs derived), 1 = advanced (explicit URLs).
int icinga_mode = 0;
String icinga_base = "";          // simple mode, e.g. http://192.168.1.100:8080
String icinga_url_custom = "";    // advanced mode: optional 3rd query (any element = problem)
bool icinga_auth = true;          // false = kiosk/anonymous Icinga Web (no Authorization header)
String custom_error = "";         // last custom-query failure ("" = OK / not run); warning only
String web_user = "admin";
String web_pass = "admin";
String system_lang = "en";
String tls_fingerprint = ""; // Stores SHA1 fingerprint (reserved; TLS is insecure for now)

// Ethernet (W5500): auto-used when the shield is detected, unless disabled here.
bool eth_disabled = false;   // panel toggle: force WiFi even if a W5500 is present

// Timings
unsigned long poll_interval_ms = 30000;       // normal poll cadence
unsigned long recheck_interval_ms = 10000;    // fast re-poll while confirming a fresh problem
unsigned long init_alarm_duration_ms = 30000;
unsigned long reminder_interval_ms = 300000;
unsigned long reminder_duration_ms = 15000;
unsigned long watchdog_timeout_ms = 60000;

// Confirmation threshold: a problem must be seen this many consecutive polls
// before the siren fires. Debounces transient/false positives. Configurable.
int confirm_threshold = 3;

// Business-hours schedule: when enabled, the siren only sounds when the current
// time matches one of the time blocks. Alerts are still detected and shown in
// the UI outside the schedule — only the relay is suppressed. The clock comes
// from the HTTP "Date" header of Icinga's replies (WiFi + Ethernet, no NTP).
//
// Each block = a day mask (bit0=Mon .. bit6=Sun; 0 disables the block) plus an
// [start, end) hour window. The siren fires if ANY block matches now.
#define BH_BLOCKS 4
bool bh_enabled = false;          // restrict siren to the schedule
String tz_name  = "UTC";         // time zone name from TZ_TABLE (DST handled via POSIX TZ)
int  bh_days[BH_BLOCKS] = { 0x1F, 0, 0, 0 };   // default block 1: Mon-Fri
int  bh_s[BH_BLOCKS]    = { 6,  0, 0, 0 };      // start hour (inclusive)
int  bh_e[BH_BLOCKS]    = { 18, 0, 0, 0 };      // end hour (exclusive)

// State
unsigned long last_poll_time = 0;
unsigned long last_successful_data_time = 0;
unsigned long last_wifi_check_time = 0;

// LED & Manual
unsigned long last_blink_time = 0;
bool led_state = false;
unsigned long last_manual_action_time = 0;
bool manual_override_active = false;

// Status
String last_connection_status = "STARTUP";
String last_icinga_object_name = "None";
bool icinga_reachable = false;
String eth_cur_ip = "";            // Ethernet IP, cached so the panel never touches the W5500

// One Icinga poll: a copy of the config in, the results out. The worker task
// fills it without touching any global; applyPoll() moves the results into the
// globals on the main loop, so the panel never waits for Icinga.
struct PollErr { String type, what, url, detail; };
struct PollCtx {
  String url_svc, url_host, url_custom;
  bool has_custom = false, eth = false, auth = false;
  String user, pass;
  bool failed = false;               // the last query hit a transport/HTTP/JSON error
  String url;                        // URL of the query in progress (for the error log)
  String dead_host;                  // host:port that failed to connect in this cycle
  String status, object, next_check, date, custom_error;
  bool problem = false, any_error = false, queried = false;
  PollErr errs[4]; int n_err = 0;
};
enum { POLL_IDLE = 0, POLL_BUSY = 1, POLL_DONE = 2 };
std::atomic<int> poll_state(POLL_IDLE);   // BUSY: the worker owns poll_job; DONE: main applies it
PollCtx poll_job;

// Recent Icinga query errors for the panel (ring buffer, newest at err_head).
// A repeat of a listed error only bumps its count (and moves it to the top).
#define ERR_LOG_N 8
struct ErrEntry { String when, type, what, url, detail; int count; };
ErrEntry err_log[ERR_LOG_N];
int err_head = 0, err_count = 0;

// Passes bytes through to ArduinoJson while keeping the first 160 for the error log.
class SnipStream : public Stream {
public:
  explicit SnipStream(Stream& s) : src(s) {}
  int available() override { return src.available(); }
  int read() override {
    int c = src.read();
    if (c >= 0 && snip.length() < 160) snip += (char)(c < 32 ? ' ' : c);
    return c;
  }
#ifndef LINUX_SIM
  int peek() override { return src.peek(); }
  size_t write(uint8_t) override { return 0; }
#endif
  String snip;
private:
  Stream& src;
};

bool is_alarm_active = false;
bool is_network_error = false;
int alarm_confirm_count = 0;       // consecutive polls that saw a problem
String last_next_check = "";       // next_check hint from Icinga (for the UI)
bool eth_present = false;          // W5500 chip detected on SPI at boot
bool eth_active = false;           // Ethernet has an IP (updated from net events)
bool config_ap_active = false;     // the config access point is currently up

// Brute-force protection for the web panel: slow every failed login and lock the
// panel after too many in a row. Lockout is global (a sustained attack briefly
// locks everyone out) and auto-expires.
const int AUTH_MAX_FAILS = 5;
const unsigned long AUTH_LOCKOUT_MS = 60000;   // lock 60s after AUTH_MAX_FAILS fails
int auth_fail_count = 0;
unsigned long auth_lock_until = 0;             // millis deadline; 0 = not locked

// Clock: UTC epoch synced from the HTTP "Date" header of Icinga's replies, then
// advanced with millis() between polls. Local time via POSIX TZ (setenv/tzset).
bool time_valid = false;
time_t sync_epoch = 0;             // UTC epoch at the last sync
unsigned long sync_millis = 0;     // millis() at the last sync
int time_src = 0;                  // 0 = none, 1 = Icinga "Date" header, 2 = NTP
unsigned long ntp_ok_ms = 0;       // millis() of the last good NTP reply (valid while time_src == 2)
String ntp_server = "pool.ntp.org"; // "" = NTP off (Icinga Date header only)
const unsigned long NTP_FRESH_MS = 2UL * 3600000UL;   // Icinga's Date is ignored while NTP is this fresh

// Static IP (per interface). Empty DNS = use the gateway.
bool wifi_static = false, eth_static = false;
String wifi_ip, wifi_mask, wifi_gw, wifi_dns;
String eth_ip, eth_mask, eth_gw, eth_dns;
String save_error = "";            // why the last saveSettingsFromArgs() refused

// USB serial console (emergency configuration over the cable).
bool console_log = true;           // "log off" silences poll/error logs for good
unsigned long console_last_input = 0;   // millis() of the last keystroke (0 = none)
bool console_ui = false;           // split screen: commands on top, log window at the bottom
bool console_restart = false;      // set by save / reboot / factory-reset
int term_rows = 24;
#define LOG_N 6
String log_ring[LOG_N];
int log_head = 0, log_n = 0;
struct Pending { String key, val; bool isInt; };
#define PEND_N 24
Pending pend[PEND_N];
int pend_n = 0;

struct TzEntry { const char* name; const char* posix; };
const TzEntry TZ_TABLE[] = {
  { "UTC", "UTC0" },
  { "Europe/Warsaw", "CET-1CEST,M3.5.0,M10.5.0/3" },
  { "Europe/Berlin", "CET-1CEST,M3.5.0,M10.5.0/3" },
  { "Europe/London", "GMT0BST,M3.5.0/1,M10.5.0" },
  { "Europe/Lisbon", "WET0WEST,M3.5.0/1,M10.5.0" },
  { "Europe/Helsinki", "EET-2EEST,M3.5.0/3,M10.5.0/4" },
  { "Europe/Athens", "EET-2EEST,M3.5.0/3,M10.5.0/4" },
  { "Europe/Kyiv", "EET-2EEST,M3.5.0/3,M10.5.0/4" },
  { "Europe/Moscow", "MSK-3" },
  { "Europe/Istanbul", "<+03>-3" },
  { "America/New_York", "EST5EDT,M3.2.0,M11.1.0" },
  { "America/Chicago", "CST6CDT,M3.2.0,M11.1.0" },
  { "America/Denver", "MST7MDT,M3.2.0,M11.1.0" },
  { "America/Los_Angeles", "PST8PDT,M3.2.0,M11.1.0" },
  { "America/Sao_Paulo", "<-03>3" },
  { "Asia/Dubai", "<+04>-4" },
  { "Asia/Kolkata", "IST-5:30" },
  { "Asia/Bangkok", "<+07>-7" },
  { "Asia/Shanghai", "CST-8" },
  { "Asia/Tokyo", "JST-9" },
  { "Australia/Sydney", "AEST-10AEDT,M10.1.0,M4.1.0/3" },
  { "Pacific/Auckland", "NZST-12NZDT,M9.5.0,M4.1.0/3" },
  { "UTC-12", "<-12>12" }, { "UTC-11", "<-11>11" }, { "UTC-10", "<-10>10" },
  { "UTC-9", "<-09>9" },   { "UTC-8", "<-08>8" },   { "UTC-7", "<-07>7" },
  { "UTC-6", "<-06>6" },   { "UTC-5", "<-05>5" },   { "UTC-4", "<-04>4" },
  { "UTC-3", "<-03>3" },   { "UTC-2", "<-02>2" },   { "UTC-1", "<-01>1" },
  { "UTC+1", "<+01>-1" },  { "UTC+2", "<+02>-2" },  { "UTC+3", "<+03>-3" },
  { "UTC+4", "<+04>-4" },  { "UTC+5", "<+05>-5" },  { "UTC+6", "<+06>-6" },
  { "UTC+7", "<+07>-7" },  { "UTC+8", "<+08>-8" },  { "UTC+9", "<+09>-9" },
  { "UTC+10", "<+10>-10" },{ "UTC+11", "<+11>-11" },{ "UTC+12", "<+12>-12" },
  { "UTC+13", "<+13>-13" },{ "UTC+14", "<+14>-14" },
};
const int TZ_COUNT = sizeof(TZ_TABLE) / sizeof(TZ_TABLE[0]);

enum AlarmState { STATE_IDLE, STATE_INITIAL_ALARM, STATE_COOLDOWN, STATE_REMINDER_ALARM };
AlarmState current_state = STATE_IDLE;
unsigned long state_start_time = 0;

// Declarations
void loadSettings();
void setupWiFi();
void setupNetwork();
bool networkUp();
String localIPStr();
void handleRoot();
void handleSave();
void handleToggle();
void handleApiStatus();
void handleApiConfig();
void checkIcinga();
bool requireAuth();
bool queryIcingaEndpoint(String url, String typeName, PollCtx& c);
bool queryCustomEndpoint(PollCtx& c);
void logIcingaError(const String& type, const String& what, const String& url, const String& detail);
void pollErr(PollCtx& c, const String& type, const String& what, const String& detail);
void applyPollIfDone();
void icingaPollTick();
void pollWorkerStep();
PollCtx pollSnapshot();
void runPoll(PollCtx& c);
void applyPoll(const PollCtx& c);
String readSnippet(Stream& s);
void captureHttpDate(String d);
void logLine(const String& s);
void alarmPhase(String& phase, long& left);
long nextPollIn();
void pollConsole();
void maintainNtp();
bool alertsAllowedNow();
String localTimeStr();
void updateRelayLogic();
unsigned long effectiveWatchdogMs();
void ensureWiFiConnection();
void updateStatusLED();
String getUptimeStr();

void setup() {
  // --- SIMULATION MODE ---
  #ifdef LINUX_SIM
    // No Brownout Detector in Sim
    Serial.println("--- VIRTUAL ESP32 RUNNING IN DOCKER ---");
  #else
    // DISABLE BROWNOUT DETECTOR
    WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0); 
  #endif 

  Serial.begin(115200);
  delay(1000);
  Serial.println("\n--- icinga-lighthouse v" FW_VERSION " (Icinga DB Web + Ethernet + Schedule blocks) Booting... ---");

  pinMode(RELAY_1_PIN, OUTPUT);
  pinMode(RELAY_2_PIN, OUTPUT);
  pinMode(RELAY_3_PIN, OUTPUT);
  pinMode(RELAY_4_PIN, OUTPUT);
  pinMode(STATUS_LED_PIN, OUTPUT);
  
  digitalWrite(RELAY_1_PIN, RELAY_OFF);
  digitalWrite(RELAY_2_PIN, RELAY_OFF);
  digitalWrite(RELAY_3_PIN, RELAY_OFF);
  digitalWrite(RELAY_4_PIN, RELAY_OFF);
  digitalWrite(STATUS_LED_PIN, LOW);

  loadSettings();

  #ifdef LINUX_SIM
    // Override settings for the Docker test-env AFTER loadSettings()
    // (Preferences are not persisted in the Linux mock). Point at icingadb-web.
    wifi_ssid = "DOCKER_NET";
    icinga_mode = 1;
    icinga_auth = true;
    wifi_pass = "";
    icinga_user = "admin";
    icinga_pass = "admin";
    icinga_url_svc = "http://icingaweb2:8080/icingadb/services?service.state.soft_state=2&service.state.is_acknowledged=n&service.state.in_downtime=n&service.state.is_flapping=n&limit=1";
    icinga_url_host = "http://icingaweb2:8080/icingadb/hosts?host.state.soft_state=1&host.state.is_acknowledged=n&host.state.in_downtime=n&host.state.is_flapping=n&limit=1";
    // Fast cadence so the demo reacts quickly.
    poll_interval_ms = 6000;
    recheck_interval_ms = 2000;
  #endif

  setupNetwork();

  server.on("/", handleRoot);
  server.on("/save", HTTP_POST, handleSave);
  server.on("/toggle", HTTP_POST, handleToggle);
  server.on("/api/status", handleApiStatus);
  server.on("/api/config", handleApiConfig);
  server.begin();
  last_successful_data_time = millis(); 

#ifndef LINUX_SIM
  // Hardware task watchdog: reboot if loop() hangs. 90 s is above the longest
  // blocking path (two queries x (5 s TLS handshake + 4 s + 4 s timeouts)).
  esp_task_wdt_init(90, true);
  esp_task_wdt_add(NULL);
  // Icinga queries run in their own task on core 0 (loop() is on core 1).
  xTaskCreatePinnedToCore(icingaTask, "icinga", 12288, NULL, 1, NULL, 0);
#else
  std::thread([] { for (;;) { pollWorkerStep(); usleep(10000); } }).detach();
#endif
}

void loop() {
#ifndef LINUX_SIM
  esp_task_wdt_reset();
#endif
  server.handleClient();
  pollConsole();
  unsigned long current_millis = millis();
  updateStatusLED();

#ifndef LINUX_SIM
  // Keep the Ethernet lease alive and track cable plug/unplug at runtime.
  // The W5500 is used by one task at a time: skip this while a poll owns it.
  if (eth_present && poll_state.load() == POLL_IDLE) {
    static unsigned long last_eth_check = 0;
    if (current_millis - last_eth_check > 3000) {
      last_eth_check = current_millis;
      Ethernet.maintain();
      IPAddress ip = Ethernet.localIP();
      eth_active = (Ethernet.linkStatus() == LinkON) && (ip != IPAddress(0, 0, 0, 0));
      eth_cur_ip = ip.toString();
    }
  }
#endif

  if (manual_override_active) {
    if (current_millis - last_manual_action_time > 60000) {
      manual_override_active = false;
    }
  }

  // Try to (re)connect WiFi whenever it's configured and Ethernet isn't
  // already covering us. This runs regardless of ap_mode below, so the
  // device keeps attempting recovery on its own once the AP/router returns.
  if (wifi_ssid != "" && !eth_active) ensureWiFiConnection();

  // Live link check, not the boot-time latch: wifi_connected_mode only says
  // WiFi *has* connected at some point, so use current WiFi.status() too --
  // otherwise a WiFi drop after a successful boot connection (e.g. in
  // Ethernet+WiFi hot-standby, once Ethernet also drops) would never raise
  // the recovery config AP again for the rest of the uptime.
  bool wifi_up_now = (wifi_ssid != "") && (WiFi.status() == WL_CONNECTED);
  bool ap_mode = (!eth_active && !wifi_up_now);
#ifndef LINUX_SIM
  // Announce http://lighthouse.local once WiFi is up (also when it comes up late).
  static bool mdns_on = false;
  if (wifi_up_now && !mdns_on && MDNS.begin(DEVICE_HOSTNAME)) {
    MDNS.addService("http", "tcp", 80);
    mdns_on = true;
  }
#endif
  static unsigned long link_up_since = 0;
  if (ap_mode) link_up_since = 0;
  else if (link_up_since == 0) link_up_since = current_millis ? current_millis : 1;
  if (!ap_mode && config_ap_active && current_millis - link_up_since > 60000) {
    WiFi.softAPdisconnect(true);
    config_ap_active = false;
  }
  applyPollIfDone();
  if (!ap_mode) {
    if (networkUp()) {
       if (poll_state.load() == POLL_IDLE) maintainNtp();   // NTP may use the W5500 too
       icingaPollTick();
    } else {
       last_connection_status = eth_present ? "ETH no link" : "No WiFi";
       icinga_reachable = false;
    }
  } else {
    is_network_error = true;
    icinga_reachable = false;
    // Lost every link (e.g. Ethernet-only and the cable was pulled, or WiFi
    // hot-standby dropped after connecting once). Raise the config AP so the
    // device stays reachable for reconfiguration.
    if (!config_ap_active) {
      WiFi.softAP("icinga-lighthouse-cfg", "admin123");
      config_ap_active = true;
    }
    last_connection_status = "AP Mode";
  }

  // Soft Watchdog
  if (millis() - last_successful_data_time > effectiveWatchdogMs()) {
    if (!is_network_error) {
      is_network_error = true;
      last_connection_status = "Data Timeout";
      is_alarm_active = false; 
      icinga_reachable = false; 
    }
  }

  updateRelayLogic();
}

// --- DICTIONARY LOGIC ---
void updateStatusLED() {
  unsigned long now = millis();
  unsigned long interval = icinga_reachable ? 1000 : 200;
  if (now - last_blink_time > interval) {
    last_blink_time = now;
    led_state = !led_state;
    digitalWrite(STATUS_LED_PIN, led_state ? HIGH : LOW);
  }
}

// Confirmation bookkeeping for one poll. A failed query is NOT "no problem":
// on error (and no problem seen) the count and alarm state are left alone, and
// the data watchdog takes over if errors persist.
void applyPollResult(bool problem, bool error) {
  if (problem) {
    if (alarm_confirm_count < confirm_threshold) alarm_confirm_count++;
  } else if (!error) {
    alarm_confirm_count = 0;
    last_icinga_object_name = "None";
    last_next_check = "";
  }
  is_alarm_active = (alarm_confirm_count >= confirm_threshold);
}

// Adaptive cadence: while a fresh problem is still being confirmed (count
// between 1 and threshold-1) poll fast, so we don't wait a full poll_interval
// for the next confirmation. The interval counts from the end of the last poll.
void applyPollIfDone() {
  if (poll_state.load() != POLL_DONE) return;
  applyPoll(poll_job);
  last_poll_time = millis();
  poll_state.store(POLL_IDLE);
}

void icingaPollTick() {
  applyPollIfDone();
  if (poll_state.load() != POLL_IDLE) return;
  bool confirming = (alarm_confirm_count > 0 && alarm_confirm_count < confirm_threshold);
  unsigned long effective_interval = confirming ? recheck_interval_ms : poll_interval_ms;
  if (millis() - last_poll_time < effective_interval) return;
  poll_job = pollSnapshot();
  poll_state.store(POLL_BUSY);       // the worker task picks it up
}

// Worker side: run a handed-over poll. Touches only poll_job.
void pollWorkerStep() {
  if (poll_state.load() != POLL_BUSY) return;
  runPoll(poll_job);
  poll_state.store(POLL_DONE);
}

#ifndef LINUX_SIM
// Icinga queries live here (core 0), so DNS/TCP/TLS waits never stall loop().
void icingaTask(void* arg) {
  esp_task_wdt_add(NULL);
  for (;;) {
    esp_task_wdt_reset();
    pollWorkerStep();
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}
#endif

PollCtx pollSnapshot() {
  PollCtx c;
  c.url_svc = icinga_url_svc; c.url_host = icinga_url_host; c.url_custom = icinga_url_custom;
  c.has_custom = (icinga_mode == 1);
  c.eth = eth_active;
  c.auth = icinga_auth; c.user = icinga_user; c.pass = icinga_pass;
  return c;
}

// The queries of one poll. Runs in the worker task: results go into c only.
void runPoll(PollCtx& c) {
  bool has_svc  = c.url_svc.length() > 5;
  bool has_host = c.url_host.length() > 5;
  bool has_custom = (c.has_custom && c.url_custom.length() > 5);
  // With no services/hosts URL, the custom query is the (required) source.
  bool custom_required = has_custom && !has_svc && !has_host;
  bool service_alarm = false, host_alarm = false, custom_alarm = false;

  if (has_svc) {
#ifndef LINUX_SIM
    esp_task_wdt_reset();
#endif
    service_alarm = queryIcingaEndpoint(c.url_svc, "Service", c);
    c.any_error |= c.failed; c.queried = true;
  }
  if (!service_alarm && has_host) {
#ifndef LINUX_SIM
    esp_task_wdt_reset();
#endif
    host_alarm = queryIcingaEndpoint(c.url_host, "Host", c);
    c.any_error |= c.failed; c.queried = true;
  }
  if (custom_required) {
#ifndef LINUX_SIM
    esp_task_wdt_reset();
#endif
    custom_alarm = queryIcingaEndpoint(c.url_custom, "Custom", c);
    c.any_error |= c.failed; c.queried = true;
  } else if (has_custom && !service_alarm && !host_alarm) {
#ifndef LINUX_SIM
    esp_task_wdt_reset();
#endif
    custom_alarm = queryCustomEndpoint(c);   // optional: warning only
  }

  if (!c.queried) { c.any_error = true; c.status = "No Icinga URL"; }
  c.problem = service_alarm || host_alarm || custom_alarm;
}

// Main loop side: move a finished poll into the globals.
void applyPoll(const PollCtx& c) {
  for (int i = 0; i < c.n_err; i++)
    logIcingaError(c.errs[i].type, c.errs[i].what, c.errs[i].url, c.errs[i].detail);
  if (c.date != "") captureHttpDate(c.date);   // keep device clock fresh
  last_connection_status = c.status;
  custom_error = c.custom_error;
  if (c.problem) { last_icinga_object_name = c.object; last_next_check = c.next_check; }

  // The siren only arms once the problem has been confirmed N polls in a row.
  applyPollResult(c.problem, c.any_error);

  // Reachability and data freshness come only from this poll's overall outcome
  // (not from whichever query ran last): data is fresh when every required query
  // succeeded, or when a problem was actually read. Otherwise the data watchdog
  // in loop() eventually flags "Data Timeout".
  icinga_reachable = !c.any_error || c.problem;
  if (!c.any_error || c.problem) {
    last_successful_data_time = millis();
    is_network_error = false;
  }

  logLine("[checkIcinga] problem=" + String(c.problem ? 1 : 0) +
                 " confirm=" + String(alarm_confirm_count) + "/" + String(confirm_threshold) +
                 " alarm=" + String(is_alarm_active ? 1 : 0) + (c.any_error ? " error" : ""));
}

// One poll, start to finish, on the calling thread (tests).
void checkIcinga() {
  PollCtx c = pollSnapshot();
  runPoll(c);
  applyPoll(c);
}

// --- Time & business hours (time is taken from the HTTP "Date" header) -----

const char* tzPosixFor(const String& name) {
  for (int i = 0; i < TZ_COUNT; i++) if (name == TZ_TABLE[i].name) return TZ_TABLE[i].posix;
  return "UTC0";
}

// Legacy v5.3 numeric UTC offset -> fixed zone name ("UTC", "UTC+2", "UTC-5").
String tzNameForOffset(int hours) {
  if (hours == 0) return "UTC";
  return String(hours > 0 ? "UTC+" : "UTC-") + String(hours > 0 ? hours : -hours);
}

void applyTimeZone() {
  setenv("TZ", tzPosixFor(tz_name), 1);
  tzset();
}

// Days since 1970-01-01 for a proleptic Gregorian date (H. Hinnant's algorithm).
long daysFromCivil(int y, int m, int d) {
  y -= m <= 2;
  long era = (y >= 0 ? y : y - 399) / 400;
  long yoe = y - era * 400;
  long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

// Parse an IMF-fixdate value, e.g. "Sat, 13 Jun 2026 07:30:00 GMT", into a UTC epoch.
bool parseHttpDate(const String& in, time_t& out) {
  String d = in; d.trim();
  if (d.startsWith("Date:")) { d = d.substring(5); d.trim(); }
  if (d.length() < 25 || d[3] != ',') return false;
  const char* months = "JanFebMarAprMayJunJulAugSepOctNovDec";
  String mon = d.substring(8, 11);
  int m = -1;
  for (int i = 0; i < 12; i++) if (strncmp(months + i * 3, mon.c_str(), 3) == 0) m = i + 1;
  int day = d.substring(5, 7).toInt();
  int year = d.substring(12, 16).toInt();
  int hh = d.substring(17, 19).toInt(), mm = d.substring(20, 22).toInt(), ss = d.substring(23, 25).toInt();
  if (m < 0 || day < 1 || day > 31 || year < 2000 || hh > 23 || mm > 59 || ss > 60) return false;
  out = (time_t)daysFromCivil(year, m, day) * 86400 + hh * 3600 + mm * 60 + ss;
  return true;
}

void captureHttpDate(String d) {
  time_t e;
  if (!parseHttpDate(d, e)) return;
  if (time_src == 2 && millis() - ntp_ok_ms < NTP_FRESH_MS) return;   // NTP wins while fresh
  sync_epoch = e; sync_millis = millis(); time_valid = true; time_src = 1;
}

// --- NTP (own SNTP client: one UDP request, works over WiFi and the W5500) ---
void ntpBuildRequest(uint8_t* p) {
  memset(p, 0, 48);
  p[0] = 0x23;                       // LI = 0, version 4, mode 3 (client)
}

// Transmit timestamp of a server reply -> UTC epoch.
bool ntpParse(const uint8_t* p, size_t n, time_t& out) {
  if (n < 48) return false;
  if ((p[0] & 7) != 4) return false;          // not a server reply
  if (p[1] == 0 || p[1] > 15) return false;   // stratum 0 = kiss-o'-death / invalid
  uint32_t secs = ((uint32_t)p[40] << 24) | ((uint32_t)p[41] << 16) | ((uint32_t)p[42] << 8) | p[43];
  if (secs < 2208988800UL) return false;
  out = (time_t)(secs - 2208988800UL);
  return true;
}

void setClockFromNtp(time_t e) {
  sync_epoch = e; sync_millis = millis(); time_valid = true;
  time_src = 2; ntp_ok_ms = millis();
}

#ifndef LINUX_SIM
bool ntpQuery(UDP& udp, const String& host) {
  uint8_t pkt[48];
  ntpBuildRequest(pkt);
  if (!udp.begin(2390)) return false;
  bool ok = false;
  if (udp.beginPacket(host.c_str(), 123)) {
    udp.write(pkt, 48);
    if (udp.endPacket()) {
      unsigned long t0 = millis();
      while (millis() - t0 < 1500) {
        if (udp.parsePacket() >= 48) {
          udp.read(pkt, 48);
          time_t e;
          if (ntpParse(pkt, 48, e)) { setClockFromNtp(e); ok = true; }
          break;
        }
        delay(10);
      }
    }
  }
  udp.stop();
  return ok;
}
#endif

// Sync once the link is up, then hourly; after a failure retry every 60 s.
void maintainNtp() {
  static unsigned long last_try = 0;
  static bool tried = false, last_ok = false;
  if (ntp_server == "") return;
  if (tried && millis() - last_try < (last_ok ? 3600000UL : 60000UL)) return;
  tried = true; last_try = millis();
#ifndef LINUX_SIM
  if (eth_active) { EthernetUDP u; last_ok = ntpQuery(u, ntp_server); }
  else            { WiFiUDP u;     last_ok = ntpQuery(u, ntp_server); }
  logLine(String("[ntp] ") + ntp_server + (last_ok ? " ok" : " no reply"));
#endif
}

// UTC epoch at a given millis() reading (unsigned subtraction survives the 49.7-day wrap).
time_t epochAt(unsigned long ms) {
  return sync_epoch + (time_t)((uint32_t)(ms - sync_millis) / 1000UL);
}

bool localTm(struct tm& out) {
  if (!time_valid) return false;
  time_t now = epochAt(millis());
  localtime_r(&now, &out);
  return true;
}

// True if the local time falls inside any enabled business-hours block.
bool scheduleAllows(const struct tm& lt) {
  int dayBit = 1 << ((lt.tm_wday + 6) % 7);   // 0=Sun..6=Sat -> bit0=Mon..bit6=Sun
  int h = lt.tm_hour;
  for (int i = 0; i < BH_BLOCKS; i++) {
    if (!(bh_days[i] & dayBit)) continue;          // block off or wrong day
    int s = bh_s[i], e = bh_e[i];
    bool inWin = (s <= e) ? (h >= s && h < e) : (h >= s || h < e);  // e<s spans midnight
    if (inWin) return true;
  }
  return false;
}

// True if the siren may sound now. Fails open until the time is known, so a
// fresh boot never silently swallows alerts.
bool alertsAllowedNow() {
  if (!bh_enabled) return true;
  struct tm lt;
  if (!localTm(lt)) return true;
  return scheduleAllows(lt);
}

// Local time as "Www HH:MM" for the UI ("--" if unknown).
String localTimeStr() {
  struct tm lt;
  if (!localTm(lt)) return "--";
  char buf[16];
  strftime(buf, sizeof(buf), "%a %H:%M", &lt);
  return String(buf);
}

// --- Icinga DB Web query (shared parser + WiFi/HTTPClient & Ethernet paths) ---
//
// The URL already carries the state + "not handled" filters, so any element of
// the returned array is a real, unmuted problem. Response is a TOP-LEVEL ARRAY:
//   [ { "name":.., "display_name":.., "host":{"display_name":..},
//       "state":{"soft_state":2,"next_check":"2026-..+00:00",..} }, .. ]

// Parses the problem array from a body stream. Fills c.object /
// c.next_check; returns true if at least one problem is present. Keeps only
// the few fields we need (objects are huge), so memory stays small.
bool applyProblemJson(SnipStream& stream, String typeName, PollCtx& c) {
  StaticJsonDocument<256> filter;
  filter[0]["name"] = true;
  filter[0]["display_name"] = true;
  filter[0]["host"]["display_name"] = true;
  filter[0]["state"]["next_check"] = true;

  // Filter keeps only a handful of short fields per element, so even if the URL
  // limit were removed and many problems came back, this stays bounded; with the
  // default limit=1 it is tiny. A NoMemory error counts as a failed query.
  DynamicJsonDocument doc(4096);
  DeserializationError error =
      deserializeJson(doc, stream, DeserializationOption::Filter(filter));
  if (error) {
    c.failed = true; c.status = "JSON err (" + typeName + ")";
    readSnippet(stream);   // pull the rest of the excerpt through the tee
    pollErr(c, typeName, String("JSON error: ") + error.c_str(), stream.snip);
    return false;
  }

  // With a filter, ArduinoJson skips non-JSON input (e.g. an HTML login page)
  // and reports Ok + null: anything that is not an array is a failed query.
  if (!doc.is<JsonArray>()) {
    c.failed = true; c.status = "Not JSON (" + typeName + ")";
    readSnippet(stream);
    pollErr(c, typeName, "Not JSON (login page? wrong URL?)", stream.snip);
    return false;
  }
  JsonArray arr = doc.as<JsonArray>();
  if (arr.size() == 0) return false;

  JsonObject o = arr[0];
  const char* dn = o["display_name"] | o["name"] | "Unknown";
  const char* hn = o["host"]["display_name"] | "";
  String label = String(dn);
  if (typeName == "Service" && hn[0] != '\0') label = String(hn) + "!" + String(dn);
  c.object = typeName + ": " + label;
  c.next_check = String((const char*)(o["state"]["next_check"] | ""));
  return true;
}

#ifndef LINUX_SIM
// HTTP GET over the W5500 (the WIZnet EthernetClient has its own TCP stack and
// can't go through HTTPClient). http:// only — icingadb-web is plain HTTP.
bool queryViaEthernet(String url, String typeName, PollCtx& c) {
  if (!url.startsWith("http://")) {
    c.failed = true; c.status = "ETH needs http";
    pollErr(c, typeName, "Ethernet supports http:// only", "");
    return false;
  }
  String rest = url.substring(7);
  int slash = rest.indexOf('/');
  String hostport = (slash < 0) ? rest : rest.substring(0, slash);
  String path     = (slash < 0) ? "/"  : rest.substring(slash);
  int colon = hostport.indexOf(':');
  String host = (colon < 0) ? hostport : hostport.substring(0, colon);
  int port    = (colon < 0) ? 80       : hostport.substring(colon + 1).toInt();

  EthernetClient client;
  client.setTimeout(4000);
  if (!client.connect(host.c_str(), port)) {
    c.status = "ETH conn fail"; c.failed = true; c.dead_host = hostOf(url);
    pollErr(c, typeName, "Connection error", "Ethernet connect to " + host + ":" + String(port) + " failed");
    return false;
  }

  client.print(String("GET ") + path + " HTTP/1.0\r\n");
  client.print("Host: " + host + "\r\n");
  if (c.auth)
    client.print("Authorization: Basic " + base64Encode(c.user + ":" + c.pass) + "\r\n");
  client.print("Accept: application/json\r\n");
  client.print("Connection: close\r\n\r\n");

  String status = client.readStringUntil('\n');     // "HTTP/1.0 200 OK"
  int code = 0; { int sp = status.indexOf(' '); if (sp > 0) code = status.substring(sp + 1).toInt(); }

  // Hard deadline on the whole header phase. client.setTimeout(4000) only
  // bounds each individual read (a slow/misbehaving server can keep resetting
  // that per-byte budget by trickling data), so without this the loop below
  // could stall this single-threaded device indefinitely on a bad response.
  unsigned long headerDeadline = millis() + 4000;
  bool headerTimeout = false;
  while (client.connected()) {                        // skip headers to blank line
    if ((long)(millis() - headerDeadline) >= 0) { headerTimeout = true; break; }
    String line = client.readStringUntil('\n');
    if (line.length() == 0 || line == "\r") break;
    if (line.startsWith("Date:")) c.date = line;
  }

  if (headerTimeout) {
    c.status = "ETH header timeout"; c.failed = true; c.dead_host = hostOf(url);
    pollErr(c, typeName, "Header timeout", "");
    client.stop(); return false;
  }

  if (code != 200) {
    c.status = "ETH HTTP " + String(code); c.failed = true;
    pollErr(c, typeName, "HTTP " + String(code), readSnippet(client));
    client.stop(); return false;
  }
  c.status = "OK (200/eth)";
  SnipStream body(client);
  bool res = applyProblemJson(body, typeName, c);
  client.stop();
  return res;
}
#endif

// host:port of a URL ("http://ic:8080/x" -> "ic:8080").
String hostOf(const String& url) {
  int s = url.indexOf("://");
  String r = (s < 0) ? url : url.substring(s + 3);
  int slash = r.indexOf('/');
  return (slash < 0) ? r : r.substring(0, slash);
}

bool queryIcingaEndpoint(String url, String typeName, PollCtx& c) {
  c.failed = false;
  c.url = url;
  if (url == "") return false;
  // The server already failed to connect in this poll: don't wait on it again.
  if (c.dead_host != "" && hostOf(url) == c.dead_host) { c.failed = true; return false; }

#ifndef LINUX_SIM
  if (c.eth) return queryViaEthernet(url, typeName, c);
#endif

  // WiFi / sim path via HTTPClient. WiFiClientSecure derives from WiFiClient,
  // so a base pointer drives either transport (TLS picked via the vtable).
  bool https = url.startsWith("https");
  WiFiClientSecure secureClient;
  WiFiClient plainClient;
  WiFiClient* client;
  if (https) {
    secureClient.setInsecure(); secureClient.setTimeout(5);
#ifndef LINUX_SIM
    secureClient.setHandshakeTimeout(5);   // default is 120 s, which would stall loop()
#endif
    client = &secureClient;
  }
  else       { client = &plainClient; }

  HTTPClient http;
  http.useHTTP10(true);
  http.setTimeout(4000);

  if (!http.begin(*client, url)) {
    c.status = "Conn Fail (" + typeName + ")"; c.failed = true;
    pollErr(c, typeName, "Connection error", "invalid URL");
    return false;
  }
  if (c.auth) http.setAuthorization(c.user.c_str(), c.pass.c_str());
  http.addHeader("Accept", "application/json");
  const char* dateHdr[] = { "Date" };
  http.collectHeaders(dateHdr, 1);

  int httpCode = http.GET();
  bool result = false;
  if (httpCode == HTTP_CODE_OK) {
    c.status = "OK (200)";
    c.date = http.header("Date");          // applied on the main loop
    SnipStream body(http.getStream());
    result = applyProblemJson(body, typeName, c);
  } else {
    c.status = "HTTP " + String(httpCode); c.failed = true;
    if (httpCode < 0) { c.dead_host = hostOf(url);
                        pollErr(c, typeName, "Connection error", HTTPClient::errorToString(httpCode)); }
    else              pollErr(c, typeName, "HTTP " + String(httpCode), readSnippet(http.getStream()));
  }
  http.end();
  return result;
}

void clearErrorLog() { err_head = 0; err_count = 0; }
const ErrEntry& errAt(int i) { return err_log[(err_head - i + ERR_LOG_N) % ERR_LOG_N]; }

// Worker side: note an error; applyPoll() adds it to the log on the main loop.
void pollErr(PollCtx& c, const String& type, const String& what, const String& detail) {
  if (c.n_err >= 4) return;
  PollErr& e = c.errs[c.n_err++];
  e.type = type; e.what = what; e.url = c.url; e.detail = detail;
}

void logIcingaError(const String& type, const String& what, const String& url, const String& detail) {
  String when = time_valid ? localTimeStr() : ("uptime " + getUptimeStr());
  // Same error already listed -> bump its count and move it to the top.
  for (int i = 0; i < err_count; i++) {
    ErrEntry& m = err_log[(err_head - i + ERR_LOG_N) % ERR_LOG_N];
    if (m.type == type && m.what == what && m.url == url) {
      ErrEntry e = m;
      e.count++; e.when = when; e.detail = detail;
      for (int j = i; j > 0; j--)
        err_log[(err_head - j + ERR_LOG_N) % ERR_LOG_N] = err_log[(err_head - j + 1 + ERR_LOG_N) % ERR_LOG_N];
      err_log[err_head] = e;
      return;
    }
  }
  if (err_count > 0) err_head = (err_head + 1) % ERR_LOG_N;
  ErrEntry& e = err_log[err_head];
  e.when = when; e.type = type; e.what = what; e.url = url; e.detail = detail; e.count = 1;
  if (err_count < ERR_LOG_N) err_count++;
  logLine("[icinga-error] " + type + " " + what + " " + url + " " + detail);
}

// First bytes of an error response body (Icinga's message), printable only.
String readSnippet(Stream& s) {
  String out;
  unsigned long t0 = millis();
  while (out.length() < 160 && millis() - t0 < 800) {
    if (s.available() > 0) {
      int c = s.read();
      if (c < 0) break;
      out += (char)(c < 32 ? ' ' : c);
    } else if (out.length() > 0) break;
    else delay(10);
  }
  out.trim();
  return out;
}

// The custom query is optional: its failure is only a warning (custom_error) and
// never changes reachability / connection status, which come from svc + host.
bool queryCustomEndpoint(PollCtx& c) {
  String st = c.status;
  bool problem = queryIcingaEndpoint(c.url_custom, "Custom", c);
  c.custom_error = c.failed ? c.status : "";
  c.status = st;
  return problem;
}

// Simple mode: derive the Icinga DB Web problem-list URLs from a base URL.
const char SIMPLE_SVC_PATH[]  = "/icingadb/services?service.state.soft_state=2&service.state.is_acknowledged=n&service.state.in_downtime=n&service.state.is_flapping=n&limit=1";
const char SIMPLE_HOST_PATH[] = "/icingadb/hosts?host.state.soft_state=1&host.state.is_acknowledged=n&host.state.in_downtime=n&host.state.is_flapping=n&limit=1";
String trimBase(String base) {
  base.trim();
  while (base.endsWith("/")) base = base.substring(0, base.length() - 1);
  return base;
}
String simpleUrlSvc(String base) {
  base = trimBase(base);
  if (base == "") return "";
  return base + SIMPLE_SVC_PATH;
}
String simpleUrlHost(String base) {
  base = trimBase(base);
  if (base == "") return "";
  return base + SIMPLE_HOST_PATH;
}

// In simple mode, overwrite the in-RAM URLs (the stored advanced ones stay in NVS).
void applyIcingaMode() {
  if (icinga_mode == 0) {
    icinga_url_svc = simpleUrlSvc(icinga_base);
    icinga_url_host = simpleUrlHost(icinga_base);
  }
}

void setupWiFi() {
  if (wifi_ssid == "") {
    WiFi.softAP("icinga-lighthouse-cfg", "admin123");
    config_ap_active = true;
    return;
  }
  
  WiFi.disconnect(true);
  delay(100);
  WiFi.setHostname(DEVICE_HOSTNAME);   // must be set before WiFi.mode() on core 2.x
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setTxPower(WIFI_POWER_11dBm); 
#ifndef LINUX_SIM
  if (wifi_static) {
    IPAddress ip, mask, gw, dns;
    ip.fromString(wifi_ip); mask.fromString(wifi_mask); gw.fromString(wifi_gw);
    if (!dns.fromString(wifi_dns)) dns = gw;
    WiFi.config(ip, gw, mask, dns);
  }
#endif
  
  WiFi.begin(wifi_ssid.c_str(), wifi_pass.c_str());
  int retries = 0;
  while (WiFi.status() != WL_CONNECTED && retries < 40) {
    delay(500);
    retries++;
  }

  if (WiFi.status() == WL_CONNECTED) {
    config_ap_active = false;
    last_connection_status = "WiFi Connected";
  } else {
    // Keep STA running next to the AP so the loop can still reconnect once the
    // router is back (e.g. after a power cut the router boots slower than us).
    WiFi.mode(WIFI_AP_STA);
    WiFi.softAP("icinga-lighthouse-cfg", "admin123");
    config_ap_active = true;
    last_connection_status = "WiFi Fail";
  }
}

// --- NETWORK: prefer W5500 Ethernet when present, else fall back to WiFi ---

#ifndef LINUX_SIM
// Minimal base64 (for the HTTP Basic auth header on the Ethernet path).
String base64Encode(String in) {
  static const char* t =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  String out; int val = 0, bits = -6;
  for (int i = 0; i < (int)in.length(); i++) {
    val = (val << 8) + (unsigned char)in[i]; bits += 8;
    while (bits >= 0) { out += t[(val >> bits) & 0x3F]; bits -= 6; }
  }
  if (bits > -6) out += t[((val << 8) >> (bits + 8)) & 0x3F];
  while (out.length() % 4) out += '=';
  return out;
}

// Brings up the W5500 shield over SPI using the WIZnet Ethernet library
// (Arduino core 2.x has no SPI PHY support in its built-in ETH). Sets
// eth_present (chip detected) and eth_active (got a DHCP lease + link).
bool setupEthernet() {
  if (eth_disabled) { last_connection_status = "ETH disabled"; return false; }
  SPI.begin(ETH_W5500_SCLK, ETH_W5500_MISO, ETH_W5500_MOSI, ETH_W5500_CS);
  Ethernet.init(ETH_W5500_CS);

  // Locally-administered MAC derived from the ESP32 efuse.
  uint64_t id = ESP.getEfuseMac();
  uint8_t mac[6] = { 0x02, (uint8_t)(id >> 32), (uint8_t)(id >> 24),
                     (uint8_t)(id >> 16), (uint8_t)(id >> 8), (uint8_t)id };

  int ok = 1;
  if (eth_static) {
    IPAddress ip, mask, gw, dns;
    ip.fromString(eth_ip); mask.fromString(eth_mask); gw.fromString(eth_gw);
    if (!dns.fromString(eth_dns)) dns = gw;
    Ethernet.begin(mac, ip, dns, gw, mask);
  } else {
    ok = Ethernet.begin(mac, 8000, 4000);     // DHCP, 8s timeout
  }
  eth_present = (Ethernet.hardwareStatus() != EthernetNoHardware);
  if (!eth_present) { last_connection_status = "No W5500"; return false; }

  eth_active = (ok == 1) && (Ethernet.linkStatus() != LinkOFF);
  eth_cur_ip = Ethernet.localIP().toString();
  last_connection_status = eth_active ? "ETH up"
                         : (Ethernet.linkStatus() == LinkOFF ? "ETH no link" : "ETH no DHCP");
  return eth_active;
}
#endif

void setupNetwork() {
#ifndef LINUX_SIM
  setupEthernet();                 // sets eth_present / eth_active
#endif
  // Bring up WiFi when Ethernet isn't ready (primary path / AP config), OR as a
  // hot standby alongside Ethernet when credentials exist — so pulling the cable
  // later doesn't leave the device unreachable. Skip only when Ethernet is up and
  // no WiFi is configured (then Ethernet alone provides access; no stray AP).
  if (!eth_active || wifi_ssid != "") setupWiFi();
}

bool networkUp() {
#ifdef LINUX_SIM
  return WiFi.status() == WL_CONNECTED;
#else
  return eth_active || (WiFi.status() == WL_CONNECTED);
#endif
}

String localIPStr() {
#ifndef LINUX_SIM
  if (eth_active) return eth_cur_ip;
#endif
  return WiFi.localIP().toString();
}

// Data-timeout window: at least watchdog_timeout_ms, and long enough that a slow
// poll interval doesn't flag a "Data Timeout" between two normal polls.
unsigned long effectiveWatchdogMs() {
  unsigned long w = 2 * poll_interval_ms + 30000;
  return w > watchdog_timeout_ms ? w : watchdog_timeout_ms;
}

static long secsLeft(unsigned long dur, unsigned long elapsed) {
  return elapsed >= dur ? 0 : (long)((dur - elapsed + 999) / 1000);
}

// What the siren does now and for how long (for the panel countdown):
// "siren" (sounding, until it stops), "pause" (until the next reminder),
// "muted" (outside business hours, until the schedule allows it), "" otherwise.
void alarmPhase(String& phase, long& left) {
  phase = ""; left = 0;
  if (manual_override_active || is_network_error || !is_alarm_active) return;
  if (!alertsAllowedNow()) {
    phase = "muted"; left = -1;
    struct tm lt;
    if (!localTm(lt)) return;
    time_t now = epochAt(millis());
    time_t hour0 = now - (lt.tm_min * 60 + lt.tm_sec);     // start of the local hour
    for (int k = 1; k <= 7 * 24; k++) {
      time_t c = hour0 + (time_t)k * 3600;
      struct tm x; localtime_r(&c, &x);
      if (scheduleAllows(x)) { left = (long)(c - now); break; }
    }
    return;
  }
  unsigned long el = millis() - state_start_time;
  switch (current_state) {
    case STATE_INITIAL_ALARM:  phase = "siren"; left = secsLeft(init_alarm_duration_ms, el); break;
    case STATE_COOLDOWN:       phase = "pause"; left = secsLeft(reminder_interval_ms, el); break;
    case STATE_REMINDER_ALARM: phase = "siren"; left = secsLeft(reminder_duration_ms, el); break;
    default: break;
  }
}

// Seconds until the next Icinga query.
long nextPollIn() {
  bool confirming = (alarm_confirm_count > 0 && alarm_confirm_count < confirm_threshold);
  return secsLeft(confirming ? recheck_interval_ms : poll_interval_ms, millis() - last_poll_time);
}

void updateRelayLogic() {
  if (manual_override_active) return; 

  digitalWrite(RELAY_2_PIN, RELAY_OFF);
  digitalWrite(RELAY_3_PIN, RELAY_OFF);
  digitalWrite(RELAY_4_PIN, RELAY_OFF);

  if (is_network_error) {
    if (digitalRead(RELAY_1_PIN) == RELAY_ON) digitalWrite(RELAY_1_PIN, RELAY_OFF);
    return;
  }

  if (!alertsAllowedNow()) {              // outside business hours: keep siren muted
    if (digitalRead(RELAY_1_PIN) == RELAY_ON) digitalWrite(RELAY_1_PIN, RELAY_OFF);
    current_state = STATE_IDLE;
    return;
  }

  unsigned long now = millis();
  unsigned long elapsed = now - state_start_time;

  switch (current_state) {
    case STATE_IDLE:
      if (is_alarm_active) {
        digitalWrite(RELAY_1_PIN, RELAY_ON);
        current_state = STATE_INITIAL_ALARM;
        state_start_time = now;
      }
      break;
    case STATE_INITIAL_ALARM:
      if (!is_alarm_active) {
        digitalWrite(RELAY_1_PIN, RELAY_OFF);
        current_state = STATE_IDLE;
      } else if (elapsed >= init_alarm_duration_ms) {
        digitalWrite(RELAY_1_PIN, RELAY_OFF);
        current_state = STATE_COOLDOWN;
        state_start_time = now;
      }
      break;
    case STATE_COOLDOWN:
      if (!is_alarm_active) {
        current_state = STATE_IDLE;
      } else if (elapsed >= reminder_interval_ms) {
        digitalWrite(RELAY_1_PIN, RELAY_ON);
        current_state = STATE_REMINDER_ALARM;
        state_start_time = now;
      }
      break;
    case STATE_REMINDER_ALARM:
      if (!is_alarm_active) {
        digitalWrite(RELAY_1_PIN, RELAY_OFF);
        current_state = STATE_IDLE;
      } else if (elapsed >= reminder_duration_ms) {
        digitalWrite(RELAY_1_PIN, RELAY_OFF);
        current_state = STATE_COOLDOWN;
        state_start_time = now;
      }
      break;
  }

  // Re-assert the siren level for the current state every loop, so a manual test
  // (or anything else) that left the relay ON can't keep it on in IDLE/COOLDOWN.
  bool want_on = (current_state == STATE_INITIAL_ALARM || current_state == STATE_REMINDER_ALARM);
  if ((digitalRead(RELAY_1_PIN) == RELAY_ON) != want_on) digitalWrite(RELAY_1_PIN, want_on ? RELAY_ON : RELAY_OFF);
}

// Authenticates a request with brute-force protection. Returns true only when
// the credentials are valid; otherwise it has already sent the response (401, or
// 429 while locked out) and the caller must just return.
bool requireAuth() {
  unsigned long now = millis();

  // Locked out -> reject without even checking the password.
  if (auth_lock_until && (long)(now - auth_lock_until) < 0) {
    server.send(429, "text/plain", "Too many failed logins. Locked, try again later.");
    return false;
  }
  if (auth_lock_until) { auth_lock_until = 0; auth_fail_count = 0; }  // lock expired

  if (server.authenticate(web_user.c_str(), web_pass.c_str())) {
    auth_fail_count = 0;
    return true;
  }

  // Failed attempt: throttle hard (this also stalls the attacker's request),
  // and lock the panel once too many pile up.
  auth_fail_count++;
  delay(800);
  if (auth_fail_count >= AUTH_MAX_FAILS) {
    auth_lock_until = now + AUTH_LOCKOUT_MS;
    server.send(429, "text/plain", "Too many failed logins. Locked for 60s.");
    return false;
  }
  server.requestAuthentication();
  return false;
}

// IMPROVED: Saves Web Credentials and TLS Fingerprint
bool saveSettingsFromArgs();

void handleSave() {
  if (!requireAuth()) return;
  if (!saveSettingsFromArgs()) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"" + save_error + "\"}");
    return;
  }
  server.send(200, "application/json", "{\"ok\":true}");
  delay(1000);
  ESP.restart();
}

// Writes the posted settings to NVS. Returns false (nothing written) when the
// post is not a complete panel form.
// A numeric form field that is missing or blank keeps the stored value.
bool numArg(const char* name, long& out) {
  String v = server.arg(name); v.trim();
  if (v.length() == 0) return false;
  out = v.toInt();
  return true;
}

bool validIp(const String& s) {
  const char* p = s.c_str();
  int parts = 0;
  while (true) {
    int v = 0, d = 0;
    while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); d++; p++; if (d > 3) return false; }
    if (d == 0 || v > 255) return false;
    parts++;
    if (*p == '.' && parts < 4) { p++; continue; }
    return *p == 0 && parts == 4;
  }
}

bool validHost(const String& s) {
  if (s.length() == 0 || s.length() > 63) return false;
  for (unsigned int i = 0; i < s.length(); i++) {
    char c = s[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-')) return false;
  }
  return true;
}

// ip + mask + gateway must be valid; DNS may be empty (then the gateway is used).
bool validStatic(const String& ip, const String& mask, const String& gw, const String& dns) {
  return validIp(ip) && validIp(mask) && validIp(gw) && (dns.length() == 0 || validIp(dns));
}

String trimmedArg(const char* name) { String v = server.arg(name); v.trim(); return v; }

bool saveSettingsFromArgs() {
  // Every panel form posts imode (a radio, always checked) and poll; without
  // them this is not a complete form (e.g. the config never loaded) -> refuse,
  // instead of wiping WiFi, Icinga, timings and the schedule.
  save_error = "";
  if (!server.hasArg("imode") || !server.hasArg("poll")) { save_error = "incomplete form"; return false; }

  // Validate before writing anything: a bad static IP or NTP host is refused whole.
  bool n_wst = server.arg("wst") == "1", n_est = server.arg("est") == "1";
  if (n_wst && !validStatic(trimmedArg("wip"), trimmedArg("wmask"), trimmedArg("wgw"), trimmedArg("wdns")))
    save_error = "WiFi: invalid static IP / mask / gateway / DNS";
  if (n_est && !validStatic(trimmedArg("eip"), trimmedArg("emask"), trimmedArg("egw"), trimmedArg("edns")))
    save_error = "Ethernet: invalid static IP / mask / gateway / DNS";
  String n_ntp = ntp_server;
  if (server.hasArg("ntps")) {
    n_ntp = server.arg("ntps") == "custom" ? trimmedArg("ntpc") : trimmedArg("ntps");
    if (n_ntp.length() > 0 && !validHost(n_ntp)) save_error = "invalid NTP server name";
  }
  if (save_error.length() > 0) return false;

  String new_ssid = server.arg("ssid");
  String new_pass = server.arg("wpass");
  new_ssid.trim(); new_pass.trim();

  preferences.putString("ssid", new_ssid);
  // Passwords: only overwrite when a new value is given, so a blank field
  // (we never pre-fill passwords into the HTML) keeps the stored one.
  if (new_pass.length() > 0) preferences.putString("wpass", new_pass);
  int n_imode = server.arg("imode").toInt() == 1 ? 1 : 0;
  preferences.putInt("imode", n_imode);
  String n_ibase = server.arg("ibase"); n_ibase.trim();
  preferences.putString("ibase", n_ibase);
  preferences.putInt("iauth", server.arg("iauth") == "1" ? 1 : 0);
  if (n_imode == 1) {               // More options: URLs are entered by hand
    preferences.putString("iurl_s", server.arg("iurl_s"));
    preferences.putString("iurl_h", server.arg("iurl_h"));
    preferences.putString("iurl_c", server.arg("iurl_c"));
  } else {                          // Simple fills More options with the derived URLs
    preferences.putString("iurl_s", simpleUrlSvc(n_ibase));
    preferences.putString("iurl_h", simpleUrlHost(n_ibase));
  }
  preferences.putString("iuser", server.arg("iuser"));
  String n_ipass = server.arg("ipass"); n_ipass.trim();
  if (n_ipass.length() > 0) preferences.putString("ipass", n_ipass);
  preferences.putString("lang", server.arg("lang"));
  
  // FIX: Save Web User/Pass if changed
  String n_wu = server.arg("wu"); n_wu.trim();
  String n_wp = server.arg("wp"); n_wp.trim();
  if (n_wu.length() > 0 && n_wp.length() > 0) {
     preferences.putString("wu", n_wu);
     preferences.putString("wp", n_wp);
  }

  // NEW: Save Fingerprint
  String n_fing = server.arg("fing");
  n_fing.trim();
  preferences.putString("fing", n_fing);
  
  long n;
  if (numArg("poll", n)) preferences.putULong("poll", (unsigned long)constrain(n, 1L, 3600L) * 1000);
  if (numArg("rchk", n)) preferences.putULong("rchk", (unsigned long)constrain(n, 1L, 3600L) * 1000);
  if (numArg("thr", n))  preferences.putInt("thr", (int)constrain(n, 1L, 20L));
  eth_disabled = (server.arg("ethdis").toInt() == 1);
  preferences.putInt("ethdis", eth_disabled ? 1 : 0);
  bh_enabled = (server.arg("bh_en").toInt() == 1);
  preferences.putInt("bh_en", bh_enabled ? 1 : 0);
  String n_tzn = server.arg("tzn");
  if (String(tzPosixFor(n_tzn)) != "UTC0" || n_tzn == "UTC") preferences.putString("tzn", n_tzn);
  for (int i = 0; i < BH_BLOCKS; i++) {
    int days = 0;
    for (int d = 0; d < 7; d++)
      if (server.arg(("b" + String(i) + "d" + String(d)).c_str()) == "1") days |= (1 << d);
    bh_days[i] = days;
    bh_s[i] = constrain((int)server.arg(("bs" + String(i)).c_str()).toInt(), 0, 23);
    bh_e[i] = constrain((int)server.arg(("be" + String(i)).c_str()).toInt(), 0, 23);
    preferences.putInt((String("bd") + i).c_str(), bh_days[i]);
    preferences.putInt((String("bs") + i).c_str(), bh_s[i]);
    preferences.putInt((String("be") + i).c_str(), bh_e[i]);
  }
  if (numArg("init", n)) preferences.putULong("init", (unsigned long)constrain(n, 1L, 3600L) * 1000);
  if (numArg("rint", n)) preferences.putULong("rint", (unsigned long)constrain(n, 1L, 1440L) * 60 * 1000);
  if (numArg("rdur", n)) preferences.putULong("rdur", (unsigned long)constrain(n, 1L, 3600L) * 1000);
  preferences.putInt("wst", n_wst ? 1 : 0);
  preferences.putString("wip", trimmedArg("wip"));  preferences.putString("wmask", trimmedArg("wmask"));
  preferences.putString("wgw", trimmedArg("wgw"));  preferences.putString("wdns", trimmedArg("wdns"));
  preferences.putInt("est", n_est ? 1 : 0);
  preferences.putString("eip", trimmedArg("eip"));  preferences.putString("emask", trimmedArg("emask"));
  preferences.putString("egw", trimmedArg("egw"));  preferences.putString("edns", trimmedArg("edns"));
  if (server.hasArg("ntps")) preferences.putString("ntp", n_ntp);


  return true;
}

void handleToggle() {
  if (!requireAuth()) return;
  int r = server.arg("r").toInt();
  if (r == 0) {
      manual_override_active = false;
  }
  int pin = -1;
  if (r == 1) pin = RELAY_1_PIN;
  else if (r == 2) pin = RELAY_2_PIN;
  else if (r == 3) pin = RELAY_3_PIN;
  else if (r == 4) pin = RELAY_4_PIN;
  if (pin != -1) {
    manual_override_active = true;
    last_manual_action_time = millis();
    int state = digitalRead(pin);
    digitalWrite(pin, !state);
  }
  server.send(200, "application/json",
              String("{\"ok\":true,\"relay1\":") + String(digitalRead(RELAY_1_PIN) == RELAY_ON ? 1 : 0) +
              ",\"manual\":" + String(manual_override_active ? "true" : "false") + "}");
}

// Nudge a reconnect at most every 30 s (association + DHCP can take >5 s, and a
// disconnect() would abort an attempt that is still in progress).
void ensureWiFiConnection() {
  if (wifi_ssid == "") return;
  // A reconnect scans all channels, which drops phones off the config AP;
  // don't do it while someone is connected to the AP (likely fixing the SSID).
  if (config_ap_active && WiFi.softAPgetStationNum() > 0) return;
  if (millis() - last_wifi_check_time > 30000) {
    last_wifi_check_time = millis();
    if (WiFi.status() != WL_CONNECTED) WiFi.reconnect();
  }
}

// --- JSON API for the panel ---------------------------------------------------
// Free text is not HTML-escaped here: the page inserts it with textContent.

String statusJson() {
  DynamicJsonDocument doc(8192);
  doc["version"] = FW_VERSION;
  const char* state;
  if (manual_override_active) state = "manual";
  else if (!icinga_reachable) state = "unreachable";
  else if (is_alarm_active && !alertsAllowedNow()) state = "alarm_muted";
  else if (is_alarm_active) state = "alarm";
  else if (alarm_confirm_count > 0) state = "confirming";
  else state = "ok";
  doc["state"] = state;
  doc["object"] = last_icinga_object_name;
  doc["confirm"] = alarm_confirm_count;
  doc["threshold"] = confirm_threshold;
  bool wifi_up = (WiFi.status() == WL_CONNECTED);
#ifdef LINUX_SIM
  doc["link"] = "wifi";
  doc["eth_present"] = false;
  doc["eth_link"] = false;
#else
  doc["link"] = eth_active ? "ethernet" : (wifi_up ? "wifi" : "ap");
  doc["eth_present"] = eth_present;
  doc["eth_link"] = eth_active;
#endif
  doc["ip"] = localIPStr();
  doc["info"] = last_connection_status;
  doc["next_check"] = last_next_check;
  doc["time"] = localTimeStr();
  doc["tz"] = tz_name;
  doc["schedule"] = bh_enabled ? "scheduled" : "24/7";
  doc["uptime"] = getUptimeStr();
  doc["rssi"] = wifi_up ? WiFi.RSSI() : 0;
  doc["heap"] = (unsigned long)ESP.getFreeHeap();
  doc["relay1"] = digitalRead(RELAY_1_PIN) == RELAY_ON;
  doc["manual"] = manual_override_active;
  doc["custom_error"] = custom_error;
  String ph; long left;
  alarmPhase(ph, left);
  doc["phase"] = ph;
  doc["phase_left"] = left;
  doc["next_poll"] = nextPollIn();
  doc["time_src"] = time_src == 2 ? "ntp" : (time_src == 1 ? "icinga" : "none");
  doc["time_host"] = time_src == 2 ? ntp_server : String("");
  doc["time_age"] = time_valid ? (long)((millis() - sync_millis) / 1000) : -1L;
  JsonArray errs = doc.createNestedArray("errors");
  for (int i = 0; i < err_count; i++) {
    const ErrEntry& e = errAt(i);
    JsonObject o = errs.createNestedObject();
    o["when"] = e.when; o["type"] = e.type; o["what"] = e.what;
    o["url"] = e.url; o["detail"] = e.detail; o["count"] = e.count;
  }
  String out;
  serializeJson(doc, out);
  return out;
}

// Current settings for the form. Never includes password values.
String configJson() {
  DynamicJsonDocument doc(6144);
  doc["ssid"] = wifi_ssid;
  doc["has_wpass"] = wifi_pass.length() > 0;
  doc["imode"] = icinga_mode;
  doc["ibase"] = icinga_base;
  doc["iurl_s"] = preferences.getString("iurl_s", icinga_mode == 1 ? icinga_url_svc : String(""));
  doc["iurl_h"] = preferences.getString("iurl_h", icinga_mode == 1 ? icinga_url_host : String(""));
  doc["iurl_c"] = icinga_url_custom;
  doc["sfx_s"] = SIMPLE_SVC_PATH;      // lets the page fill More options from the base URL
  doc["sfx_h"] = SIMPLE_HOST_PATH;
  doc["iauth"] = icinga_auth;
  doc["iuser"] = icinga_user;
  doc["has_ipass"] = icinga_pass.length() > 0;
  doc["wu"] = web_user;
  doc["has_webpass"] = web_pass.length() > 0;
  doc["fing"] = tls_fingerprint;
  doc["lang"] = system_lang;
  doc["poll"] = poll_interval_ms / 1000;
  doc["rchk"] = recheck_interval_ms / 1000;
  doc["thr"] = confirm_threshold;
  doc["init"] = init_alarm_duration_ms / 1000;
  doc["rint"] = reminder_interval_ms / 60000;
  doc["rdur"] = reminder_duration_ms / 1000;
  doc["ethdis"] = eth_disabled;
  doc["bh_en"] = bh_enabled;
  JsonArray blocks = doc.createNestedArray("blocks");
  for (int i = 0; i < BH_BLOCKS; i++) {
    JsonObject b = blocks.createNestedObject();
    b["days"] = bh_days[i]; b["s"] = bh_s[i]; b["e"] = bh_e[i];
  }
  doc["tzn"] = tz_name;
  doc["ntp"] = ntp_server;
  doc["wst"] = wifi_static; doc["wip"] = wifi_ip; doc["wmask"] = wifi_mask; doc["wgw"] = wifi_gw; doc["wdns"] = wifi_dns;
  doc["est"] = eth_static;  doc["eip"] = eth_ip;  doc["emask"] = eth_mask;  doc["egw"] = eth_gw;  doc["edns"] = eth_dns;
  JsonArray tzl = doc.createNestedArray("tz_list");
  for (int i = 0; i < TZ_COUNT; i++) tzl.add(TZ_TABLE[i].name);
  String out;
  serializeJson(doc, out);
  return out;
}

void handleApiStatus() {
  if (!requireAuth()) return;
  server.send(200, "application/json", statusJson());
}

void handleApiConfig() {
  if (!requireAuth()) return;
  server.send(200, "application/json", configJson());
}


// --- USB serial console (emergency configuration over the cable) -------------
// Line commands at 115200. Changes are staged until "save". "ui on" splits the
// terminal: commands on top, a fixed window with the last log lines at the bottom.

bool logAllowed() {
  return console_log && (console_last_input == 0 || millis() - console_last_input > 120000UL);
}

void drawLogBox() {
  int top = term_rows - LOG_N - 1;             // separator row; log rows below it
  String o = "\x1b" "7";                         // save cursor
  o += "\x1b[" + String(top) + ";1H\x1b[2K-------- log (newest at the bottom) --------";
  for (int i = 0; i < LOG_N; i++) {
    o += "\x1b[" + String(top + 1 + i) + ";1H\x1b[2K";
    if (i >= LOG_N - log_n) o += log_ring[(log_head - (LOG_N - 1 - i) + LOG_N) % LOG_N];
  }
  o += "\x1b" "8";                               // restore cursor
  Serial.print(o);
}

void logLine(const String& s) {
  String l = s.length() > 110 ? s.substring(0, 110) : s;
  log_head = (log_head + 1) % LOG_N;
  log_ring[log_head] = l;
  if (log_n < LOG_N) log_n++;
  if (console_ui) { if (console_log) drawLogBox(); }
  else if (logAllowed()) Serial.println(s);
}

String consoleShow();

void uiEnter() {
  int region = term_rows - LOG_N - 2;          // last row of the scrolling command area
  Serial.print("\x1b[2J\x1b[1;" + String(region) + "r\x1b[1;1H");
  Serial.print(consoleShow());
  drawLogBox();
  Serial.print("\x1b[" + String(region) + ";1H> ");
#ifndef LINUX_SIM
  Serial.setDebugOutput(false);                 // core [E] messages would break the layout
#endif
}

void uiExit() {
  Serial.print("\x1b[r\x1b[2J\x1b[1;1H");
#ifndef LINUX_SIM
  Serial.setDebugOutput(true);
#endif
}

void stage(const String& key, const String& val, bool isInt) {
  for (int i = 0; i < pend_n; i++) if (pend[i].key == key) { pend[i].val = val; pend[i].isInt = isInt; return; }
  if (pend_n < PEND_N) { pend[pend_n].key = key; pend[pend_n].val = val; pend[pend_n].isInt = isInt; pend_n++; }
}

// Staged value of a key, or the given current value.
String eff(const char* key, const String& cur) {
  for (int i = 0; i < pend_n; i++) if (pend[i].key == key) return pend[i].val;
  return cur;
}

void consoleCommit() {
  for (int i = 0; i < pend_n; i++) {
    if (pend[i].isInt) preferences.putInt(pend[i].key.c_str(), pend[i].val.toInt());
    else               preferences.putString(pend[i].key.c_str(), pend[i].val);
  }
  pend_n = 0;
}

static String b01(bool b) { return b ? "1" : "0"; }
static String setOrEmpty(const char* key, const String& cur) { return eff(key, cur).length() ? "set" : "empty"; }
static String ipLine(const char* st, bool cur_st, const char* ip, const String& cip, const char* m, const String& cm,
                     const char* gw, const String& cgw, const char* dns, const String& cdns) {
  if (eff(st, b01(cur_st)) != "1") return "dhcp";
  String d = eff(dns, cdns);
  return "static " + eff(ip, cip) + " / " + eff(m, cm) + " gw " + eff(gw, cgw) + " dns " + (d.length() ? d : String("(gateway)"));
}

String consoleShow() {
  String o = "--- settings" + String(pend_n ? " (* = unsaved changes, type save)" : "") + " ---\r\n";
  o += "WiFi      ssid=\"" + eff("ssid", wifi_ssid) + "\" pass=" + setOrEmpty("wpass", wifi_pass) +
       " ip=" + ipLine("wst", wifi_static, "wip", wifi_ip, "wmask", wifi_mask, "wgw", wifi_gw, "wdns", wifi_dns) + "\r\n";
  o += "Ethernet  " + String(eff("ethdis", b01(eth_disabled)) == "1" ? "off" : "on (auto)") +
       " ip=" + ipLine("est", eth_static, "eip", eth_ip, "emask", eth_mask, "egw", eth_gw, "edns", eth_dns) + "\r\n";
  String mode = eff("imode", String(icinga_mode));
  o += "Icinga    " + (mode == "1" ? String("more options (own URLs)") : "url=" + eff("ibase", icinga_base)) +
       " login=" + (eff("iauth", b01(icinga_auth)) == "1" ? "on" : "off") +
       " user=" + eff("iuser", icinga_user) + " pass=" + setOrEmpty("ipass", icinga_pass) + "\r\n";
  o += "Panel     user=" + eff("wu", web_user) + " pass=" + setOrEmpty("wp", web_pass) + "\r\n";
  String n = eff("ntp", ntp_server);
  o += "NTP       " + (n.length() ? n : String("off (time from Icinga)")) + "\r\n";
  if (pend_n) {
    o += "Unsaved:";
    for (int i = 0; i < pend_n; i++) o += " " + pend[i].key + "*";
    o += "\r\n";
  }
  return o;
}

String consoleStatus() {
  String ph; long left;
  alarmPhase(ph, left);
  String o = "State     " + String(manual_override_active ? "manual test" : !icinga_reachable ? "Icinga unreachable" :
             is_alarm_active ? "ALARM" : alarm_confirm_count > 0 ? "confirming" : "ok");
  if (is_alarm_active) o += " (" + last_icinga_object_name + ")";
  if (ph.length()) o += ", " + ph + (left >= 0 ? " " + String(left) + " s" : String(""));
  o += "\r\nLink      " + String(eth_active ? "ethernet" : (WiFi.status() == WL_CONNECTED ? "wifi" : "none / setup AP")) +
       "  IP " + localIPStr() + "\r\n";
  o += "Icinga    " + last_connection_status + "\r\n";
  o += "Time      " + localTimeStr() + " " + tz_name + " (" + (time_src == 2 ? "NTP " + ntp_server : time_src == 1 ? String("Icinga") : String("unknown")) + ")\r\n";
  o += "Uptime    " + getUptimeStr() + ", v" FW_VERSION "\r\n";
  return o;
}

static String nextWord(String& rest) {
  rest.trim();
  int sp = rest.indexOf(' ');
  String w = sp < 0 ? rest : rest.substring(0, sp);
  rest = sp < 0 ? String("") : rest.substring(sp + 1);
  rest.trim();
  return w;
}

static const char* CONSOLE_HELP =
  "Commands (changes wait for 'save'):\r\n"
  "  status | show | help\r\n"
  "  wifi ssid <name>   wifi pass <pw>   wifi off\r\n"
  "  wifi dhcp          wifi static <ip> <mask> <gw> [dns]\r\n"
  "  eth on|off         eth dhcp         eth static <ip> <mask> <gw> [dns]\r\n"
  "  admin user <u>     admin pass <p>             (panel login)\r\n"
  "  icinga url <http://server:port>   icinga user <u>   icinga pass <p>   icinga login on|off\r\n"
  "  ntp <host>|off     e.g. ntp.metas.ch, ch.pool.ntp.org, pool.ntp.org\r\n"
  "  ui on|off          split screen with a log window at the bottom\r\n"
  "  log on|off         save | discard | reboot | factory-reset yes\r\n";

// Static IP command: "<ip> <mask> <gw> [dns]" for prefix "w" (WiFi) or "e" (Ethernet).
static String stageStatic(const String& pfx, String rest) {
  String ip = nextWord(rest), mask = nextWord(rest), gw = nextWord(rest), dns = nextWord(rest);
  if (gw.length() == 0) return "Usage: " + String(pfx == "w" ? "wifi" : "eth") + " static <ip> <mask> <gw> [dns]\r\n";
  if (!validStatic(ip, mask, gw, dns)) return "Invalid address.\r\n";
  stage(pfx + "st", "1", true); stage(pfx + "ip", ip, false); stage(pfx + "mask", mask, false);
  stage(pfx + "gw", gw, false); stage(pfx + "dns", dns, false);
  return "OK (unsaved)\r\n";
}

String consoleLine(String line) {
  String rest = line;
  String cmd = nextWord(rest);
  String sub = (cmd == "wifi" || cmd == "eth" || cmd == "admin" || cmd == "icinga" || cmd == "log" || cmd == "ui")
               ? nextWord(rest) : String("");
  const String OK = "OK (unsaved)\r\n";
  if (cmd == "" ) return "";
  if (cmd == "help" || cmd == "?") return CONSOLE_HELP;
  if (cmd == "show") return consoleShow();
  if (cmd == "status") return consoleStatus();
  if (cmd == "wifi") {
    if (sub == "ssid" && rest.length()) { stage("ssid", rest, false); return OK; }
    if (sub == "pass" && rest.length()) { stage("wpass", rest, false); return OK; }
    if (sub == "off")  { stage("ssid", "", false); stage("wpass", "", false); return "OK (unsaved). The setup AP still comes up when there is no link.\r\n"; }
    if (sub == "dhcp") { stage("wst", "0", true); return OK; }
    if (sub == "static") return stageStatic("w", rest);
  }
  if (cmd == "eth") {
    if (sub == "on" || sub == "off") { stage("ethdis", sub == "off" ? "1" : "0", true); return OK; }
    if (sub == "dhcp") { stage("est", "0", true); return OK; }
    if (sub == "static") return stageStatic("e", rest);
  }
  if (cmd == "admin") {
    if (sub == "user" && rest.length()) { stage("wu", rest, false); return OK; }
    if (sub == "pass" && rest.length()) { stage("wp", rest, false); return OK; }
  }
  if (cmd == "icinga") {
    if (sub == "url" && rest.length()) {
      stage("imode", "0", true); stage("ibase", rest, false);
      stage("iurl_s", simpleUrlSvc(rest), false); stage("iurl_h", simpleUrlHost(rest), false);
      return OK;
    }
    if (sub == "user" && rest.length()) { stage("iuser", rest, false); return OK; }
    if (sub == "pass" && rest.length()) { stage("ipass", rest, false); return OK; }
    if (sub == "login" && (rest == "on" || rest == "off")) { stage("iauth", rest == "on" ? "1" : "0", true); return OK; }
  }
  if (cmd == "ntp" && rest.length()) {
    if (rest == "off") { stage("ntp", "", false); return OK; }
    if (!validHost(rest)) return "Invalid host name.\r\n";
    stage("ntp", rest, false); return OK;
  }
  if (cmd == "log" && (sub == "on" || sub == "off")) { console_log = (sub == "on"); return "Log " + sub + "\r\n"; }
  if (cmd == "ui" && (sub == "on" || sub == "off")) {
    if (sub == "on") { console_ui = true; Serial.print("\x1b[999;999H\x1b[6n"); uiEnter(); }   // asks the terminal for its size
    else if (console_ui) { console_ui = false; uiExit(); }
    return "";
  }
  if (cmd == "discard") { pend_n = 0; return "Unsaved changes dropped.\r\n"; }
  if (cmd == "save") {
    if (!pend_n) return "Nothing to save.\r\n";
    consoleCommit(); console_restart = true; return "Saved. Restarting...\r\n";
  }
  if (cmd == "reboot") { console_restart = true; return "Restarting...\r\n"; }
  if (cmd == "factory-reset") {
    if (rest != "yes") return "This erases ALL settings. Type: factory-reset yes\r\n";
    preferences.clear(); console_restart = true; return "Erased. Restarting...\r\n";
  }
  return "Unknown command. Type help\r\n";
}

static void consolePrompt() { Serial.print("> "); }

void pollConsole() {
  static String buf, esc;
  static bool in_esc = false;
  while (Serial.available() > 0) {
    int c = Serial.read();
    if (c < 0) break;
    console_last_input = millis() ? millis() : 1;   // 0 means "no input yet"
    if (in_esc) {                                // escape sequence: arrow keys, terminal size reply
      esc += (char)c;
      if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '~' || esc.length() > 16) {
        if (c == 'R' && esc.startsWith("[")) {   // "\e[rows;colsR"
          int rows = esc.substring(1, esc.indexOf(';') > 0 ? esc.indexOf(';') : 1).toInt();
          if (rows >= 12 && rows <= 200 && rows != term_rows) { term_rows = rows; if (console_ui) uiEnter(); }
        }
        in_esc = false; esc = "";
      }
      continue;
    }
    if (c == 27) { in_esc = true; esc = ""; continue; }
    if (c == '\r' || c == '\n') {
      if (buf.length() == 0) continue;
      Serial.print("\r\n");
      String out = consoleLine(buf);
      buf = "";
      Serial.print(out);
      consolePrompt();
      if (console_restart) { delay(500); ESP.restart(); }
      continue;
    }
    if (c == 8 || c == 127) {
      if (buf.length()) { buf = buf.substring(0, buf.length() - 1); Serial.print("\b \b"); }
      continue;
    }
    if (c < 32 || buf.length() > 200) continue;
    bool mask = buf.indexOf("pass ") >= 0;        // never echo passwords
    buf += (char)c;
    Serial.print(mask ? '*' : (char)c);
  }
}

// The whole panel: static HTML/CSS/JS, no external resources (works offline in
// AP mode). Every dynamic value comes from /api/status and /api/config.
static const char PANEL_HTML[] = R"PANEL(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta name="apple-mobile-web-app-capable" content="yes">
<meta name="theme-color" content="#0f172a">
<title>icinga-lighthouse</title>
<style>
:root{--bg:#0f172a;--card:#1e293b;--line:rgba(255,255,255,.08);--text:#f8fafc;--muted:#94a3b8;--accent:#38bdf8;--ok:#22c55e;--warn:#f59e0b;--err:#ef4444;--r:14px}
*{box-sizing:border-box;font-family:system-ui,-apple-system,"Segoe UI",sans-serif}
body{margin:0;background:var(--bg);color:var(--text);padding:1rem 1rem 6rem}
.wrap{max-width:1100px;margin:0 auto}
header{display:flex;justify-content:space-between;align-items:center;gap:1rem;padding-bottom:.75rem;margin-bottom:1rem;border-bottom:1px solid var(--line)}
header b{font-size:1.1rem;letter-spacing:.02em}
.pill{display:flex;align-items:center;gap:.45rem;font-size:.85rem;color:var(--muted)}
.dot{width:9px;height:9px;border-radius:50%;background:var(--muted)}
nav{display:flex;gap:.5rem;margin-bottom:1rem}
nav button{flex:0 0 auto;min-height:44px;padding:0 1.1rem;border-radius:10px;border:1px solid var(--line);background:transparent;color:var(--muted);font-size:.95rem;cursor:pointer;display:flex;align-items:center;gap:.4rem}
nav button.on{background:var(--card);color:var(--text);border-color:rgba(56,189,248,.5)}
nav svg{width:18px;height:18px}
@media(max-width:600px){nav{position:fixed;left:0;right:0;bottom:0;margin:0;padding:.5rem;background:#0b1222;border-top:1px solid var(--line);z-index:5}nav button{flex:1;justify-content:center;flex-direction:column;gap:2px;font-size:.75rem;min-height:52px}}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(290px,1fr));gap:1rem;align-items:start}
.card{background:var(--card);border:1px solid var(--line);border-radius:var(--r);padding:1.15rem}
.ct{display:flex;align-items:center;gap:.45rem;font-size:.85rem;color:var(--muted);margin-bottom:.75rem;text-transform:uppercase;letter-spacing:.05em}
.ct svg{width:16px;height:16px}
.big{font-size:1.9rem;font-weight:700;line-height:1.15;word-break:break-word}
.sub{font-size:.85rem;color:var(--muted);margin-top:.6rem;word-break:break-word}
.hero{border-left:6px solid var(--muted)}
.s-ok{border-left-color:var(--ok)}.s-ok .big{color:var(--ok)}
.s-warn{border-left-color:var(--warn)}.s-warn .big{color:var(--warn)}
.s-err{border-left-color:var(--err)}.s-err .big{color:var(--err)}
.bar{height:8px;border-radius:4px;background:rgba(255,255,255,.08);margin-top:.75rem;overflow:hidden}
.bar i{display:block;height:100%;width:0;background:var(--warn);transition:width .3s}
dl{display:grid;grid-template-columns:auto 1fr;gap:.45rem 1rem;margin:0;font-size:.92rem}
dt{color:var(--muted)}dd{margin:0;word-break:break-word}
label{display:block;font-size:.85rem;color:var(--muted);margin:.8rem 0 .3rem}
input,select{width:100%;min-height:46px;padding:0 .8rem;border-radius:10px;border:1px solid rgba(255,255,255,.14);background:#0f172a;color:var(--text);font-size:1rem}
input:focus,select:focus{outline:2px solid var(--accent);outline-offset:1px}
.hint{font-size:.78rem;color:var(--muted);margin-top:.35rem;line-height:1.35}
.row{display:flex;gap:.75rem}.row>*{flex:1}
.chk{display:flex;align-items:center;gap:.6rem;min-height:46px;margin:.6rem 0 0;color:var(--text);font-size:.95rem;cursor:pointer}
.chk input{width:22px;min-height:22px;height:22px;accent-color:var(--accent)}
.seg{display:flex;background:#0f172a;border:1px solid rgba(255,255,255,.14);border-radius:10px;padding:3px;gap:3px}
.seg label{flex:1;margin:0;text-align:center;min-height:40px;line-height:40px;border-radius:8px;cursor:pointer;color:var(--muted);font-size:.92rem}
.seg input{display:none}
.seg input:checked+span{color:var(--text)}
.seg label:has(input:checked){background:var(--card);box-shadow:0 0 0 1px rgba(56,189,248,.5)}
.days{display:flex;flex-wrap:wrap;gap:.4rem;margin-top:.4rem}
.days label{margin:0}
.days input{display:none}
.days span{display:inline-block;min-width:46px;min-height:40px;line-height:40px;text-align:center;border-radius:9px;border:1px solid rgba(255,255,255,.14);color:var(--muted);font-size:.85rem;cursor:pointer}
.days input:checked+span{background:rgba(56,189,248,.18);border-color:var(--accent);color:var(--text)}
.blk{border-top:1px solid var(--line);margin-top:1rem;padding-top:.6rem}
.btn{min-height:48px;width:100%;border:0;border-radius:10px;background:var(--accent);color:#0f172a;font-weight:600;font-size:1rem;cursor:pointer;margin-top:.8rem}
.btn.red{background:var(--err);color:#fff}
.btn.ghost{background:transparent;border:1px solid rgba(255,255,255,.2);color:var(--text)}
.save{position:sticky;bottom:.75rem;margin-top:1rem;display:flex;gap:.75rem;align-items:center;background:rgba(15,23,42,.92);padding:.6rem;border-radius:12px;border:1px solid var(--line)}
.save .btn{margin:0}
@media(max-width:600px){.save{bottom:5.2rem}}
#msg{font-size:.85rem;color:var(--muted)}
.hide{display:none!important}
.tab{display:none}.tab.on{display:block}
.wide{grid-column:1/-1}.er{border-top:1px solid var(--line);padding:.65rem 0}.er:first-of-type{border-top:0}.er b{font-size:.92rem;color:var(--warn)}.er code{display:block;font-family:ui-monospace,Menlo,monospace;font-size:.78rem;color:var(--muted);white-space:pre-wrap;word-break:break-all;margin-top:.3rem}
.overlay{position:fixed;inset:0;background:rgba(15,23,42,.92);display:flex;align-items:center;justify-content:center;z-index:9;font-size:1.2rem;text-align:center;padding:2rem}
a{color:var(--accent)}
</style>
</head>
<body>
<div class="wrap">
<header><b>icinga-lighthouse</b><div class="pill"><span class="dot" id="hdot"></span><span id="hstate">…</span></div></header>

<nav>
<button type="button" data-t="dash" class="on"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><rect x="3" y="3" width="7" height="9" rx="1"/><rect x="14" y="3" width="7" height="5" rx="1"/><rect x="14" y="12" width="7" height="9" rx="1"/><rect x="3" y="16" width="7" height="5" rx="1"/></svg><span data-i="t_dash">Dashboard</span></button>
<button type="button" data-t="set"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M4 21v-7M4 10V3M12 21v-9M12 8V3M20 21v-5M20 12V3M1 14h6M9 8h6M17 16h6"/></svg><span data-i="t_set">Settings</span></button>
<button type="button" data-t="sys"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><rect x="4" y="4" width="16" height="16" rx="2"/><path d="M9 9h6v6H9zM9 1v3M15 1v3M9 20v3M15 20v3M20 9h3M20 14h3M1 9h3M1 14h3"/></svg><span data-i="t_sys">System</span></button>
</nav>

<section class="tab on" id="tab-dash">
<div class="grid">
<div class="card hero" id="hero">
<div class="ct"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M18 8A6 6 0 0 0 6 8c0 7-3 9-3 9h18s-3-2-3-9M13.7 21a2 2 0 0 1-3.4 0"/></svg><span data-i="c_status">Status</span></div>
<div class="big" id="st">…</div>
<div class="sub" id="obj"></div>
<div class="bar hide" id="cbar"><i id="cfill"></i></div>
<div class="sub hide" id="cerr"></div>
<div class="sub" id="phase"></div>
</div>
<div class="card">
<div class="ct"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M5 12.6a10 10 0 0 1 14 0M8.5 16a5 5 0 0 1 7 0M2 8.8a15 15 0 0 1 20 0"/><circle cx="12" cy="20" r="1"/></svg><span data-i="c_link">Connection</span></div>
<div class="big" id="lk">…</div>
<div class="sub"><span>IP</span> <span id="ip"></span></div>
<div class="sub" id="info"></div>
</div>
<div class="card">
<div class="ct"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><circle cx="12" cy="12" r="9"/><path d="M12 7v5l3 3"/></svg><span data-i="c_time">Device time</span></div>
<div class="big" id="tm">--</div>
<div class="sub" id="tzs"></div>
<div class="sub" id="nck"></div>
<div class="sub" id="tsrc"></div>
</div>
<div class="card">
<div class="ct"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M12 2v10M18.4 6.6a9 9 0 1 1-12.8 0"/></svg><span data-i="c_test">Siren test</span></div>
<div class="sub" id="rel"></div>
<button type="button" class="btn" id="tg" data-i="b_toggle">Toggle siren</button>
<button type="button" class="btn red hide" id="te" data-i="b_end">End test</button>
<div class="hint" data-i="h_test">Pauses automation for 60 s.</div>
</div>
<div class="card wide hide" id="errc">
<div class="ct"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M10.3 3.9 1.8 18a2 2 0 0 0 1.7 3h17a2 2 0 0 0 1.7-3L13.7 3.9a2 2 0 0 0-3.4 0zM12 9v4M12 17h.01"/></svg><span data-i="c_err">Icinga errors</span></div>
<div id="errl"></div>
</div>
</div>
</section>

<form id="f" autocomplete="off">
<div class="card hide" id="cfgerr" style="border-color:var(--warn);margin-bottom:1rem"></div>
<section class="tab" id="tab-set">
<div class="grid">
<div class="card">
<div class="ct" data-i="c_icinga">Icinga</div>
<div class="seg">
<label><input type="radio" name="imode" value="0"><span data-i="m_simple">Simple</span></label>
<label><input type="radio" name="imode" value="1"><span data-i="m_adv">More options</span></label>
</div>
<div id="simple">
<label data-i="l_base">Server address</label>
<input type="text" name="ibase" placeholder="http://192.168.1.100:8080" inputmode="url">
<div class="hint" data-i="h_base">Icinga Web address. Critical services and down hosts are checked automatically.</div>
</div>
<div id="adv">
<label data-i="l_svc">Services URL (critical)</label><input type="text" name="iurl_s" inputmode="url">
<label data-i="l_host">Hosts URL (down)</label><input type="text" name="iurl_h" inputmode="url">
<label data-i="l_cust">Custom URL (optional)</label><input type="text" name="iurl_c" inputmode="url">
<div class="hint" data-i="h_cust">Icinga DB Web list (JSON). Any result triggers the siren. An error here is only a warning.</div>
</div>
<label class="chk"><input type="checkbox" name="iauth" value="1" id="iauth"><span data-i="l_auth">Requires login</span></label>
<div class="hint" data-i="h_auth">Untick for kiosk / anonymous access to Icinga Web.</div>
<div id="cred">
<label data-i="l_user">User</label><input type="text" name="iuser">
<label data-i="l_pass">Password</label><input type="password" name="ipass">
</div>
</div>

<div class="card">
<div class="ct" data-i="c_wifi">WiFi</div>
<label>SSID</label><input type="text" name="ssid">
<label data-i="l_pass">Password</label><input type="password" name="wpass">
<label data-i="l_ipm">IP address</label>
<select name="wst"><option value="0">DHCP</option><option value="1" data-i="o_static">Static</option></select>
<div id="wsf"><div class="row"><div><label>IP</label><input name="wip" inputmode="decimal" placeholder="10.10.100.50"></div><div><label data-i="l_mask">Mask</label><input name="wmask" inputmode="decimal" placeholder="255.255.255.0"></div></div>
<div class="row"><div><label data-i="l_gw">Gateway</label><input name="wgw" inputmode="decimal"></div><div><label>DNS</label><input name="wdns" inputmode="decimal"></div></div>
<div class="hint" data-i="h_dns">Empty DNS = gateway.</div></div>
</div>

<div class="card">
<div class="ct" data-i="l_eth">Ethernet (W5500)</div>
<select name="ethdis"><option value="0" data-i="o_eauto">Auto (use if detected)</option><option value="1" data-i="o_eoff">Disabled (force WiFi)</option></select>
<label data-i="l_ipm">IP address</label>
<select name="est"><option value="0">DHCP</option><option value="1" data-i="o_static">Static</option></select>
<div id="esf"><div class="row"><div><label>IP</label><input name="eip" inputmode="decimal" placeholder="10.0.0.50"></div><div><label data-i="l_mask">Mask</label><input name="emask" inputmode="decimal" placeholder="255.255.255.0"></div></div>
<div class="row"><div><label data-i="l_gw">Gateway</label><input name="egw" inputmode="decimal"></div><div><label>DNS</label><input name="edns" inputmode="decimal"></div></div>
<div class="hint" data-i="h_dns">Empty DNS = gateway.</div></div>
</div>

<div class="card">
<div class="ct" data-i="c_timing">Alarm timing</div>
<div class="row"><div><label data-i="l_poll">Poll (s)</label><input type="number" name="poll" min="1"></div><div><label data-i="l_rchk">Recheck (s)</label><input type="number" name="rchk" min="1"></div></div>
<label data-i="l_thr">Confirm threshold (polls in a row)</label><input type="number" name="thr" min="1">
<div class="row"><div><label data-i="l_init">Alarm (s)</label><input type="number" name="init" min="1"></div><div><label data-i="l_rdur">Reminder (s)</label><input type="number" name="rdur" min="1"></div></div>
<label data-i="l_rint">Reminder every (min)</label><input type="number" name="rint" min="1">
</div>

<div class="card">
<div class="ct" data-i="c_sched">Business hours</div>
<label data-i="l_tz">Time zone</label><select name="tzn" id="tzn"></select>
<label data-i="l_ntp">Time server (NTP)</label>
<select name="ntps"><option value="ntp.metas.ch" data-i="o_metas">METAS (Switzerland)</option><option value="ch.pool.ntp.org" data-i="o_poolch">Pool: Switzerland</option><option value="europe.pool.ntp.org" data-i="o_pooleu">Pool: Europe</option><option value="pool.ntp.org" data-i="o_pool">Pool: global</option><option value="custom" data-i="o_custom">Custom…</option><option value="" data-i="o_ntpoff">Off (time from Icinga only)</option></select>
<div id="ntpcw"><label data-i="l_ntpc">NTP server (name or IP)</label><input name="ntpc" placeholder="time.example.lan"></div>
<label class="chk"><input type="checkbox" name="bh_en" value="1" id="bh"><span data-i="l_bh">Siren only within schedule</span></label>
<div class="hint" data-i="h_bh">Alerts are always shown; outside these hours only the siren is silent.</div>
<div id="blocks"></div>
</div>
</div>
</section>

<section class="tab" id="tab-sys">
<div class="grid">
<div class="card">
<div class="ct" data-i="c_dev">Device</div>
<dl>
<dt data-i="d_ver">Firmware</dt><dd id="ver"></dd>
<dt data-i="d_up">Uptime</dt><dd id="up"></dd>
<dt>IP</dt><dd id="ip2"></dd>
<dt>RSSI</dt><dd id="rssi"></dd>
<dt data-i="d_heap">Free heap</dt><dd id="heap"></dd>
<dt>Ethernet</dt><dd id="eth"></dd>
</dl>
<div class="sub"><a href="https://github.com/dzaczek/icinga-lighthouse" target="_blank" rel="noopener">github.com/dzaczek/icinga-lighthouse</a></div>
</div>
<div class="card">
<div class="ct" data-i="c_admin">Panel login</div>
<label data-i="l_user">User</label><input type="text" name="wu">
<label data-i="l_pass">Password</label><input type="password" name="wp">
<div class="hint" data-i="h_admin">To change the login, fill in both fields.</div>
<label data-i="l_fing">TLS fingerprint (SHA1, reserved)</label><input type="text" name="fing" placeholder="AA:BB:CC…">
</div>
<div class="card">
<div class="ct" data-i="c_lang">Language</div>
<select name="lang" id="lang"><option value="en">English</option><option value="pl">Polski</option></select>
</div>
</div>
</section>

<div class="save hide" id="savebar"><span id="msg"></span><button type="submit" class="btn" data-i="b_save" style="max-width:320px;margin-left:auto">Save &amp; restart</button></div>
</form>
</div>
<div class="overlay hide" id="ov"></div>

<script>
const T={en:{t_dash:"Dashboard",t_set:"Settings",t_sys:"System",c_status:"Status",c_link:"Connection",c_time:"Device time",c_test:"Siren test",b_toggle:"Toggle siren",b_end:"End test",h_test:"Pauses automation for 60 s.",c_icinga:"Icinga",m_simple:"Simple",m_adv:"More options",l_base:"Server address",h_base:"Icinga Web address. Critical services and down hosts are checked automatically.",l_svc:"Services URL (critical)",l_host:"Hosts URL (down)",l_cust:"Custom URL (optional)",h_cust:"Icinga DB Web list (JSON). Any result triggers the siren. An error here is only a warning.",l_auth:"Requires login",h_auth:"Untick for kiosk / anonymous access to Icinga Web.",l_user:"User",l_pass:"Password",c_wifi:"WiFi",l_eth:"Ethernet (W5500)",o_eauto:"Auto (use if detected)",o_eoff:"Disabled (force WiFi)",c_timing:"Alarm timing",l_poll:"Poll (s)",l_rchk:"Recheck (s)",l_thr:"Confirm threshold (polls in a row)",l_init:"Alarm (s)",l_rdur:"Reminder (s)",l_rint:"Reminder every (min)",c_sched:"Business hours",l_tz:"Time zone",l_bh:"Siren only within schedule",h_bh:"Alerts are always shown; outside these hours only the siren is silent.",c_dev:"Device",d_ver:"Firmware",d_up:"Uptime",d_heap:"Free heap",c_admin:"Panel login",h_admin:"To change the login, fill in both fields.",l_fing:"TLS fingerprint (SHA1, reserved)",c_lang:"Language",b_save:"Save & restart",
s_ok:"System OK",s_confirming:"Confirming",s_alarm:"CRITICAL ALARM",s_alarm_muted:"Alarm (siren muted)",s_unreachable:"Icinga unreachable",s_manual:"Manual test",k_ethernet:"Ethernet",k_wifi:"WiFi",k_ap:"Setup AP",unch:"(unchanged)",blk:"Block",from:"From",to:"To",days:["Mon","Tue","Wed","Thu","Fri","Sat","Sun"],relon:"Siren relay: ON",reloff:"Siren relay: off",nck:"Next Icinga check: ",sched:"Siren: ",s247:"24/7",sschd:"scheduled",cerr:"Custom URL error: ",saving:"Saving…",restarting:"Restarting… waiting for the device",expired:"Session expired — reload the page",shield:"shield",noshield:"no shield",up:"link up",down:"link down",err:"Error: ",c_err:"Icinga errors (latest first)",s_nocontact:"No contact with device",cfgfail:"Could not load settings — retrying…",o_static:"Static",l_ipm:"IP address",l_mask:"Mask",l_gw:"Gateway",h_dns:"Empty DNS = gateway.",l_ntp:"Time server (NTP)",o_metas:"METAS (Switzerland)",o_poolch:"Pool: Switzerland",o_pooleu:"Pool: Europe",o_pool:"Pool: global",o_custom:"Custom…",o_ntpoff:"Off (time from Icinga only)",l_ntpc:"NTP server (name or IP)",ph_siren:"Siren sounding: ",ph_pause:"Pause — next reminder at ",ph_in:"in ",ph_muted:"Muted outside business hours — siren from ",ph_muted0:"Muted outside business hours",ph_next:"Next check in ",src_ntp:"Time: NTP ",src_icinga:"Time from Icinga (Date header)",src_none:"Time not known yet",synced:", synced ",ago:" ago",now:"just now"},
pl:{t_dash:"Pulpit",t_set:"Ustawienia",t_sys:"System",c_status:"Stan",c_link:"Połączenie",c_time:"Czas urządzenia",c_test:"Test syreny",b_toggle:"Przełącz syrenę",b_end:"Zakończ test",h_test:"Wstrzymuje automatykę na 60 s.",c_icinga:"Icinga",m_simple:"Prosty",m_adv:"Więcej opcji",l_base:"Adres serwera",h_base:"Adres Icinga Web. Krytyczne usługi i niedostępne hosty są sprawdzane automatycznie.",l_svc:"URL usług (critical)",l_host:"URL hostów (down)",l_cust:"Własny URL (opcjonalny)",h_cust:"Lista z Icinga DB Web (JSON). Każdy wynik włącza syrenę. Błąd tutaj to tylko ostrzeżenie.",l_auth:"Wymaga logowania",h_auth:"Odznacz dla dostępu kioskowego / anonimowego do Icinga Web.",l_user:"Użytkownik",l_pass:"Hasło",c_wifi:"WiFi",l_eth:"Ethernet (W5500)",o_eauto:"Auto (użyj, jeśli wykryty)",o_eoff:"Wyłączony (wymuś WiFi)",c_timing:"Czasy alarmu",l_poll:"Sprawdzanie (s)",l_rchk:"Szybki recheck (s)",l_thr:"Próg potwierdzeń (z rzędu)",l_init:"Alarm (s)",l_rdur:"Przypomnienie (s)",l_rint:"Przypomnienie co (min)",c_sched:"Godziny pracy",l_tz:"Strefa czasowa",l_bh:"Syrena tylko w harmonogramie",h_bh:"Alerty są zawsze widoczne; poza tymi godzinami milczy tylko syrena.",c_dev:"Urządzenie",d_ver:"Firmware",d_up:"Czas pracy",d_heap:"Wolna pamięć",c_admin:"Logowanie do panelu",h_admin:"Aby zmienić login, wypełnij oba pola.",l_fing:"Odcisk TLS (SHA1, zarezerwowane)",c_lang:"Język",b_save:"Zapisz i uruchom ponownie",
s_ok:"System OK",s_confirming:"Potwierdzanie",s_alarm:"ALARM KRYTYCZNY",s_alarm_muted:"Alarm (syrena wyciszona)",s_unreachable:"Icinga niedostępna",s_manual:"Test ręczny",k_ethernet:"Ethernet",k_wifi:"WiFi",k_ap:"AP konfiguracyjny",unch:"(bez zmian)",blk:"Blok",from:"Od",to:"Do",days:["Pn","Wt","Śr","Cz","Pt","So","Nd"],relon:"Przekaźnik syreny: WŁ",reloff:"Przekaźnik syreny: wył",nck:"Następne sprawdzenie Icingi: ",sched:"Syrena: ",s247:"24/7",sschd:"wg harmonogramu",cerr:"Błąd własnego URL: ",saving:"Zapisywanie…",restarting:"Restart… czekam na urządzenie",expired:"Sesja wygasła — odśwież stronę",shield:"moduł",noshield:"brak modułu",up:"link aktywny",down:"brak linku",err:"Błąd: ",c_err:"Błędy Icingi (najnowsze na górze)",s_nocontact:"Brak kontaktu z urządzeniem",cfgfail:"Nie udało się wczytać ustawień — ponawiam…",o_static:"Statyczny",l_ipm:"Adres IP",l_mask:"Maska",l_gw:"Brama",h_dns:"Puste DNS = brama.",l_ntp:"Serwer czasu (NTP)",o_metas:"METAS (Szwajcaria)",o_poolch:"Pula: Szwajcaria",o_pooleu:"Pula: Europa",o_pool:"Pula: globalna",o_custom:"Własny…",o_ntpoff:"Wyłączony (czas tylko z Icingi)",l_ntpc:"Serwer NTP (nazwa lub IP)",ph_siren:"Syrena wyje: jeszcze ",ph_pause:"Przerwa — kolejne przypomnienie o ",ph_in:"za ",ph_muted:"Wyciszone poza godzinami pracy — syrena od ",ph_muted0:"Wyciszone poza godzinami pracy",ph_next:"Następne sprawdzenie za ",src_ntp:"Czas: NTP ",src_icinga:"Czas z Icingi (nagłówek Date)",src_none:"Czas jeszcze nieznany",synced:", synchronizacja ",ago:" temu",now:"przed chwilą"}};
let L=T.en,cfg=null,poll=null,last=null,fails=0,pe=0,pp=0;
const $=id=>document.getElementById(id),F=$("f");
const set=(id,v)=>{$(id).textContent=v==null?"":String(v)};
const tr=()=>{document.documentElement.lang=$("lang").value;document.querySelectorAll("[data-i]").forEach(e=>{const v=L[e.dataset.i];if(v!=null)e.textContent=v});ph();if(cfg)blocks(readBlocks());if(last)show(last)}
const ph=()=>{if(!cfg)return;F.wpass.placeholder=cfg.has_wpass?L.unch:"";F.ipass.placeholder=cfg.has_ipass?L.unch:"";F.wp.placeholder=cfg.has_webpass?L.unch:""}
const tab=(t)=>{document.querySelectorAll("nav button").forEach(b=>b.classList.toggle("on",b.dataset.t==t));document.querySelectorAll(".tab").forEach(s=>s.classList.toggle("on",s.id=="tab-"+t));$("savebar").classList.toggle("hide",t=="dash"||!cfg)}
document.querySelectorAll("nav button").forEach(b=>b.onclick=()=>tab(b.dataset.t));
const mode=()=>{const a=F.imode.value=="1";$("simple").classList.toggle("hide",a);$("adv").classList.toggle("hide",!a);$("cred").classList.toggle("hide",!$("iauth").checked)}
const der=()=>{if(!cfg||F.imode.value!="0")return;const b=F.ibase.value.trim().replace(/\/+$/,"");F.iurl_s.value=b?b+cfg.sfx_s:"";F.iurl_h.value=b?b+cfg.sfx_h:""};
F.ibase.oninput=der;
F.querySelectorAll("[name=imode]").forEach(r=>r.onchange=()=>{der();mode()});$("iauth").onchange=mode;
const NTPS=["ntp.metas.ch","ch.pool.ntp.org","europe.pool.ntp.org","pool.ntp.org"];
const net=()=>{$("wsf").classList.toggle("hide",F.wst.value!="1");$("esf").classList.toggle("hide",F.est.value!="1");$("ntpcw").classList.toggle("hide",F.ntps.value!="custom")};
F.wst.onchange=F.est.onchange=F.ntps.onchange=net;
$("lang").onchange=()=>{L=T[$("lang").value]||T.en;tr()};
const el=(tag,attrs,text)=>{const e=document.createElement(tag);for(const k in attrs)e.setAttribute(k,attrs[k]);if(text!=null)e.textContent=text;return e}
const readBlocks=()=>{const r=[];for(let i=0;i<4;i++){let d=0;for(let j=0;j<7;j++){const c=F["b"+i+"d"+j];if(c&&c.checked)d|=1<<j}r.push({days:d,s:+(F["bs"+i]||{}).value||0,e:+(F["be"+i]||{}).value||0})}return r}
const blocks=(bl)=>{const box=$("blocks");box.replaceChildren();bl.forEach((b,i)=>{const w=el("div",{class:"blk"});w.append(el("div",{class:"hint"},L.blk+" "+(i+1)));const ds=el("div",{class:"days"});L.days.forEach((n,j)=>{const lb=el("label");const c=el("input",{type:"checkbox",name:"b"+i+"d"+j,value:"1"});c.checked=!!(b.days&(1<<j));lb.append(c,el("span",{},n));ds.append(lb)});w.append(ds);const row=el("div",{class:"row"});[["bs",L.from,b.s],["be",L.to,b.e]].forEach(([k,t,v])=>{const d=el("div");d.append(el("label",{},t+" (0-23)"));const n=el("input",{type:"number",name:k+i,min:"0",max:"23"});n.value=v;d.append(n);row.append(d)});w.append(row);box.append(w)})}
const fill=(c)=>{cfg=c;["ssid","ibase","iurl_s","iurl_h","iurl_c","iuser","wu","fing","poll","rchk","thr","init","rint","rdur","wip","wmask","wgw","wdns","eip","emask","egw","edns"].forEach(k=>{F[k].value=c[k]==null?"":c[k]});F.ethdis.value=c.ethdis?"1":"0";F.wst.value=c.wst?"1":"0";F.est.value=c.est?"1":"0";const n=c.ntp||"";if(n===""||NTPS.includes(n))F.ntps.value=n;else{F.ntps.value="custom";F.ntpc.value=n}net();F.querySelector("[name=imode][value='"+(c.imode?1:0)+"']").checked=true;$("iauth").checked=!!c.iauth;$("bh").checked=!!c.bh_en;const z=$("tzn");z.replaceChildren();c.tz_list.forEach(n=>{const o=el("option",{value:n},n);if(n==c.tzn)o.selected=true;z.append(o)});$("lang").value=c.lang=="pl"?"pl":"en";L=T[$("lang").value];blocks(c.blocks);der();mode();tr()}
const CLS={ok:"s-ok",confirming:"s-warn",alarm:"s-err",alarm_muted:"s-warn",unreachable:"s-warn",manual:"s-warn"};
const DOT={ok:"var(--ok)",confirming:"var(--warn)",alarm:"var(--err)",alarm_muted:"var(--warn)",unreachable:"var(--warn)",manual:"var(--warn)"};
const show=(s)=>{last=s;const h=$("hero");h.className="card hero "+(CLS[s.state]||"");set("st",L["s_"+s.state]||s.state);set("hstate",L["s_"+s.state]||s.state);$("hdot").style.background=DOT[s.state]||"";
set("obj",s.object&&s.object!="None"?s.object:"");const cf=s.state=="confirming";$("cbar").classList.toggle("hide",!cf);$("cfill").style.width=cf?Math.min(100,100*s.confirm/s.threshold)+"%":"0";if(cf)set("obj",s.confirm+"/"+s.threshold+"  "+s.object);
$("cerr").classList.toggle("hide",!s.custom_error);set("cerr",s.custom_error?L.cerr+s.custom_error:"");
set("lk",L["k_"+s.link]||s.link);set("ip",s.ip);set("info",s.info);set("tm",s.time);set("tzs",s.tz+" · "+L.sched+(s.schedule=="24/7"?L.s247:L.sschd));set("nck",s.next_check?L.nck+s.next_check:"");
const ag=s.time_age<0?"":s.time_age<90?L.synced+L.now:L.synced+(s.time_age<5400?Math.round(s.time_age/60)+" min":Math.round(s.time_age/3600)+" h")+L.ago;set("tsrc",s.time_src=="ntp"?L.src_ntp+s.time_host+ag:s.time_src=="icinga"?L.src_icinga:L.src_none);cd();
set("rel",s.relay1?L.relon:L.reloff);$("te").classList.toggle("hide",!s.manual);
const ev=s.errors||[];$("errc").classList.toggle("hide",!ev.length);$("errl").replaceChildren(...ev.map(e=>{const d=el("div",{class:"er"});d.append(el("b",{},e.when+" · "+e.type+" · "+e.what+(e.count>1?"  ×"+e.count:"")),el("div",{class:"sub"},e.url));if(e.detail)d.append(el("code",{},e.detail));return d}));
set("ver",s.version);set("up",s.uptime);set("ip2",s.ip);set("rssi",s.rssi?s.rssi+" dBm":"–");set("heap",Math.round(s.heap/1024)+" KB");set("eth",(s.eth_present?L.shield:L.noshield)+(s.eth_present?" · "+(s.eth_link?L.up:L.down):""))}
const dur=(s)=>s<60?s+" s":s<3600?Math.floor(s/60)+":"+String(s%60).padStart(2,"0"):Math.floor(s/3600)+" h "+String(Math.floor(s%3600/60)).padStart(2,"0")+" min";
const at=(t)=>{const d=new Date(t);return(t-Date.now()>86400000?L.days[(d.getDay()+6)%7]+" ":"")+String(d.getHours()).padStart(2,"0")+":"+String(d.getMinutes()).padStart(2,"0")};
const cd=()=>{const s=last;if(!s)return set("phase","");const lf=Math.max(0,Math.round((pe-Date.now())/1000));let t="";if(s.phase=="siren")t=L.ph_siren+dur(lf);else if(s.phase=="pause")t=L.ph_pause+at(pe)+" ("+L.ph_in+dur(lf)+")";else if(s.phase=="muted")t=s.phase_left<0?L.ph_muted0:L.ph_muted+at(pe)+" ("+L.ph_in+dur(lf)+")";else if(s.state=="confirming")t=L.ph_next+dur(Math.max(0,Math.round((pp-Date.now())/1000)));set("phase",t)};
setInterval(cd,1000);
const getJ=async(u)=>{const r=await fetch(u,{cache:"no-store"});if(r.status==401){const e=new Error("401");e.auth=1;throw e}if(!r.ok)throw new Error("HTTP "+r.status);return r.json()}
const expired=()=>{clearInterval(poll);poll=null;over(L.expired)}
const over=(t)=>{const o=$("ov");o.textContent=t;o.classList.toggle("hide",!t)}
const nocontact=()=>{last=null;set("phase","");$("hero").className="card hero";set("st",L.s_nocontact);set("hstate",L.s_nocontact);$("hdot").style.background="var(--muted)";set("obj","");$("cbar").classList.add("hide")};
const tick=async()=>{try{const s=await getJ("/api/status");pe=Date.now()+s.phase_left*1000;pp=Date.now()+s.next_poll*1000;show(s);fails=0}catch(e){if(e.auth)return expired();if(++fails>=3)nocontact()}}
const rel=async(r)=>{try{const x=await fetch("/toggle?r="+r,{method:"POST"});if(x.status==401)return expired();tick()}catch(e){}}
$("tg").onclick=()=>rel(1);$("te").onclick=()=>rel(0);
F.onsubmit=async ev=>{ev.preventDefault();if(!cfg)return;set("msg",L.saving);try{const r=await fetch("/save",{method:"POST",body:new URLSearchParams(new FormData(F))});if(r.status==401)return expired();if(!r.ok){let m="HTTP "+r.status;try{m=(await r.json()).error||m}catch(x){}throw new Error(m)}}catch(e){set("msg",L.err+e.message);return}
clearInterval(poll);poll=null;over(L.restarting);await new Promise(r=>setTimeout(r,4000));
const w=setInterval(async()=>{try{const r=await fetch("/api/status",{cache:"no-store"});if(r.status==401){clearInterval(w);over(L.expired)}else if(r.ok){clearInterval(w);location.reload()}}catch(e){}},2000)};
const load=async()=>{try{fill(await getJ("/api/config"));$("cfgerr").classList.add("hide");const on=document.querySelector("nav button.on");if(on)tab(on.dataset.t)}catch(e){if(e.auth)return expired();set("cfgerr",L.cfgfail);$("cfgerr").classList.remove("hide");setTimeout(load,3000)}};
load();tick();poll=setInterval(tick,3000);
</script>
</body>
</html>
)PANEL";

void handleRoot() {
  if (!requireAuth()) return;
  server.send_P(200, "text/html", PANEL_HTML);   // no 22 KB heap copy per page load
}

// IMPROVED: Loads saved credentials and fingerprint
void loadSettings() {
  preferences.begin("trelay_cfg", false);
  wifi_ssid = preferences.getString("ssid", "");
  wifi_pass = preferences.getString("wpass", "");
  icinga_url_svc = preferences.getString("iurl_s", icinga_url_svc);
  icinga_url_host = preferences.getString("iurl_h", icinga_url_host);
  icinga_user = preferences.getString("iuser", icinga_user);
  icinga_pass = preferences.getString("ipass", icinga_pass);
  // v5.3 devices have stored URLs but no imode -> keep them (advanced mode).
  icinga_mode = preferences.getInt("imode", preferences.getString("iurl_s", "") != "" ? 1 : 0);
  icinga_base = preferences.getString("ibase", "");
  icinga_url_custom = preferences.getString("iurl_c", "");
  icinga_auth = preferences.getInt("iauth", 1) == 1;
  applyIcingaMode();
  
  // FIX: Actually load these
  web_user = preferences.getString("wu", web_user);
  web_pass = preferences.getString("wp", web_pass);
  
  // NEW: Load fingerprint
  tls_fingerprint = preferences.getString("fing", "");

  system_lang = preferences.getString("lang", "en"); 
  
  poll_interval_ms = preferences.getULong("poll", poll_interval_ms);
  recheck_interval_ms = preferences.getULong("rchk", recheck_interval_ms);
  confirm_threshold = preferences.getInt("thr", confirm_threshold);
  eth_disabled = (preferences.getInt("ethdis", eth_disabled ? 1 : 0) == 1);
  bh_enabled = (preferences.getInt("bh_en", bh_enabled ? 1 : 0) == 1);
  tz_name = preferences.getString("tzn", "");
  if (tz_name == "") tz_name = tzNameForOffset(preferences.getInt("tz", 0));  // v5.3 migration
  applyTimeZone();
  for (int i = 0; i < BH_BLOCKS; i++) {
    bh_days[i] = preferences.getInt((String("bd") + i).c_str(), bh_days[i]);
    bh_s[i]    = preferences.getInt((String("bs") + i).c_str(), bh_s[i]);
    bh_e[i]    = preferences.getInt((String("be") + i).c_str(), bh_e[i]);
  }
  init_alarm_duration_ms = preferences.getULong("init", init_alarm_duration_ms);
  reminder_interval_ms = preferences.getULong("rint", reminder_interval_ms);
  reminder_duration_ms = preferences.getULong("rdur", reminder_duration_ms);
  wifi_static = preferences.getInt("wst", 0) == 1;
  wifi_ip = preferences.getString("wip", ""); wifi_mask = preferences.getString("wmask", "");
  wifi_gw = preferences.getString("wgw", ""); wifi_dns = preferences.getString("wdns", "");
  eth_static = preferences.getInt("est", 0) == 1;
  eth_ip = preferences.getString("eip", ""); eth_mask = preferences.getString("emask", "");
  eth_gw = preferences.getString("egw", ""); eth_dns = preferences.getString("edns", "");
  ntp_server = preferences.getString("ntp", "pool.ntp.org");

}

String getUptimeStr() {
#ifdef LINUX_SIM
  unsigned long mins = millis() / 1000 / 60;
#else
  unsigned long mins = (unsigned long)(esp_timer_get_time() / 60000000LL);   // 64-bit, no wrap
#endif
  return String(mins) + " min";
}