#pragma once

#include <iostream>
#include <string>
#include <vector>
#include <map>
#include <chrono>
#include <thread>
#include <unistd.h>
#include <curl/curl.h>
#include <functional>
#include <mutex>
#include <atomic>
#include <cstdlib>
#include <cctype>

#include <httplib.h>

// Mock Arduino Types
class ArduinoString; // Forward decl

class ArduinoString : public std::string {
public:
    ArduinoString() : std::string() {}
    ArduinoString(const char* s) : std::string(s) {}
    ArduinoString(std::string s) : std::string(s) {}
    ArduinoString(int i) : std::string(std::to_string(i)) {}
    ArduinoString(long i) : std::string(std::to_string(i)) {}
    ArduinoString(unsigned long i) : std::string(std::to_string(i)) {}
    
    // Concatenation
    ArduinoString operator+(const char* rhs) { return ArduinoString(std::string(*this) + rhs); }
    ArduinoString operator+(const ArduinoString& rhs) { return ArduinoString(std::string(*this) + std::string(rhs)); }
    
    void trim() {
        size_t b = find_first_not_of(" \t\r\n");
        if (b == std::string::npos) { clear(); return; }
        size_t e = find_last_not_of(" \t\r\n");
        assign(substr(b, e - b + 1));
    }
    int toInt() { try { return empty() ? 0 : std::stoi(*this); } catch (...) { return 0; } }
    int indexOf(char c, unsigned int from = 0) const { size_t p = find(c, from); return p == npos ? -1 : (int)p; }
    int indexOf(const char* t, unsigned int from = 0) const { size_t p = find(t, from); return p == npos ? -1 : (int)p; }
    bool startsWith(const char* p) const { return rfind(p, 0) == 0; }
    bool startsWith(const std::string& p) const { return rfind(p, 0) == 0; }
    bool endsWith(const char* p) const { std::string q(p); return size() >= q.size() && compare(size() - q.size(), q.size(), q) == 0; }
    // Arduino-style substring: [from, to) with to exclusive (vs std::substr len).
    ArduinoString substring(unsigned int from) const {
        return from <= size() ? ArduinoString(substr(from)) : ArduinoString();
    }
    ArduinoString substring(unsigned int from, unsigned int to) const {
        if (from > size()) return ArduinoString();
        if (to > size()) to = size();
        if (to < from) return ArduinoString();
        return ArduinoString(substr(from, to - from));
    }
    
    // Simulating .toString() which is used on IPAddress in Arduino but here WiFi.localIP() returns String
    // Wait, WiFi.localIP() in MockESP returns String directly.
    // In Arduino, IPAddress has .toString().
    // So if WiFi.localIP() returns String, then we need .toString() on String?
    // No, standard Arduino String doesn't have toString(), it IS a string.
    // But the user code does: WiFi.localIP().toString()
    // This implies WiFi.localIP() returns an IPAddress object in real Arduino.
    // In our Mock, it returns String.
    // So we need to add toString() to our Mock String class to satisfy this call.
    ArduinoString toString() const { return *this; }
    
    // c_str() inherited from std::string
};

#define String ArduinoString

typedef bool boolean;
typedef unsigned char byte;

// CONSTANTS must be declared before use if they are used as default args or in initializers
// But macros #define work anywhere if included before usage.

// However, main problem was redefinition of variables because #include "trelaylaatern.ino" is essentially copy-paste.
// And we defined wifi_ssid in MockESP.h? No.
// Wait, the error says:
// trelaylaatern.ino:88:10: error: redefinition of 'ArduinoString wifi_ssid'
// trelaylaatern.ino:26:10: note: 'ArduinoString wifi_ssid' previously declared here
// Ah! In trelaylaatern.ino we have:
// #ifdef LINUX_SIM
//   String wifi_ssid = "DOCKER_NET";
// #else
// ...
// #endif
// AND THEN LATER at line 88:
// String wifi_ssid = "";
//
// We need to fix trelaylaatern.ino to not redeclare these if LINUX_SIM is defined, OR handle it better.

// Also missing definitions:
#define HIGH 1
#define LOW 0
#define OUTPUT 1
#define INPUT 0
#define WL_CONNECTED 1
#define WIFI_STA 1
#define WIFI_AP_STA 3
#define WIFI_POWER_11dBm 11
#define HTTP_GET 0
#define HTTP_POST 1 
#define HTTP_CODE_OK 200
#define constrain(amt, low, high) ((amt) < (low) ? (low) : ((amt) > (high) ? (high) : (amt)))

// ESP object
class ESPMock {
public:
    // Deferred exit: the caller (e.g. handleSave) is still inside an HTTP
    // handler when this runs, and the mock WebServer only writes the response
    // to the socket after the handler function returns (see WebServer::dispatch
    // below). Exiting synchronously here would kill the process before the
    // client ever receives the "Saved" response. Give it a moment on a
    // separate thread instead.
    void restart() {
        std::cout << "[ESP] RESTARTING..." << std::endl;
        std::thread([]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            exit(0);
        }).detach();
    }
    unsigned long getFreeHeap() { return 200000; }
};
static ESPMock ESP;


// Mock Time
inline unsigned long millis() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

inline void delay(unsigned long ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// Mock Serial
class SerialMock {
public:
    void begin(int baud) { std::cout << "[Serial] Begin " << baud << std::endl; }
    std::string out, in;          // tests: captured output / queued keyboard input
    void println(const String& s) { out += std::string(s) + "\r\n"; std::cout << "[Serial] " << s << std::endl; }
    void println(int i) { out += std::to_string(i) + "\r\n"; std::cout << "[Serial] " << i << std::endl; }
    void print(const String& s) { out += s; std::cout << s; }
    void print(const char* s) { out += s; std::cout << s; }
    void print(char c) { out += c; std::cout << c; }
    int available() { return (int)in.size(); }
    int read() { if (in.empty()) return -1; int c = (unsigned char)in[0]; in.erase(0, 1); return c; }
};
static SerialMock Serial;

// Mock GPIO
static std::map<int, int> pinStates;
inline void pinMode(int pin, int mode) { }
inline void digitalWrite(int pin, int val) {
    if (pinStates[pin] != val) {
        pinStates[pin] = val;
        // Specifically log Relays
        if (pin == 21 || pin == 19 || pin == 18 || pin == 5) {
            std::cout << "\033[1;33m[GPIO] RELAY Pin " << pin << " -> " << (val ? "ON" : "OFF") << "\033[0m" << std::endl;
        } else {
             std::cout << "[GPIO] Pin " << pin << " -> " << val << std::endl;
        }
    }
}
inline int digitalRead(int pin) { return pinStates[pin]; }

// Mock WiFi
class WiFiMock {
public:
    int st = WL_CONNECTED;      // tests may change these
    int stations = 0;
    int reconnects = 0;
    int status() { return st; }
    int softAPgetStationNum() { return stations; }
    std::string hostname;
    bool setHostname(const char* h) { hostname = h; return true; }
    void disconnect(bool w) {}
    void disconnect() { disconnect(true); }
    void mode(int m) {}
    void setSleep(bool b) {}
    void setTxPower(int p) {}
    void begin(const char* ssid, const char* pass) {
        std::cout << "[WiFi] Connecting to " << ssid << "..." << std::endl;
        delay(500);
        std::cout << "[WiFi] Connected!" << std::endl;
    }
    void reconnect() { reconnects++; }
    void softAP(const char* ssid, const char* pass) {}
    void softAPdisconnect(bool w) {}
    String localIP() { return "127.0.0.1"; }
    int RSSI() { return -50; }
};
static WiFiMock WiFi;

// Mock Preferences
class Preferences {
public:
    std::map<String, String> store;
    void begin(const char* name, bool ro) {}
    void putString(const char* key, String val) { store[key] = val; }
    String getString(const char* key, String def) { return store.count(key) ? store[key] : def; }
    void putULong(const char* key, unsigned long val) { store[key] = std::to_string(val); }
    unsigned long getULong(const char* key, unsigned long def) { return store.count(key) ? std::stoul(store[key]) : def; }
    void putInt(const char* key, int val) { store[key] = std::to_string(val); }
    int getInt(const char* key, int def) { return store.count(key) ? std::stoi(store[key]) : def; }
    bool clear() { store.clear(); return true; }
};

// Mock WebServer (real HTTP server via cpp-httplib)
class WebServer {
public:
    explicit WebServer(int port) : port_(port) {}

    // Register GET handler (default)
    void on(const char* uri, void (*fn)()) {
        routes_.push_back(Route{uri, HTTP_GET, fn});
    }

    // Register handler with method
    void on(const char* uri, int method, void (*fn)()) {
        routes_.push_back(Route{uri, method, fn});
    }

    void begin() {
        // Build routes into the HTTP server
        for (const auto& r : routes_) {
            if (r.method == HTTP_POST) {
                http_.Post(r.path.c_str(), [this, r](const httplib::Request& req, httplib::Response& res) {
                    dispatch(req, res, r.fn);
                });
            } else {
                http_.Get(r.path.c_str(), [this, r](const httplib::Request& req, httplib::Response& res) {
                    dispatch(req, res, r.fn);
                });
            }
        }

        // Start listener thread
        running_ = true;
        thread_ = std::thread([this]() {
            http_.listen("0.0.0.0", port_);
        });
        thread_.detach();
    }

    // Arduino WebServer expects polling; in sim we run in a background thread.
    void handleClient() {}

    bool authenticate(const char* u, const char* p) {
        if (!current_req_) return false;
        const auto auth = current_req_->get_header_value("Authorization");
        if (auth.rfind("Basic ", 0) != 0) return false;
        const auto b64 = auth.substr(6);
        const auto decoded = base64_decode(b64);
        const auto pos = decoded.find(':');
        if (pos == std::string::npos) return false;
        const auto user = decoded.substr(0, pos);
        const auto pass = decoded.substr(pos + 1);
        return (user == u && pass == p);
    }

    void requestAuthentication() {
        sendHeader("WWW-Authenticate", "Basic realm=\"esp32-sim\"");
        send(401, "text/plain", "Unauthorized");
    }

    void setContentLength(int /*l*/) {}

    void send(int code) {
        std::lock_guard<std::mutex> lock(mu_);
        resp_status_ = code;
        resp_type_ = "text/plain";
        resp_body_.clear();
        finalized_ = true;
    }

    void send(int code, const char* type, const String& content) {
        std::lock_guard<std::mutex> lock(mu_);
        resp_status_ = code;
        resp_type_ = type ? type : "text/plain";
        resp_body_ = std::string(content);
        finalized_ = false; // may be followed by sendContent()
    }

    void sendHeader(const char* k, const char* v) {
        if (!k || !v) return;
        std::lock_guard<std::mutex> lock(mu_);
        headers_[k] = v;
    }

    void sendContent(const String& content) {
        std::lock_guard<std::mutex> lock(mu_);
        resp_body_ += std::string(content);
    }

    // Unit tests: form args without a live HTTP request.
    std::map<std::string, std::string> test_args;
    bool hasArg(const char* name) {
        if (!name) return false;
        if (!current_req_) return test_args.count(name) > 0;
        return current_req_->has_param(name);
    }
    void send_P(int code, const char* type, const char* content) { send(code, type, String(content)); }

    String arg(const char* name) {
        if (!name) return "";
        if (!current_req_) { auto it = test_args.find(name); return it != test_args.end() ? String(it->second) : String(""); }
        if (current_req_->has_param(name)) {
            return current_req_->get_param_value(name);
        }
        return "";
    }

private:
    struct Route {
        std::string path;
        int method;
        void (*fn)();
    };

    void dispatch(const httplib::Request& req, httplib::Response& res, void (*fn)()) {
        // One request at a time, like the ESP32's synchronous WebServer
        // (current_req_ is shared; concurrent handlers would read each other's auth).
        std::lock_guard<std::mutex> one(dispatch_mu_);
        current_req_ = &req;
        {
            std::lock_guard<std::mutex> lock(mu_);
            resp_status_ = 200;
            resp_type_ = "text/plain";
            resp_body_.clear();
            headers_.clear();
            finalized_ = false;
        }

        if (fn) fn();

        std::lock_guard<std::mutex> lock(mu_);
        for (const auto& kv : headers_) {
            res.set_header(kv.first, kv.second);
        }
        res.status = resp_status_;
        res.set_content(resp_body_, resp_type_);

        current_req_ = nullptr;
    }

    // Minimal Base64 decoder for Basic Auth
    static std::string base64_decode(const std::string& in) {
        static const std::string chars =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

        std::vector<int> T(256, -1);
        for (int i = 0; i < 64; i++) T[static_cast<size_t>(chars[i])] = i;

        std::string out;
        int val = 0, valb = -8;
        for (unsigned char c : in) {
            if (T[c] == -1) break;
            val = (val << 6) + T[c];
            valb += 6;
            if (valb >= 0) {
                out.push_back(char((val >> valb) & 0xFF));
                valb -= 8;
            }
        }
        return out;
    }

    int port_;
    httplib::Server http_;
    std::vector<Route> routes_;

    std::mutex mu_;
    std::mutex dispatch_mu_;
    int resp_status_ = 200;
    std::string resp_type_ = "text/plain";
    std::string resp_body_;
    std::map<std::string, std::string> headers_;
    bool finalized_ = false;

    std::thread thread_;
    std::atomic<bool> running_{false};
    const httplib::Request* current_req_ = nullptr;
};
#define CONTENT_LENGTH_UNKNOWN 0

// Helper Stream for ArduinoJson
class Stream {
public:
    virtual int read() = 0;
    virtual int available() { return 0; }
    virtual ~Stream() {}
};

class StringStream : public Stream {
    std::string data;
    size_t pos = 0;
public:
    StringStream(std::string s) : data(s) {}
    int available() override { return (int)(data.size() - pos); }
    int read() override {
        if (pos < data.size()) return (unsigned char)data[pos++];
        return -1;
    }
};

// Mock WiFiClient / WiFiClientSecure.
// WiFiClientSecure derives from WiFiClient (as on real ESP32) so the firmware
// can drive either transport through a WiFiClient* base pointer.
class WiFiClient {
public:
    void setTimeout(int s) {}
    virtual ~WiFiClient() {}
};
class WiFiClientSecure : public WiFiClient {
public:
    void setInsecure() {}
};

// Mock HTTPClient
class HTTPClient {
    String payload;
    StringStream* stream = nullptr;
public:
    void useHTTP10(bool b) {}
    void setTimeout(int ms) {}
    bool begin(WiFiClient& client, String url) {
        this->url = url;
        return true;
    }
    void setAuthorization(const char* u, const char* p) { user = u; pass = p; }
    void addHeader(String k, String v) { reqHeaders.push_back(std::string(k) + ": " + std::string(v)); }
    void collectHeaders(const char** keys, size_t count) { (void)keys; (void)count; } // capture all anyway
    String header(const char* name) {
        std::string key = name; for (auto& c : key) c = (char)tolower(c);
        auto it = respHeaders.find(key);
        return it != respHeaders.end() ? String(it->second) : String("");
    }
    int GET() {
        std::cout << "[HTTP] GET " << url << std::endl;

        CURL *curl;
        CURLcode res;
        std::string readBuffer;

        curl = curl_easy_init();
        if(curl) {
            curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
            curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
            curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);

            if (!user.empty()) {
                curl_easy_setopt(curl, CURLOPT_HTTPAUTH, (long)CURLAUTH_BASIC);
                curl_easy_setopt(curl, CURLOPT_USERNAME, user.c_str());
                curl_easy_setopt(curl, CURLOPT_PASSWORD, pass.c_str());
            }

            // Forward the request headers the firmware set (notably
            // "Accept: application/json", without which Icinga Web redirects
            // to its HTML login instead of returning JSON).
            struct curl_slist* hdrs = nullptr;
            for (const auto& h : reqHeaders) hdrs = curl_slist_append(hdrs, h.c_str());
            if (hdrs) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);

            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, &readBuffer);
            curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, HeaderCallback);
            curl_easy_setopt(curl, CURLOPT_HEADERDATA, &respHeaders);

            res = curl_easy_perform(curl);
            long httpCode = 0;
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
            if (hdrs) curl_slist_free_all(hdrs);
            curl_easy_cleanup(curl);

            if(res != CURLE_OK) {
                std::cout << "[HTTP] Error: " << curl_easy_strerror(res) << std::endl;
                return -1;   // like HTTPC_ERROR_CONNECTION_REFUSED on the ESP32
            }

            payload = readBuffer;
            return (int)httpCode;
        }
        return 500;
    }
    
    static String errorToString(int code) { return code == -1 ? String("connection refused") : String("error ") + String(code); }

    Stream& getStream() {
        if (stream) delete stream;
        stream = new StringStream(payload);
        return *stream;
    }
    
    void end() {
        if (stream) { delete stream; stream = nullptr; }
    }
    
private:
    String url;
    String user, pass;
    std::vector<std::string> reqHeaders;
    std::map<std::string, std::string> respHeaders;

    static size_t WriteCallback(void *contents, size_t size, size_t nmemb, void *userp) {
        ((std::string*)userp)->append((char*)contents, size * nmemb);
        return size * nmemb;
    }

    static size_t HeaderCallback(char *buffer, size_t size, size_t nitems, void *userdata) {
        size_t len = size * nitems;
        std::string line(buffer, len);
        auto pos = line.find(':');
        if (pos != std::string::npos) {
            std::string key = line.substr(0, pos);
            std::string val = line.substr(pos + 1);
            for (auto &c : key) c = (char)tolower(c);
            size_t a = val.find_first_not_of(" \t");
            size_t b = val.find_last_not_of("\r\n \t");
            if (a != std::string::npos) val = val.substr(a, b - a + 1); else val.clear();
            (*(std::map<std::string, std::string>*)userdata)[key] = val;
        }
        return len;
    }
};

// Mock specific ESP32 macros/functions
#define WRITE_PERI_REG(reg, val)
#define RTC_CNTL_BROWN_OUT_REG 0

// Include ArduinoJson (Header only)
// Note: In real world we would need to download it or expect it in include path.
// For the sake of this demo, we will try to include it.
// Since we are inside a docker container that runs `apk add nlohmann-json`? 
// No, ArduinoJson is not nlohmann-json.
// We must download ArduinoJson.h into the container.
// I'll add a curl command to the Dockerfile to fetch single header ArduinoJson.

#include <ArduinoJson.h>

