#pragma once
// On-device Wi-Fi STA + asynchronous HTTP/HTTPS webhook delivery for Karbo Labs.
// Configured over BLE (wifi.* and webhook.* in app/protocol/PROTOCOL.md), stored
// in NVS namespace "net". When no Wi-Fi SSID is configured, the Wi-Fi radio and
// worker task stay completely off so idle power and RAM are unchanged.
// Included once from karbo_ble.h.

#include <WiFi.h>
#include <esp_wifi.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>

extern const uint8_t klCrtBundleStart[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t klCrtBundleEnd[] asm("_binary_x509_crt_bundle_end");

constexpr size_t KL_WIFI_SSID_MAX = 32;
constexpr size_t KL_WIFI_PASS_MAX = 64;
constexpr size_t KL_WEBHOOK_URL_MAX = 256;
constexpr size_t KL_WEBHOOK_AUTH_MAX = 192;
constexpr size_t KL_WEBHOOK_HDR_MAX = 48;
constexpr uint32_t KL_WEBHOOK_DEBOUNCE_MS = 150;
constexpr uint32_t KL_WIFI_CONNECT_TIMEOUT_MS = 15000;
constexpr uint32_t KL_WIFI_RETRY_MS = 20000;

enum KlWifiState : uint8_t {
  KL_WIFI_OFF = 0,
  KL_WIFI_CONNECTING = 1,
  KL_WIFI_CONNECTED = 2,
  KL_WIFI_FAILED = 3,
};

// Persisted config (guarded by klNetLock).
String klWifiSsid;
String klWifiPass;
String klWhUrl;
String klWhAuth;
String klWhHeader = "Authorization";
bool klWhEnabled = false;
bool klWhInsecure = false;
uint32_t klWhHeartbeatSec = 0;

// Runtime status (guarded by klNetLock).
KlWifiState klWifiState = KL_WIFI_OFF;
String klWifiLastError;
uint32_t klWifiAttemptMs = 0;
uint32_t klWifiNextRetryMs = 0;
bool klWifiEventHooked = false;
volatile bool klWifiEventDirty = false;

int klWhLastStatus = 0;
uint32_t klWhLastOkMs = 0;
String klWhLastError;
uint32_t klWhSentCount = 0;
uint32_t klWhFailCount = 0;

// Socket tracking & async worker state (guarded by klNetLock).
uint16_t klNetObservedMask = 0xFFFF;
uint16_t klNetLastPostedMask = 0xFFFF;
uint32_t klNetMaskChangedAtMs = 0;
uint32_t klNetNextPostRetryMs = 0;
uint8_t klNetRetryCount = 0;
uint32_t klNetLastHeartbeatMs = 0;
bool klNetSendOnline = false;

// Synchronous webhook.test handoff (executed on klNetTask's TLS stack).
bool klNetTestPending = false;
bool klNetTestDone = false;
bool klNetTestOk = false;
int klNetTestStatus = 0;
uint32_t klNetTestLatencyMs = 0;
String klNetTestError;

SemaphoreHandle_t klNetLock = nullptr;
SemaphoreHandle_t klNetWake = nullptr;
TaskHandle_t klNetTaskHandle = nullptr;

bool klNetWifiConfigured() {
  if (!klNetLock) return klWifiSsid.length() > 0;
  xSemaphoreTake(klNetLock, portMAX_DELAY);
  const bool configured = klWifiSsid.length() > 0;
  xSemaphoreGive(klNetLock);
  return configured;
}

const char *klWifiStateName(KlWifiState state) {
  switch (state) {
    case KL_WIFI_CONNECTING: return "connecting";
    case KL_WIFI_CONNECTED: return "connected";
    case KL_WIFI_FAILED: return "failed";
    default: return "off";
  }
}

const char *klWifiReasonText(uint8_t reason) {
  switch (reason) {
    case WIFI_REASON_NO_AP_FOUND: return "network not found";
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
    case WIFI_REASON_ASSOC_FAIL:
    case WIFI_REASON_CONNECTION_FAIL: return "wrong password or auth failed";
    case WIFI_REASON_BEACON_TIMEOUT: return "signal lost";
    default: return "disconnected";
  }
}

void klNetWakeWorker() {
  if (klNetWake) xSemaphoreGive(klNetWake);
}

void klNetLoadSettings() {
  Preferences prefs;
  if (!prefs.begin("net", true)) return;
  klWifiSsid = prefs.getString("ssid", "");
  klWifiPass = prefs.getString("pass", "");
  klWhUrl = prefs.getString("whUrl", "");
  klWhAuth = prefs.getString("whAuth", "");
  klWhHeader = prefs.getString("whHdr", "Authorization");
  if (!klWhHeader.length()) klWhHeader = "Authorization";
  klWhEnabled = prefs.getBool("whEn", false);
  klWhInsecure = prefs.getBool("whInsec", false);
  klWhHeartbeatSec = prefs.getUInt("whHb", 0);
  prefs.end();
}

void klNetSaveSettings() {
  Preferences prefs;
  if (!prefs.begin("net", false)) return;
  prefs.putString("ssid", klWifiSsid);
  prefs.putString("pass", klWifiPass);
  prefs.putString("whUrl", klWhUrl);
  prefs.putString("whAuth", klWhAuth);
  prefs.putString("whHdr", klWhHeader);
  prefs.putBool("whEn", klWhEnabled);
  prefs.putBool("whInsec", klWhInsecure);
  prefs.putUInt("whHb", klWhHeartbeatSec);
  prefs.end();
}

// Formats the webhook JSON payload matching PROTOCOL.md.
String klNetBuildPayload(const char *eventName, uint16_t prevMask, uint16_t newMask, bool includeChanges) {
  JsonDocument doc;
  char serial[16];
  snprintf(serial, sizeof(serial), "SG-%02X%02X%02X", klMac[3], klMac[4], klMac[5]);
  doc["event"] = eventName;
  doc["serial"] = serial;
  doc["name"] = klName;
  doc["product"] = KL_PRODUCT;
  doc["fw"] = KL_FW;
  doc["uptime"] = millis() / 1000;

  JsonArray changes = doc["changes"].to<JsonArray>();
  if (includeChanges && prevMask != 0xFFFF) {
    for (uint8_t i = 0; i < SENSOR_COUNT; i++) {
      const bool was = (prevMask >> i) & 1u;
      const bool now = (newMask >> i) & 1u;
      if (was != now) {
        JsonObject c = changes.add<JsonObject>();
        c["index"] = i;
        c["socket"] = PHYSICAL_LABELS[i];
        c["action"] = now ? "returned" : "removed";
        c["present"] = now;
      }
    }
  }

  JsonArray present = doc["present"].to<JsonArray>();
  JsonArray missing = doc["missing"].to<JsonArray>();
  uint8_t presentCount = 0;
  for (uint8_t i = 0; i < SENSOR_COUNT; i++) {
    if ((newMask >> i) & 1u) {
      present.add(PHYSICAL_LABELS[i]);
      presentCount++;
    } else {
      missing.add(PHYSICAL_LABELS[i]);
    }
  }
  doc["present_count"] = presentCount;
  doc["total"] = SENSOR_COUNT;
  doc["mask"] = newMask;

  String out;
  serializeJson(doc, out);
  return out;
}

bool klNetPostJson(const String &url, const String &auth, const String &headerName, bool insecure,
                   const String &body, int &statusOut, String &errOut, uint32_t &latencyMsOut) {
  statusOut = 0;
  errOut = "";
  const uint32_t t0 = millis();

  if (WiFi.status() != WL_CONNECTED) {
    errOut = "wifi not connected";
    latencyMsOut = millis() - t0;
    return false;
  }
  const bool isHttps = url.startsWith("https://");
  if (!isHttps && !url.startsWith("http://")) {
    errOut = "url must start with http:// or https://";
    latencyMsOut = millis() - t0;
    return false;
  }

  HTTPClient http;
  http.setConnectTimeout(8000);
  http.setTimeout(8000);
  http.setReuse(false);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setRedirectLimit(3);

  int code = 0;
  char tlsBuf[128] = {};
  if (isHttps) {
    NetworkClientSecure tlsClient;
    tlsClient.setHandshakeTimeout(8);
    if (insecure) {
      tlsClient.setInsecure();
    } else {
      tlsClient.setCACertBundle(klCrtBundleStart, (size_t)(klCrtBundleEnd - klCrtBundleStart));
    }
    if (!http.begin(tlsClient, url)) {
      errOut = "http client init failed";
      latencyMsOut = millis() - t0;
      return false;
    }
    String ua = String("SocketGuardian/") + KL_FW;
    http.setUserAgent(ua);
    http.addHeader("Content-Type", "application/json");
    if (auth.length() > 0 && headerName.length() > 0) {
      http.addHeader(headerName, auth);
    }
    code = http.POST(body);
    if (code <= 0) tlsClient.lastError(tlsBuf, sizeof(tlsBuf));
    http.end();
  } else {
    NetworkClient plainClient;
    if (!http.begin(plainClient, url)) {
      errOut = "http client init failed";
      latencyMsOut = millis() - t0;
      return false;
    }
    String ua = String("SocketGuardian/") + KL_FW;
    http.setUserAgent(ua);
    http.addHeader("Content-Type", "application/json");
    if (auth.length() > 0 && headerName.length() > 0) {
      http.addHeader(headerName, auth);
    }
    code = http.POST(body);
    http.end();
  }

  if (code > 0) {
    statusOut = code;
    if (statusOut < 200 || statusOut >= 300) {
      errOut = String("HTTP ") + String(statusOut);
    }
  } else if (isHttps && tlsBuf[0]) {
    errOut = String("TLS error: ") + tlsBuf;
  } else {
    errOut = String("network error: ") + HTTPClient::errorToString(code);
  }
  latencyMsOut = millis() - t0;
  return statusOut >= 200 && statusOut < 300;
}

void klNetTask(void *) {
  for (;;) {
    xSemaphoreTake(klNetWake, pdMS_TO_TICKS(500));

    if (klOtaActive) continue;

    // Snapshot work to perform without holding klNetLock across network I/O.
    bool doTest = false;
    bool doOnline = false;
    bool doSockets = false;
    bool doHeartbeat = false;
    uint16_t prevMask = 0xFFFF;
    uint16_t targetMask = 0xFFFF;
    String url, auth, hdr;
    bool enabled = false;
    bool insecure = false;

    const uint32_t now = millis();
    xSemaphoreTake(klNetLock, portMAX_DELAY);
    url = klWhUrl;
    auth = klWhAuth;
    hdr = klWhHeader;
    enabled = klWhEnabled && klWhUrl.length() > 0;
    insecure = klWhInsecure;
    targetMask = klNetObservedMask;

    if (klNetTestPending) {
      doTest = true;
      klNetTestPending = false;
    } else if (enabled && WiFi.status() == WL_CONNECTED && targetMask != 0xFFFF) {
      if (klNetSendOnline) {
        doOnline = true;
      } else if (klNetMaskChangedAtMs && (uint32_t)(now - klNetMaskChangedAtMs) >= KL_WEBHOOK_DEBOUNCE_MS) {
        if (!klNetNextPostRetryMs || (int32_t)(now - klNetNextPostRetryMs) >= 0) {
          prevMask = (klNetLastPostedMask == 0xFFFF) ? targetMask : klNetLastPostedMask;
          if (targetMask != prevMask) {
            doSockets = true;
          } else {
            klNetMaskChangedAtMs = 0;
            klNetRetryCount = 0;
          }
        }
      } else if (klWhHeartbeatSec >= 30 &&
                 (uint32_t)(now - klNetLastHeartbeatMs) >= klWhHeartbeatSec * 1000UL) {
        doHeartbeat = true;
      }
    }
    xSemaphoreGive(klNetLock);

    if (doTest) {
      const uint16_t mask = (targetMask == 0xFFFF) ? klPresentMask() : targetMask;
      const String body = klNetBuildPayload("test", mask, mask, false);
      int status = 0;
      uint32_t latencyMs = 0;
      String err;
      const bool ok = klNetPostJson(url, auth, hdr, insecure, body, status, err, latencyMs);
      xSemaphoreTake(klNetLock, portMAX_DELAY);
      klNetTestOk = ok;
      klNetTestStatus = status;
      klNetTestLatencyMs = latencyMs;
      klNetTestError = err;
      klNetTestDone = true;
      klWhLastStatus = status;
      klWhLastError = err;
      if (ok) {
        klWhLastOkMs = millis();
        klWhSentCount++;
      } else {
        klWhFailCount++;
      }
      xSemaphoreGive(klNetLock);
      continue;
    }

    if (!doOnline && !doSockets && !doHeartbeat) continue;

    const char *evName = doOnline ? "online" : doSockets ? "sockets" : "heartbeat";
    const String body = klNetBuildPayload(evName, prevMask, targetMask, doSockets);
    int status = 0;
    uint32_t latencyMs = 0;
    String err;
    const bool ok = klNetPostJson(url, auth, hdr, insecure, body, status, err, latencyMs);

    xSemaphoreTake(klNetLock, portMAX_DELAY);
    klWhLastStatus = status;
    klWhLastError = err;
    if (ok) {
      klWhLastOkMs = millis();
      klWhSentCount++;
      klNetLastHeartbeatMs = millis();
      klNetLastPostedMask = targetMask;
      if (doOnline) klNetSendOnline = false;
      if (doSockets) {
        klNetRetryCount = 0;
        klNetNextPostRetryMs = 0;
        if (klNetObservedMask == targetMask) klNetMaskChangedAtMs = 0;
      }
      Out.printf("webhook: %s -> HTTP %d (%lu ms)\n", evName, status, (unsigned long)latencyMs);
    } else {
      klWhFailCount++;
      if (doOnline) {
        // Retry online once on next tick if still connected, else drop after 3 tries.
        if (++klNetRetryCount >= 3) {
          klNetSendOnline = false;
          klNetRetryCount = 0;
        }
      } else if (doSockets) {
        if (++klNetRetryCount >= 3) {
          klNetRetryCount = 0;
          klNetNextPostRetryMs = 0;
          klNetMaskChangedAtMs = 0;
        } else {
          const uint32_t backoffMs = klNetRetryCount == 1 ? 1000 : 3000;
          klNetNextPostRetryMs = (millis() + backoffMs) | 1;
        }
      } else if (doHeartbeat) {
        klNetLastHeartbeatMs = millis();
      }
      Out.printf("webhook: %s FAILED (%s, %lu ms)\n", evName, err.c_str(), (unsigned long)latencyMs);
    }
    xSemaphoreGive(klNetLock);
  }
}

void klNetTaskEnsure() {
  if (klNetTaskHandle) return;
  xTaskCreate(klNetTask, "kl_net", 7168, nullptr, 1, &klNetTaskHandle);
}

void klNetHookWifiEvents() {
  if (klWifiEventHooked) return;
  klWifiEventHooked = true;
  WiFi.onEvent([](arduino_event_id_t, arduino_event_info_t) {
    if (!klNetLock) return;
    xSemaphoreTake(klNetLock, portMAX_DELAY);
    klWifiState = KL_WIFI_CONNECTED;
    klWifiLastError = "";
    klWifiNextRetryMs = 0;
    klWifiEventDirty = true;
    if (klWhEnabled && klWhUrl.length() > 0) klNetSendOnline = true;
    xSemaphoreGive(klNetLock);
    klNetWakeWorker();
  }, ARDUINO_EVENT_WIFI_STA_GOT_IP);

  WiFi.onEvent([](arduino_event_id_t, arduino_event_info_t info) {
    if (!klNetLock) return;
    xSemaphoreTake(klNetLock, portMAX_DELAY);
    if (klWifiSsid.length() > 0) {
      const uint8_t reason = info.wifi_sta_disconnected.reason;
      klWifiLastError = klWifiReasonText(reason);
      if (klWifiState == KL_WIFI_CONNECTED) {
        klWifiState = KL_WIFI_FAILED;
        klWifiNextRetryMs = (millis() + 3000) | 1;
        klWifiEventDirty = true;
      }
    }
    xSemaphoreGive(klNetLock);
  }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
}

void klNetConnectWifiLocked() {
  klNetHookWifiEvents();
#ifdef WORKSHOP_BUILD
  WiFi.mode(WIFI_AP_STA);
#else
  WiFi.mode(WIFI_STA);
#endif
  WiFi.setSleep(WIFI_PS_MIN_MODEM);
  WiFi.setAutoReconnect(false);
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
  WiFi.disconnect(false, false);
  WiFi.begin(klWifiSsid.c_str(), klWifiPass.c_str());
  // Known ESP32-C3 mini-board quirk: full TX power can prevent AP association.
  WiFi.setTxPower(WIFI_POWER_8_5dBm);
  klWifiState = KL_WIFI_CONNECTING;
  klWifiLastError = "";
  klWifiAttemptMs = millis() | 1;
  klWifiNextRetryMs = 0;
  klWifiEventDirty = true;
}

void klNetSetup() {
  klNetLock = xSemaphoreCreateMutex();
  klNetWake = xSemaphoreCreateBinary();
  klNetLoadSettings();
  klNetLastHeartbeatMs = millis();
  if (klWifiSsid.length() > 0) {
    xSemaphoreTake(klNetLock, portMAX_DELAY);
    klNetConnectWifiLocked();
    xSemaphoreGive(klNetLock);
    klNetTaskEnsure();
    Out.printf("kl-net: connecting to Wi-Fi \"%s\"\n", klWifiSsid.c_str());
  } else if (klWhEnabled && klWhUrl.length() > 0) {
    // In WORKSHOP_BUILD, workshop Wi-Fi may already be active for webhook tests.
    klNetHookWifiEvents();
    klNetTaskEnsure();
  }
}

void klNetNoteMask(uint16_t mask) {
  if (!klNetLock) return;
  bool shouldWake = false;
  xSemaphoreTake(klNetLock, portMAX_DELAY);
  if (klNetObservedMask == 0xFFFF) {
    klNetObservedMask = mask;
    klNetLastPostedMask = mask;
  } else if (mask != klNetObservedMask) {
    klNetObservedMask = mask;
    if (klWhEnabled && klWhUrl.length() > 0) {
      klNetMaskChangedAtMs = millis() | 1;
      klNetNextPostRetryMs = 0;
      klNetRetryCount = 0;
      shouldWake = true;
    }
  }
  xSemaphoreGive(klNetLock);
  if (shouldWake) {
    klNetTaskEnsure();
    klNetWakeWorker();
  }
}

void klWriteWifiStatus(JsonObject out) {
  xSemaphoreTake(klNetLock, portMAX_DELAY);
  const bool connected = WiFi.status() == WL_CONNECTED;
  const bool configured = klWifiSsid.length() > 0;
  KlWifiState state = klWifiState;
  if (connected) state = KL_WIFI_CONNECTED;
  else if (!configured) state = KL_WIFI_OFF;
  out["configured"] = configured;
  out["ssid"] = configured ? klWifiSsid : (connected ? WiFi.SSID() : String(""));
  out["hasPassword"] = klWifiPass.length() > 0;
  out["connected"] = connected;
  out["state"] = klWifiStateName(state);
  out["ip"] = connected ? WiFi.localIP().toString() : String("");
  out["rssi"] = connected ? WiFi.RSSI() : 0;
  uint8_t staMac[6] = {};
  esp_read_mac(staMac, ESP_MAC_WIFI_STA);
  char macStr[18];
  snprintf(macStr, sizeof(macStr), "%02X:%02X:%02X:%02X:%02X:%02X",
           staMac[0], staMac[1], staMac[2], staMac[3], staMac[4], staMac[5]);
  out["mac"] = macStr;
  out["lastError"] = connected ? String("") : klWifiLastError;
  xSemaphoreGive(klNetLock);
}

void klWriteWebhookStatus(JsonObject out) {
  xSemaphoreTake(klNetLock, portMAX_DELAY);
  out["enabled"] = klWhEnabled;
  out["url"] = klWhUrl;
  out["hasAuth"] = klWhAuth.length() > 0;
  out["headerName"] = klWhHeader;
  out["insecure"] = klWhInsecure;
  out["heartbeatSec"] = klWhHeartbeatSec;
  out["lastStatus"] = klWhLastStatus;
  out["lastOkMs"] = klWhLastOkMs;
  out["lastError"] = klWhLastError;
  out["sentCount"] = klWhSentCount;
  out["failCount"] = klWhFailCount;
  xSemaphoreGive(klNetLock);
}

void klNetScanWifi(JsonObject out) {
  const bool wasOff = WiFi.getMode() == WIFI_OFF;
  if (wasOff) {
    WiFi.mode(WIFI_STA);
    WiFi.disconnect(false, false);
    delay(50);
  }
  const int count = WiFi.scanNetworks(false, false, false, 180);
  struct FoundNet {
    String ssid;
    int32_t rssi;
    int32_t channel;
    bool secure;
  };
  FoundNet best[16];
  uint8_t used = 0;
  for (int i = 0; i < count; i++) {
    String ssid = WiFi.SSID(i);
    if (!ssid.length()) continue;
    const int32_t rssi = WiFi.RSSI(i);
    const int32_t ch = WiFi.channel(i);
    const bool secure = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
    int existing = -1;
    for (uint8_t j = 0; j < used; j++) {
      if (best[j].ssid == ssid) { existing = j; break; }
    }
    if (existing >= 0) {
      if (rssi > best[existing].rssi) {
        best[existing].rssi = rssi;
        best[existing].channel = ch;
        best[existing].secure = secure;
      }
    } else if (used < 16) {
      best[used++] = { ssid, rssi, ch, secure };
    } else {
      uint8_t weakest = 0;
      for (uint8_t j = 1; j < used; j++)
        if (best[j].rssi < best[weakest].rssi) weakest = j;
      if (rssi > best[weakest].rssi) best[weakest] = { ssid, rssi, ch, secure };
    }
  }
  WiFi.scanDelete();
  // Sort strongest RSSI first.
  for (uint8_t i = 0; i < used; i++) {
    for (uint8_t j = i + 1; j < used; j++) {
      if (best[j].rssi > best[i].rssi) {
        FoundNet tmp = best[i];
        best[i] = best[j];
        best[j] = tmp;
      }
    }
  }
  JsonArray nets = out["networks"].to<JsonArray>();
  for (uint8_t i = 0; i < used; i++) {
    JsonObject n = nets.add<JsonObject>();
    n["ssid"] = best[i].ssid;
    n["rssi"] = best[i].rssi;
    n["channel"] = best[i].channel;
    n["secure"] = best[i].secure;
  }
#ifndef WORKSHOP_BUILD
  if (wasOff && !klNetWifiConfigured()) {
    WiFi.mode(WIFI_OFF);
  }
#endif
}

const char *klNetApplyWifi(JsonObjectConst params) {
  if (!params["ssid"].is<const char *>()) return "ssid is required";
  const char *ssid = params["ssid"].as<const char *>();
  const size_t ssidLen = strlen(ssid);
  if (ssidLen < 1 || ssidLen > KL_WIFI_SSID_MAX) return "ssid must be 1-32 bytes";
  const char *pass = params["password"].is<const char *>() ? params["password"].as<const char *>() : "";
  if (strlen(pass) > KL_WIFI_PASS_MAX) return "password must be <= 64 bytes";

  xSemaphoreTake(klNetLock, portMAX_DELAY);
  klWifiSsid = ssid;
  klWifiPass = pass;
  klNetSaveSettings();
  klNetConnectWifiLocked();
  xSemaphoreGive(klNetLock);
  klNetTaskEnsure();
  Out.printf("kl-net: configured Wi-Fi \"%s\"\n", ssid);
  return nullptr;
}

void klNetClearWifi() {
  xSemaphoreTake(klNetLock, portMAX_DELAY);
  klWifiSsid = "";
  klWifiPass = "";
  klWifiState = KL_WIFI_OFF;
  klWifiLastError = "";
  klWifiAttemptMs = 0;
  klWifiNextRetryMs = 0;
  klNetSaveSettings();
#ifdef WORKSHOP_BUILD
  WiFi.disconnect(false, false);
#else
  WiFi.disconnect(true, false);
  WiFi.mode(WIFI_OFF);
#endif
  klWifiEventDirty = true;
  xSemaphoreGive(klNetLock);
  Out.println("kl-net: Wi-Fi cleared and powered off");
}

const char *klNetApplyWebhook(JsonObjectConst params) {
  if (!params["url"].isNull()) {
    if (!params["url"].is<const char *>()) return "url must be a string";
    const char *u = params["url"].as<const char *>();
    const size_t len = strlen(u);
    if (len > KL_WEBHOOK_URL_MAX) return "url too long (max 256 bytes)";
    if (len > 0 && strncmp(u, "http://", 7) != 0 && strncmp(u, "https://", 8) != 0)
      return "url must start with http:// or https://";
  }
  if (!params["auth"].isNull()) {
    if (!params["auth"].is<const char *>()) return "auth must be a string";
    if (strlen(params["auth"].as<const char *>()) > KL_WEBHOOK_AUTH_MAX)
      return "auth too long (max 192 bytes)";
  }
  if (!params["headerName"].isNull()) {
    if (!params["headerName"].is<const char *>()) return "headerName must be a string";
    const char *h = params["headerName"].as<const char *>();
    const size_t len = strlen(h);
    if (len < 1 || len > KL_WEBHOOK_HDR_MAX) return "headerName must be 1-48 bytes";
  }
  if (!params["heartbeatSec"].isNull()) {
    if (!params["heartbeatSec"].is<int>()) return "heartbeatSec must be an integer";
    const int hb = params["heartbeatSec"].as<int>();
    if (hb != 0 && (hb < 30 || hb > 86400)) return "heartbeatSec must be 0 or 30-86400";
  }

  xSemaphoreTake(klNetLock, portMAX_DELAY);
  if (params["url"].is<const char *>()) {
    klWhUrl = params["url"].as<const char *>();
    if (params["enabled"].isNull()) klWhEnabled = klWhUrl.length() > 0;
  }
  if (!params["enabled"].isNull()) klWhEnabled = params["enabled"].as<bool>();
  if (params["auth"].is<const char *>()) klWhAuth = params["auth"].as<const char *>();
  if (params["headerName"].is<const char *>()) klWhHeader = params["headerName"].as<const char *>();
  if (!params["insecure"].isNull()) klWhInsecure = params["insecure"].as<bool>();
  if (!params["heartbeatSec"].isNull()) klWhHeartbeatSec = params["heartbeatSec"].as<uint32_t>();
  if (!klWhUrl.length()) klWhEnabled = false;
  klNetSaveSettings();
  const bool needWorker = klWhEnabled && klWhUrl.length() > 0;
  xSemaphoreGive(klNetLock);
  if (needWorker) {
    klNetHookWifiEvents();
    klNetTaskEnsure();
    klNetWakeWorker();
  }
  return nullptr;
}

bool klNetRunWebhookTest(JsonObject out, const char *&errOut) {
  errOut = nullptr;
  xSemaphoreTake(klNetLock, portMAX_DELAY);
  const bool hasUrl = klWhUrl.length() > 0;
  xSemaphoreGive(klNetLock);
  if (!hasUrl) {
    errOut = "webhook url is not configured";
    return false;
  }
  if (WiFi.status() != WL_CONNECTED) {
    errOut = "wifi is not connected";
    return false;
  }
  klNetTaskEnsure();
  xSemaphoreTake(klNetLock, portMAX_DELAY);
  klNetTestDone = false;
  klNetTestPending = true;
  xSemaphoreGive(klNetLock);
  klNetWakeWorker();

  const uint32_t deadline = millis() + 10000;
  while ((int32_t)(millis() - deadline) < 0) {
    xSemaphoreTake(klNetLock, portMAX_DELAY);
    const bool done = klNetTestDone;
    xSemaphoreGive(klNetLock);
    if (done) break;
    delay(15);
  }

  xSemaphoreTake(klNetLock, portMAX_DELAY);
  const bool done = klNetTestDone;
  if (done) {
    out["ok"] = klNetTestOk;
    out["status"] = klNetTestStatus;
    out["error"] = klNetTestError;
    out["latencyMs"] = klNetTestLatencyMs;
  }
  xSemaphoreGive(klNetLock);
  if (!done) {
    errOut = "webhook test timed out";
    return false;
  }
  return true;
}

// Called from klService() in loop(). Non-blocking.
void klNetService() {
  if (!klNetLock) return;
  const uint32_t now = millis();
  bool shouldBroadcast = false;
  JsonDocument ev;

  xSemaphoreTake(klNetLock, portMAX_DELAY);
  if (klWifiSsid.length() > 0 && !klOtaActive) {
    const bool connected = WiFi.status() == WL_CONNECTED;
    if (!connected && klWifiState == KL_WIFI_CONNECTING && klWifiAttemptMs &&
        (uint32_t)(now - klWifiAttemptMs) >= KL_WIFI_CONNECT_TIMEOUT_MS) {
      klWifiState = KL_WIFI_FAILED;
      if (!klWifiLastError.length()) klWifiLastError = "connection timed out";
      klWifiNextRetryMs = (now + KL_WIFI_RETRY_MS) | 1;
      klWifiEventDirty = true;
    } else if (!connected && klWifiState == KL_WIFI_FAILED && klWifiNextRetryMs &&
               (int32_t)(now - klWifiNextRetryMs) >= 0) {
      klNetConnectWifiLocked();
    }
  }
  if (klWifiEventDirty) {
    klWifiEventDirty = false;
    shouldBroadcast = true;
  }
  xSemaphoreGive(klNetLock);

  if (shouldBroadcast && klConnected()) {
    ev["ev"] = "wifi";
    JsonObject status = ev.as<JsonObject>();
    klWriteWifiStatus(status);
    klBroadcast(ev);
  }
}
