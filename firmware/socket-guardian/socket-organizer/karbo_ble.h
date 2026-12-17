#pragma once
// Karbo Labs app link: the BLE protocol in app/protocol/PROTOCOL.md.
// JSON lines over RX/TX, firmware images over DATA. Included once from
// socket-organizer.ino after everything it calls is defined.
//
// Threading: NimBLE callbacks run on the BLE host task. They only copy bytes
// into rxBuffer (under rxLock) or, for firmware images, write straight to the
// OTA partition. Every request is parsed and answered from loop().

#include <NimBLEDevice.h>
#include <ArduinoJson.h>
#include <Update.h>
#include <esp_mac.h>

constexpr uint8_t KL_PROTOCOL = 1;
constexpr uint8_t KL_PRODUCT_ID = 1;  // Socket Guardian, see products.json.
const char *const KL_PRODUCT = "socket-guardian";
const char *const KL_MODEL = "Socket Guardian";
const char *const KL_HW = "v1";
const char *const KL_FW = "1.5.13";
constexpr uint32_t KL_FW_BUILD = 24;  // Bump on every release; apps compare this.
constexpr size_t KL_NAME_MAX = 24;
constexpr uint32_t KL_SAVE_DELAY_MS = 1500;
constexpr uint32_t KL_LIVE_PERIOD_MS = 100;
constexpr uint32_t KL_IDENTIFY_MS = 2000;
constexpr size_t KL_RX_MAX = 4096;
constexpr uint32_t KL_OTA_ACK_BYTES = 4096;

const char *const KL_SERVICE_UUID = "4b4c0001-6b61-7262-6f6c-616273000000";
// Advertised UUID names the product (PROTOCOL.md); Socket Guardian's equals the service.
const char *const KL_ADVERT_UUID = "4b4c0001-6b61-7262-6f6c-616273000000";
const char *const KL_RX_UUID = "4b4c0002-6b61-7262-6f6c-616273000000";
const char *const KL_TX_UUID = "4b4c0003-6b61-7262-6f6c-616273000000";
const char *const KL_DATA_UUID = "4b4c0004-6b61-7262-6f6c-616273000000";

// Device settings that live outside the sound/pulse namespaces.
String klName = KL_MODEL;
bool klSetupDone = false;
bool klLights = true;
uint32_t klDirtySinceMs = 0;  // 0 = nothing waiting to be written to flash.

NimBLEServer *klServer = nullptr;
NimBLECharacteristic *klTx = nullptr;
uint8_t klMac[6] = {};

// Up to KL_MAX_APPS phones at once (NimBLE is built for 3 connections).
// Each has its own receive buffer and live flag; replies go to the phone
// that asked, `sockets` and `settings` events to every phone.
constexpr uint8_t KL_MAX_APPS = 3;
struct KlApp {
  uint16_t handle = BLE_HS_CONN_HANDLE_NONE;
  uint16_t mtu = 23;
  bool gone = false;  // Disconnected; loop() cleans up, then the slot is free.
  String rx;
  bool rxOverflow = false;
  bool live = false;
};
KlApp klApps[KL_MAX_APPS];
SemaphoreHandle_t klRxLock = nullptr;  // Guards klApps against the host task.
int8_t klCaller = -1;                  // Slot of the request being handled.
int8_t klOtaOwner = -1;                // Slot sending a firmware update.
int8_t klPreviewOwner = -1;            // Slot that started pulse.preview.
bool klSettingsChanged = false;        // Tell the other phones after replying.

uint32_t klLastLiveMs = 0;
uint32_t klIdentifyUntilMs = 0;
uint32_t klGreetStartedMs = 0;
uint8_t klGreetIndex = 0;
uint8_t klGreetCount = 1;
uint16_t klGreetDelayMs = 0;
uint16_t klLastPresentMask = 0xFFFF;  // Impossible value: first loop reports.
uint8_t klStrength[SENSOR_COUNT] = {};

// Firmware update state.
constexpr size_t KL_OTA_RING = 16384;
uint8_t *klOtaRing = nullptr;  // Allocated only during an update.
volatile bool klOtaActive = false;
uint32_t klOtaSize = 0;
volatile uint32_t klOtaAccepted = 0;  // Bytes in the ring or flash (host task).
volatile uint32_t klOtaWritten = 0;   // Bytes in flash (loop task).
volatile bool klOtaGap = false;
uint32_t klOtaGapAt = UINT32_MAX;  // Report each gap position once, not per stray packet.
uint32_t klOtaAcked = 0;
bool klRestartPending = false;
uint32_t klRestartAtMs = 0;

void klLoadDeviceSettings() {
  Preferences prefs;
  prefs.begin("device", true);
  klName = prefs.getString("name", KL_MODEL);
  klSetupDone = prefs.getBool("setup", false);
  klLights = prefs.getBool("lights", true);
  ledBrightness = prefs.getUChar("brightness", DEFAULT_LED_BRIGHTNESS);
  idleMode = prefs.getUChar("idle", DEFAULT_IDLE_MODE);
  if (idleMode > IDLE_MODE_COUNT) idleMode = DEFAULT_IDLE_MODE;
  idleColor = prefs.getUInt("idleColor", DEFAULT_IDLE_COLOR);
  if (idleColor > 0xFFFFFF) idleColor = DEFAULT_IDLE_COLOR;
  idleBrightness = prefs.getUChar("idleBright", DEFAULT_IDLE_BRIGHTNESS);
  prefs.end();
  rainbowMode = detectionDisplayEnabled = klLights;
}

void klSaveDeviceSettings() {
  Preferences prefs;
  prefs.begin("device", false);
  prefs.putString("name", klName);
  prefs.putBool("setup", klSetupDone);
  prefs.putBool("lights", klLights);
  prefs.putUChar("brightness", ledBrightness);
  prefs.putUChar("idle", idleMode);
  prefs.putUInt("idleColor", idleColor);
  prefs.putUChar("idleBright", idleBrightness);
  prefs.end();
}

void klMarkDirty() {
  klDirtySinceMs = millis() | 1;
}

void klFlushSettings() {
  if (!klDirtySinceMs) return;
  klDirtySinceMs = 0;
  klSaveDeviceSettings();
  saveSoundSettings();
  if (memcmp(&pulse, &savedPulse, sizeof(pulse)) && !savePulseSettings(pulse))
    Out.println("kl: pulse save FAILED");
}

// ---- Advertising ----------------------------------------------------------

void klUpdateAdvertising() {
  NimBLEAdvertising *advertising = NimBLEDevice::getAdvertising();
  const bool wasAdvertising = advertising->isAdvertising();
  if (wasAdvertising) advertising->stop();
  NimBLEAdvertisementData data;
  data.setFlags(BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP);
  data.addServiceUUID(KL_ADVERT_UUID);
  // No manufacturer data: it would need a Bluetooth SIG company ID. The
  // advertised UUID names the product; the rest comes from `hello`.
  advertising->setAdvertisementData(data);
  // Always the model name: the phone's pairing sheet matches on it. The
  // user's name for the unit lives in settings only.
  NimBLEAdvertisementData scanResponse;
  scanResponse.setName(KL_MODEL);
  advertising->setScanResponseData(scanResponse);
  advertising->enableScanResponse(true);
  if (wasAdvertising || klServer->getConnectedCount() < KL_MAX_APPS) advertising->start();
}

// ---- BLE callbacks (host task) -------------------------------------------

// Slot for a live connection handle, or -1. Call with klRxLock held.
int8_t klSlotOf(uint16_t handle) {
  for (uint8_t i = 0; i < KL_MAX_APPS; i++)
    if (klApps[i].handle == handle && !klApps[i].gone) return i;
  return -1;
}

uint8_t klAppCount() {
  uint8_t count = 0;
  for (const KlApp &app : klApps) count += app.handle != BLE_HS_CONN_HANDLE_NONE && !app.gone;
  return count;
}

class KlServerEvents : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer *server, NimBLEConnInfo &info) override {
    xSemaphoreTake(klRxLock, portMAX_DELAY);
    int8_t slot = -1;
    for (uint8_t i = 0; i < KL_MAX_APPS && slot < 0; i++)
      if (klApps[i].handle == BLE_HS_CONN_HANDLE_NONE) slot = i;
    if (slot >= 0) {
      klApps[slot].handle = info.getConnHandle();
      klApps[slot].mtu = info.getMTU();
      klApps[slot].gone = false;
      klApps[slot].rx = "";
      klApps[slot].rxOverflow = false;
      klApps[slot].live = false;
    }
    const uint8_t count = klAppCount();
    xSemaphoreGive(klRxLock);
    if (slot < 0) {
      // Every slot is taken (or still being cleaned up): turn this one away.
      server->disconnect(info.getConnHandle());
      Out.println("kl: app refused (all slots busy)");
      return;
    }
    // 15-30 ms interval: snappy sliders and fast firmware updates.
    server->updateConnParams(info.getConnHandle(), 12, 24, 0, 400);
    // Connecting stops advertising; keep it up so another phone can join.
    if (count < KL_MAX_APPS) NimBLEDevice::startAdvertising();
    Out.printf("kl: app connected (%u of %u)\n", count, KL_MAX_APPS);
  }
  void onDisconnect(NimBLEServer *, NimBLEConnInfo &info, int reason) override {
    xSemaphoreTake(klRxLock, portMAX_DELAY);
    const int8_t slot = klSlotOf(info.getConnHandle());
    if (slot >= 0) klApps[slot].gone = true;
    xSemaphoreGive(klRxLock);
    Out.printf("kl: app disconnected (reason 0x%02X)\n", reason);
  }
  void onMTUChange(uint16_t mtu, NimBLEConnInfo &info) override {
    xSemaphoreTake(klRxLock, portMAX_DELAY);
    const int8_t slot = klSlotOf(info.getConnHandle());
    if (slot >= 0) klApps[slot].mtu = mtu;
    xSemaphoreGive(klRxLock);
  }
};

class KlRxWrite : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic *characteristic, NimBLEConnInfo &info) override {
    const NimBLEAttValue &value = characteristic->getValue();
    xSemaphoreTake(klRxLock, portMAX_DELAY);
    const int8_t slot = klSlotOf(info.getConnHandle());
    if (slot >= 0) {
      KlApp &app = klApps[slot];
      if (app.rx.length() + value.length() > KL_RX_MAX) {
        app.rx = "";
        app.rxOverflow = true;
      } else {
        app.rx.concat((const char *)value.data(), value.length());
      }
    }
    xSemaphoreGive(klRxLock);
  }
};

// [offset u32 LE][payload]. The host task only copies into klOtaRing; loop()
// writes flash. Blocking this task on flash erases makes NimBLE drop packets.
// Old offsets (resends after a gap) are ignored; a jump ahead is a gap.
class KlDataWrite : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic *characteristic, NimBLEConnInfo &info) override {
    const NimBLEAttValue &value = characteristic->getValue();
    if (!klOtaActive || value.length() < 5) return;
    if (klOtaOwner < 0 || klApps[klOtaOwner].handle != info.getConnHandle()) return;
    const uint8_t *bytes = value.data();
    const uint32_t offset = bytes[0] | bytes[1] << 8 | bytes[2] << 16 | (uint32_t)bytes[3] << 24;
    const size_t length = value.length() - 4;
    const uint32_t expected = klOtaAccepted;
    if (offset < expected) return;
    const uint32_t used = klOtaAccepted - klOtaWritten;
    if (offset > expected || offset + length > klOtaSize || used + length > KL_OTA_RING) {
      if (klOtaGapAt != expected) klOtaGap = true;
      klOtaGapAt = expected;
      return;
    }
    for (size_t i = 0; i < length; i++) klOtaRing[(offset + i) % KL_OTA_RING] = bytes[4 + i];
    klOtaAccepted = offset + length;
  }
};

// ---- Sending (loop task) --------------------------------------------------

bool klAppAlive(int8_t slot) {
  return slot >= 0 && klApps[slot].handle != BLE_HS_CONN_HANDLE_NONE && !klApps[slot].gone;
}

bool klConnected() {
  for (int8_t i = 0; i < KL_MAX_APPS; i++)
    if (klAppAlive(i)) return true;
  return false;
}

void klSendTo(int8_t slot, const String &line) {
  if (!klAppAlive(slot) || !klTx) return;
  const uint16_t handle = klApps[slot].handle;
  const size_t chunk = max(20, (int)klApps[slot].mtu - 3);
  for (size_t at = 0; at < line.length(); at += chunk) {
    const size_t n = min(chunk, line.length() - at);
    // Notify fails when the stack is out of buffers; give it a moment.
    uint8_t tries = 0;
    while (!klTx->notify((const uint8_t *)line.c_str() + at, n, handle)) {
      if (++tries > 50 || !klAppAlive(slot)) return;
      delay(5);
    }
  }
}

String klLine(const JsonDocument &doc) {
  String line;
  serializeJson(doc, line);
  line += '\n';
  return line;
}

// Replies go to the phone whose request is being handled.
void klSend(const JsonDocument &doc) { klSendTo(klCaller, klLine(doc)); }

// Events every phone wants, except optionally the one that caused them.
void klBroadcast(const JsonDocument &doc, int8_t except = -1) {
  const String line = klLine(doc);
  for (int8_t i = 0; i < KL_MAX_APPS; i++)
    if (i != except) klSendTo(i, line);
}

void klReply(int32_t id, JsonDocument &result) {
  JsonDocument doc;
  doc["id"] = id;
  doc["r"] = result;
  klSend(doc);
}

void klError(int32_t id, const char *message) {
  JsonDocument doc;
  doc["id"] = id;
  doc["e"] = message;
  klSend(doc);
}

// ---- State ----------------------------------------------------------------

uint16_t klPresentMask() {
  uint16_t mask = 0;
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++)
    if (socketAudioState[physical] == SOCKET_AUDIO_PRESENT) mask |= 1u << physical;
  return mask;
}

#include "karbo_net.h"

const char *klCalibration() {
  // Firmware defaults also fill the guided vectors; only this board's own saved
  // calibration counts as "guided".
  return guidedCalibrationValid && calibrationSaved ? "guided" : baselineValid ? "defaults" : "none";
}

void klWriteSettings(JsonObject out) {
  out["name"] = klName;
  out["lights"] = klLights;
  out["brightness"] = ledBrightness;
  out["idle"] = idleMode;
  out["idleColor"] = idleColor;
  out["idleBrightness"] = idleBrightness;
  out["sound"] = soundEnabled;
  out["volume"] = placeVolume;
  out["placeSound"] = selectedPlaceSound;
  out["removeSound"] = selectedRemoveSound;
  out["placeVolume"] = placeVolume;
  out["removeVolume"] = removeVolume;
  out["celebrationVolume"] = celebrationVolume;
  out["startupVolume"] = startupVolume;
  out["celebration"] = selectedCelebration;
  out["startup"] = selectedStartup;
  JsonObject p = out["pulse"].to<JsonObject>();
  for (uint8_t i = 0; i < PULSE_FIELD_COUNT; i++) p[PULSE_FIELDS[i]] = pulse.*PULSE_MEMBERS[i];
}

void klWriteHello(JsonObject out) {
  char serial[16];
  snprintf(serial, sizeof(serial), "SG-%02X%02X%02X", klMac[3], klMac[4], klMac[5]);
  out["proto"] = KL_PROTOCOL;
  out["product"] = KL_PRODUCT;
  out["productId"] = KL_PRODUCT_ID;
  out["model"] = KL_MODEL;
  out["hw"] = KL_HW;
  out["fw"] = KL_FW;
  out["fwBuild"] = KL_FW_BUILD;
  out["serial"] = serial;
  out["name"] = klName;
  out["setup"] = klSetupDone;
  JsonArray caps = out["caps"].to<JsonArray>();
  caps.add("identify");
  caps.add("greet");
  caps.add("ota");
  caps.add("sound");
  caps.add("leds");
  caps.add("wifi");
  caps.add("webhook");
  JsonArray sockets = out["sockets"].to<JsonArray>();
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) sockets.add(PHYSICAL_LABELS[physical]);
}

void klWriteState(JsonObject out) {
  out["present"] = klPresentMask();
  JsonArray strength = out["strength"].to<JsonArray>();
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) strength.add(klStrength[physical]);
  out["calibration"] = klCalibration();
}

void klWriteWizard(JsonObject out) {
  const char *phase = wizardPhase == WIZARD_WAIT_EMPTY ? "empty" :
                      wizardPhase == WIZARD_WAIT_FULL ? "full" :
                      wizardPhase == WIZARD_WAIT_MISSING ? "missing" : "done";
  out["phase"] = phase;
  out["step"] = wizardPhase == WIZARD_WAIT_EMPTY ? 1 : wizardPhase == WIZARD_WAIT_FULL ? 2 :
                wizardPhase == WIZARD_WAIT_MISSING ? 3 + wizardMissingPhysical : 14;
  out["total"] = 14;
  if (wizardPhase == WIZARD_WAIT_MISSING) out["socket"] = PHYSICAL_LABELS[wizardMissingPhysical];
}

void klRefreshDisplay() {
  pixels.setBrightness(ledBrightness);
  if (baselineValid) updateDetectionDisplay(true);
  else showUncalibrated();
}

// ---- Settings ------------------------------------------------------------

// Applies a partial settings object. Returns an error message or nullptr.
const char *klApplySettings(JsonObjectConst patch) {
  // Validate everything first so a bad field changes nothing.
  if (patch["name"].is<const char *>()) {
    const char *name = patch["name"].as<const char *>();
    const size_t length = strlen(name);
    if (length < 1 || length > KL_NAME_MAX) return "name must be 1-24 bytes";
    if (strspn(name, " ") == length) return "name must not be blank";
  }
  for (const char *key : { "brightness", "idleBrightness", "volume", "placeVolume", "removeVolume", "celebrationVolume", "startupVolume" })
    if (!patch[key].isNull() && (!patch[key].is<int>() || patch[key].as<int>() < 0 || patch[key].as<int>() > 255))
      return "brightness and volume must be 0-255";
  if (!patch["placeSound"].isNull() &&
      (!patch["placeSound"].is<int>() || patch["placeSound"].as<int>() < 0 ||
       patch["placeSound"].as<int>() > PLACE_SOUND_COUNT))
    return "placeSound must be 0-1";
  if (!patch["removeSound"].isNull() &&
      (!patch["removeSound"].is<int>() || patch["removeSound"].as<int>() < 0 ||
       patch["removeSound"].as<int>() > REMOVE_SOUND_COUNT))
    return "removeSound must be 0-1";
  if (!patch["celebration"].isNull() &&
      (!patch["celebration"].is<int>() || patch["celebration"].as<int>() < 0 ||
       patch["celebration"].as<int>() > CELEBRATION_MAX))
    return "celebration out of range";
  if (!patch["startup"].isNull() &&
      (!patch["startup"].is<int>() || patch["startup"].as<int>() < 0 ||
       patch["startup"].as<int>() > STARTUP_COUNT))
    return "startup must be 0-3";
  if (!patch["idle"].isNull() &&
      (!patch["idle"].is<int>() || patch["idle"].as<int>() < 0 ||
       patch["idle"].as<int>() > IDLE_MODE_COUNT))
    return "idle must be 0-3";
  if (!patch["idleColor"].isNull() &&
      (!patch["idleColor"].is<int>() || patch["idleColor"].as<int>() < 0 ||
       patch["idleColor"].as<int>() > 0xFFFFFF))
    return "idleColor must be 0-0xFFFFFF";
  PulseSettings nextPulse = pulse;
  JsonObjectConst p = patch["pulse"];
  if (!p.isNull()) {
    for (uint8_t i = 0; i < PULSE_FIELD_COUNT; i++) {
      JsonVariantConst v = p[PULSE_FIELDS[i]];
      if (v.isNull()) continue;
      if (v.is<bool>()) nextPulse.*PULSE_MEMBERS[i] = v.as<bool>();
      else if (v.is<uint32_t>()) nextPulse.*PULSE_MEMBERS[i] = v.as<uint32_t>();
      else return "pulse fields must be non-negative integers";
    }
    if (const char *error = pulseSettingsError(nextPulse)) return error;
  }

  bool renamed = false;  // Only the setup flag changes the advertisement.
  if (patch["name"].is<const char *>()) {
    klName = patch["name"].as<const char *>();
    renamed = true;
  }
  if (!klSetupDone && (renamed || !patch["setup"].isNull())) {
    klSetupDone = true;
    renamed = true;  // Clears the advertised setup flag.
  }
  if (!patch["lights"].isNull()) {
    klLights = patch["lights"].as<bool>();
    rainbowMode = detectionDisplayEnabled = klLights;
    if (!klLights) {
      stopCelebration("lights off");
      pixels.clear();
      showPixels();
    }
  }
  if (!patch["brightness"].isNull()) ledBrightness = patch["brightness"].as<int>();
  if (!patch["sound"].isNull()) {
    soundEnabled = patch["sound"].as<bool>();
    if (!soundEnabled && soundQueue) xQueueReset(soundQueue);
  }
  if (!patch["volume"].isNull() && patch["placeVolume"].isNull()) {
    const uint8_t v = patch["volume"].as<int>();
    if (v != placeVolume) {
      if (patch["removeVolume"].isNull()) removeVolume = v;
      if (patch["celebrationVolume"].isNull()) celebrationVolume = v;
      if (patch["startupVolume"].isNull()) startupVolume = v;
    }
    placeVolume = v;
    soundVolume = v;
  }
  if (!patch["placeVolume"].isNull()) {
    const uint8_t v = patch["placeVolume"].as<int>();
    placeVolume = v;
    soundVolume = v;
    if (placeVolume > 0 && patch["sound"].isNull()) soundEnabled = true;
  }
  if (!patch["removeVolume"].isNull()) {
    removeVolume = patch["removeVolume"].as<int>();
    if (removeVolume > 0 && patch["sound"].isNull()) soundEnabled = true;
  }
  if (!patch["celebrationVolume"].isNull()) {
    celebrationVolume = patch["celebrationVolume"].as<int>();
    if (celebrationVolume > 0 && patch["sound"].isNull()) soundEnabled = true;
  }
  if (!patch["startupVolume"].isNull()) {
    startupVolume = patch["startupVolume"].as<int>();
    if (startupVolume > 0 && patch["sound"].isNull()) soundEnabled = true;
  }
  if (!patch["placeSound"].isNull()) selectedPlaceSound = patch["placeSound"].as<int>();
  if (!patch["removeSound"].isNull()) selectedRemoveSound = patch["removeSound"].as<int>();
  if (!patch["celebration"].isNull()) {
    selectedCelebration = patch["celebration"].as<int>();
    if (selectedCelebration == CELEBRATION_NONE) stopCelebration("none");
  }
  if (!patch["startup"].isNull()) selectedStartup = patch["startup"].as<int>();
  if (!patch["idle"].isNull()) {
    idleMode = patch["idle"].as<int>();
    idleStartedMs = 0;
  }
  if (!patch["idleColor"].isNull()) idleColor = patch["idleColor"].as<uint32_t>();
  if (!patch["idleBrightness"].isNull()) idleBrightness = patch["idleBrightness"].as<int>();
  if (!p.isNull()) pulse = nextPulse;
  if (renamed) klUpdateAdvertising();
  klMarkDirty();
  if (klLights) klRefreshDisplay();
  return nullptr;
}

void klFactoryReset() {
  klName = KL_MODEL;
  klSetupDone = false;
  klLights = true;
  rainbowMode = detectionDisplayEnabled = true;
  ledBrightness = DEFAULT_LED_BRIGHTNESS;
  idleMode = DEFAULT_IDLE_MODE;
  idleColor = DEFAULT_IDLE_COLOR;
  idleBrightness = DEFAULT_IDLE_BRIGHTNESS;
  idleStartedMs = 0;
  soundEnabled = true;
  soundVolume = DEFAULT_SOUND_VOLUME;
  placeVolume = DEFAULT_SOUND_VOLUME;
  removeVolume = DEFAULT_SOUND_VOLUME;
  celebrationVolume = DEFAULT_SOUND_VOLUME;
  startupVolume = DEFAULT_STARTUP_VOLUME;
  selectedPlaceSound = DEFAULT_PLACE_SOUND;
  selectedRemoveSound = DEFAULT_REMOVE_SOUND;
  selectedCelebration = DEFAULT_CELEBRATION;
  selectedStartup = DEFAULT_STARTUP;
  pulse = PulseSettings();
  klMarkDirty();
  klFlushSettings();
  klUpdateAdvertising();
  klRefreshDisplay();
}

// ---- Firmware update ----------------------------------------------------

void klDrawOtaProgress() {
  if (!klOtaActive || !klOtaSize) return;
  static uint32_t lastDrawMs = 0;
  if (millis() - lastDrawMs < 100) return;
  lastDrawMs = millis();
  const uint16_t length8 = (uint64_t)klOtaWritten * LED_COUNT * 8 / klOtaSize;
  for (uint8_t led = 0; led < LED_COUNT; led++) {
    const int16_t eighths = constrain((int16_t)length8 - led * 8, 0, 8);
    const uint8_t green = eighths * 40 / 8;
    pixels.setPixelColor(led, green ? pixels.Color(0, green, 0, 0) : pixels.Color(0, 0, 0, 6));
  }
  showPixels();
}


void klOtaStop() {
  const bool wasActive = klOtaActive;
  klOtaActive = false;
  klOtaOwner = -1;
  if (wasActive) {
    Update.abort();
    otaInProgress = false;
    klRefreshDisplay();
  }
  free(klOtaRing);
  klOtaRing = nullptr;
}

void klOtaEvent(const char *error = nullptr) {
  JsonDocument ev;
  ev["ev"] = "ota";
  ev["received"] = (uint32_t)klOtaWritten;
  if (error) ev["error"] = error;
  else if (klOtaGap) ev["gap"] = true;
  klOtaGap = false;
  klOtaAcked = klOtaWritten;
  klSendTo(klOtaOwner, klLine(ev));
}

// Drains the ring into flash, at most 4 KiB per pass.
void klServiceOta() {
  uint32_t written = klOtaWritten;
  const uint32_t accepted = klOtaAccepted;
  const uint32_t pending = min(accepted - written, (uint32_t)4096);
  if (pending) {
    const uint32_t offset = written % KL_OTA_RING;
    const uint32_t chunk = min(pending, (uint32_t)(KL_OTA_RING - offset));
    if (Update.write(klOtaRing + offset, chunk) != chunk) {
      klOtaEvent("flash write failed");
      klOtaStop();
      return;
    }
    klOtaWritten = written + chunk;
  }
  if (klOtaGap || klOtaWritten - klOtaAcked >= KL_OTA_ACK_BYTES ||
      (klOtaWritten == klOtaSize && klOtaAcked != klOtaSize))
    klOtaEvent();
  klDrawOtaProgress();
}

// ---- Requests ------------------------------------------------------------

void klHandle(JsonDocument &request) {
  const int32_t id = request["id"] | 0;
  const char *method = request["m"] | "";
  JsonObjectConst params = request["p"];
  JsonDocument result;
  JsonObject r = result.to<JsonObject>();

  if (!strcmp(method, "hello")) {
    klWriteHello(r);
  } else if (!strcmp(method, "identify")) {
    if (params["wave"] | false) {
      const int rawCount = params["count"] | 1;
      const int rawIndex = params["index"] | 0;
      const int rawDelay = params["delayMs"] | (rawIndex * GREET_SWEEP_MS);
      klGreetCount = constrain(rawCount, 1, 8);
      klGreetIndex = constrain(rawIndex, 0, (int)klGreetCount - 1);
      klGreetDelayMs = (uint16_t)constrain(rawDelay, 0, 5000);
      klGreetStartedMs = millis() | 1;
      klIdentifyUntilMs = 0;
      playGreetWave(klGreetIndex, klGreetCount, klGreetDelayMs);
    } else {
      klGreetStartedMs = 0;
      klIdentifyUntilMs = (millis() + KL_IDENTIFY_MS) | 1;
      playHelloChime();
    }
  } else if (!strcmp(method, "settings.get")) {
    klWriteSettings(r);
  } else if (!strcmp(method, "settings.set")) {
    if (const char *error = klApplySettings(params)) return klError(id, error);
    klWriteSettings(r);
    klSettingsChanged = true;
  } else if (!strcmp(method, "reset")) {
    klFactoryReset();
    klWriteSettings(r);
    klSettingsChanged = true;
  } else if (!strcmp(method, "reboot")) {
    klFlushSettings();
    klRestartPending = true;
    klRestartAtMs = millis() + 300;
  } else if (!strcmp(method, "state.get")) {
    klWriteState(r);
  } else if (!strcmp(method, "live")) {
    klApps[klCaller].live = params["on"] | false;
  } else if (!strcmp(method, "pulse.preview")) {
    setPulseDemo(params["ms"] | 0, params["mask"] | 0xFFF, params["restart"] | false);
    klPreviewOwner = klCaller;
  } else if (!strcmp(method, "celebrate")) {
    const int kind = params["kind"] | 0;
    if (kind < -1 || kind > CELEBRATION_MAX || kind == CELEBRATION_NONE) return klError(id, "kind out of range");
    if (kind == -1) {
      stopCelebration("app");
    } else {
      if (wizardActive() || klOtaActive) return klError(id, "busy");
      if (!klLights) return klError(id, "lights are off");
      startCelebration(kind ? kind : pickCelebration(), true);
    }
  } else if (!strcmp(method, "startup.play")) {
    const int kind = params["kind"] | (int)selectedStartup;
    if (kind < 1 || kind > STARTUP_COUNT) return klError(id, "kind must be 1-3");
    if (wizardActive() || klOtaActive) return klError(id, "busy");
    stopCelebration("startup preview");
    startStartup(kind);
  } else if (!strcmp(method, "sound.play")) {
    const uint8_t slot = soundSlotFromName(params["slot"] | "");
    if (slot >= SOUND_SLOT_COUNT || slot == SOUND_PREVIEW) return klError(id, "slot must be place, remove or tack");
    int kind = -1;
    if (!params["kind"].isNull()) {
      if (!params["kind"].is<int>()) return klError(id, "kind must be an integer");
      kind = params["kind"].as<int>();
      const int maxKind = slot == SOUND_PLACE ? PLACE_SOUND_COUNT :
                          slot == SOUND_REMOVE ? REMOVE_SOUND_COUNT : 0;
      if (kind < 0 || kind > maxKind) return klError(id, "kind out of range");
    }
    playSound(slot, 0, kind);
  } else if (!strcmp(method, "cal.empty")) {
    if (wizardActive()) return klError(id, "finish or cancel the wizard first");
    calibrateEmptyShift();
    if (!guidedCalibrationValid) return klError(id, "calibration failed: sensors did not answer");
    r["calibration"] = klCalibration();
  } else if (!strcmp(method, "cal.full")) {
    if (wizardActive()) return klError(id, "finish or cancel the wizard first");
    if (!calibrateFullShift()) return klError(id, "calibration failed: sensors did not answer");
    r["calibration"] = klCalibration();
  } else if (!strcmp(method, "cal.pair")) {
    if (wizardActive()) return klError(id, "finish or cancel the wizard first");
    const char *state = params["state"] | "";
    bool measureFull = false;
    if (!strcmp(state, "full")) measureFull = true;
    else if (!strcmp(state, "empty")) measureFull = false;
    else return klError(id, "state must be full or empty");
    String err;
    if (!calibratePairCapture(measureFull, err)) return klError(id, err.c_str());
    r["calibration"] = klCalibration();
  } else if (!strcmp(method, "cal.wizard")) {
    const char *action = params["action"] | "";
    if (!strcmp(action, "start")) {
      startWizard();
      if (!wizardActive()) return klError(id, "sensors did not answer");
    } else if (!strcmp(action, "next")) {
      if (!wizardActive()) return klError(id, "no calibration running");
      const WizardPhase before = wizardPhase;
      const uint8_t beforeSocket = wizardMissingPhysical;
      advanceWizard();
      if (wizardPhase == before && wizardMissingPhysical == beforeSocket)
        return klError(id, "capture failed; hold still and try again");
    } else if (!strcmp(action, "cancel")) {
      wizardPhase = WIZARD_IDLE;
      if (!guidedCalibrationValid && !loadSavedCalibration()) loadDefaultCalibration();
      klRefreshDisplay();
    } else {
      return klError(id, "action must be start, next or cancel");
    }
    klWriteWizard(r);
  } else if (!strcmp(method, "ota.begin")) {
    const uint32_t size = params["size"] | 0;
    const char *md5 = params["md5"] | "";
    if (!size || strlen(md5) != 32) return klError(id, "size and md5 are required");
    if (klOtaActive && klOtaOwner != klCaller) return klError(id, "another phone is updating it");
    klOtaStop();
    if (!klOtaRing && !(klOtaRing = (uint8_t *)malloc(KL_OTA_RING))) return klError(id, "not enough RAM");
    if (!Update.begin(size, U_FLASH)) {
      klOtaStop();
      return klError(id, Update.errorString());
    }
    Update.setMD5(md5);
    klOtaSize = size;
    klOtaAccepted = 0;
    klOtaWritten = 0;
    klOtaAcked = 0;
    klOtaGap = false;
    klOtaGapAt = UINT32_MAX;
    klOtaOwner = klCaller;
    klOtaActive = true;
    otaInProgress = true;
    stopCelebration("update");
    pixels.setBrightness(255);
    setAllPixels(pixels.Color(0, 0, 0, 6));
    r["chunk"] = max(20, (int)klApps[klCaller].mtu - 3 - 4);
  } else if (!strcmp(method, "ota.end")) {
    if (!klOtaActive) return klError(id, "no update running");
    if (klOtaWritten != klOtaSize) return klError(id, "image incomplete");
    klOtaActive = false;
    free(klOtaRing);
    klOtaRing = nullptr;
    if (!Update.end()) {
      otaInProgress = false;
      klRefreshDisplay();
      return klError(id, Update.errorString());
    }
    klFlushSettings();
    setAllPixels(pixels.Color(0, 60, 0, 0));
    klRestartPending = true;
    klRestartAtMs = millis() + 500;
  } else if (!strcmp(method, "ota.abort")) {
    if (klOtaOwner == klCaller) klOtaStop();
  } else if (!strcmp(method, "wifi.scan")) {
    if (klOtaActive) return klError(id, "busy");
    klNetScanWifi(r);
  } else if (!strcmp(method, "wifi.get")) {
    klWriteWifiStatus(r);
  } else if (!strcmp(method, "wifi.set")) {
    if (klOtaActive) return klError(id, "busy");
    if (const char *error = klNetApplyWifi(params)) return klError(id, error);
    klWriteWifiStatus(r);
  } else if (!strcmp(method, "wifi.clear")) {
    klNetClearWifi();
    klWriteWifiStatus(r);
  } else if (!strcmp(method, "webhook.get")) {
    klWriteWebhookStatus(r);
  } else if (!strcmp(method, "webhook.set")) {
    if (const char *error = klNetApplyWebhook(params)) return klError(id, error);
    klWriteWebhookStatus(r);
  } else if (!strcmp(method, "webhook.test")) {
    if (klOtaActive) return klError(id, "busy");
    const char *error = nullptr;
    if (!klNetRunWebhookTest(r, error)) return klError(id, error);
  } else {
    return klError(id, "unknown method");
  }
  klReply(id, result);
}

// ---- Loop ----------------------------------------------------------------

void klSetup() {
  klLoadDeviceSettings();
  esp_read_mac(klMac, ESP_MAC_BT);
  klNetSetup();
  klRxLock = xSemaphoreCreateMutex();
  NimBLEDevice::init(KL_MODEL);
  NimBLEDevice::setMTU(247);
  klServer = NimBLEDevice::createServer();
  klServer->setCallbacks(new KlServerEvents());
  klServer->advertiseOnDisconnect(true);
  NimBLEService *service = klServer->createService(KL_SERVICE_UUID);
  service->createCharacteristic(KL_RX_UUID, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR)
      ->setCallbacks(new KlRxWrite());
  klTx = service->createCharacteristic(KL_TX_UUID, NIMBLE_PROPERTY::NOTIFY);
  service->createCharacteristic(KL_DATA_UUID, NIMBLE_PROPERTY::WRITE_NR)
      ->setCallbacks(new KlDataWrite());
  service->start();
  klUpdateAdvertising();
  NimBLEDevice::getAdvertising()->start();
  // The air always carries the model name (see PROTOCOL.md); the user's name is only in hello.
  Out.printf("kl: advertising as \"%s\", named \"%s\" (Karbo Labs protocol %u, fw %s build %lu)\n",
             KL_MODEL, klName.c_str(), KL_PROTOCOL, KL_FW, (unsigned long)KL_FW_BUILD);
}

// Called from updateDetectionDisplay with each fresh reading.
void klNoteStrength(const uint8_t strength[SENSOR_COUNT]) {
  memcpy(klStrength, strength, SENSOR_COUNT);
}

// Identify overlays the normal display: either the classic three white flashes
// or the synchronized multi-rack aurora greet wave.
bool klDrawIdentify() {
  if (klGreetStartedMs) {
    const uint32_t elapsed = millis() - klGreetStartedMs;
    if (elapsed > greetTotalMs(klGreetCount)) {
      klGreetStartedMs = 0;
      pixels.clear();
      showPixels();
      return false;
    }
    static uint32_t lastGreetDrawMs = 0;
    if (millis() - lastGreetDrawMs < 16) return true;
    lastGreetDrawMs = millis();
    StartupRgbw frame[STARTUP_LEDS];
    renderGreetLights(klGreetIndex, klGreetCount, klGreetDelayMs, elapsed, frame);
    pixels.setBrightness(ledBrightness ? ledBrightness : DEFAULT_LED_BRIGHTNESS);
    for (uint8_t i = 0; i < LED_COUNT; i++) {
      pixels.setPixelColor(i, pixels.Color(frame[i].r, frame[i].g, frame[i].b, frame[i].w));
    }
    showPixels();
    return true;
  }
  if (!klIdentifyUntilMs) return false;
  const int32_t left = (int32_t)(klIdentifyUntilMs - millis());
  if (left <= 0) {
    klIdentifyUntilMs = 0;
    pixels.clear();
    showPixels();
    return false;
  }
  const uint32_t elapsed = KL_IDENTIFY_MS - left;
  const bool on = (elapsed / 333) % 2 == 0;
  pixels.setBrightness(255);
  setAllPixels(on ? pixels.Color(0, 0, 0, 120) : 0);
  return true;
}

void klService() {
  const uint32_t now = millis();
  if (klRestartPending && (int32_t)(now - klRestartAtMs) >= 0) ESP.restart();

  // Free the slots of phones that left: their update and preview end with them.
  for (int8_t i = 0; i < KL_MAX_APPS; i++) {
    if (!klApps[i].gone) continue;
    if (klOtaOwner == i) {
      Out.println("kl: update aborted (disconnected)");
      klOtaStop();
    }
    if (klPreviewOwner == i) {
      setPulseDemo(0, 0, false);
      klPreviewOwner = -1;
    }
    xSemaphoreTake(klRxLock, portMAX_DELAY);
    klApps[i] = KlApp();
    xSemaphoreGive(klRxLock);
    // A full house stopped advertising; there is room again.
    if (!NimBLEDevice::getAdvertising()->isAdvertising()) NimBLEDevice::startAdvertising();
  }

  // One complete line per phone per pass keeps the LEDs and sensors responsive.
  for (int8_t i = 0; i < KL_MAX_APPS; i++) {
    String line;
    xSemaphoreTake(klRxLock, portMAX_DELAY);
    const bool overflow = klApps[i].rxOverflow;
    klApps[i].rxOverflow = false;
    const int newline = klApps[i].rx.indexOf('\n');
    if (newline >= 0) {
      line = klApps[i].rx.substring(0, newline);
      klApps[i].rx.remove(0, newline + 1);
    }
    xSemaphoreGive(klRxLock);
    if (!overflow && !line.length()) continue;
    klCaller = i;
    if (overflow) klError(0, "message too long");
    if (line.length()) {
      JsonDocument request;
      if (deserializeJson(request, line)) klError(request["id"] | 0, "invalid JSON");
      else klHandle(request);
    }
    if (klSettingsChanged) {
      klSettingsChanged = false;
      JsonDocument ev;
      ev["ev"] = "settings";
      klWriteSettings(ev["settings"].to<JsonObject>());
      klBroadcast(ev, i);
    }
    klCaller = -1;
  }

  if (klOtaActive) klServiceOta();

  const uint16_t currentMask = klPresentMask();
  klNetNoteMask(currentMask);
  klNetService();

  if (klConnected()) {
    const uint16_t mask = currentMask;
    if (mask != klLastPresentMask) {
      klLastPresentMask = mask;
      JsonDocument ev;
      ev["ev"] = "sockets";
      ev["present"] = mask;
      klBroadcast(ev);
    }
    bool anyLive = false;
    for (int8_t i = 0; i < KL_MAX_APPS; i++) anyLive |= klAppAlive(i) && klApps[i].live;
    if (anyLive && now - klLastLiveMs >= KL_LIVE_PERIOD_MS) {
      klLastLiveMs = now;
      JsonDocument ev;
      ev["ev"] = "live";
      JsonArray s = ev["s"].to<JsonArray>();
      for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) s.add(klStrength[physical]);
      const String line = klLine(ev);
      for (int8_t i = 0; i < KL_MAX_APPS; i++)
        if (klApps[i].live) klSendTo(i, line);
    }
  } else {
    klLastPresentMask = 0xFFFF;
  }

  if (klDirtySinceMs && now - klDirtySinceMs >= KL_SAVE_DELAY_MS) klFlushSettings();
}
